#include "chatmodel.h"
#include "chattext.h"

#include <gloriosus/logging.h>

#include <QClipboard>
#include <QFile>
#include <QFileInfo>
#include <QCoroFuture>
#include <QtConcurrentRun>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTextDocument>
#include <QGuiApplication>
#include <QSettings>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace gloriosus {
namespace {

enum Role { User = Qt::UserRole + 1, Answer, Reasoning, Status, Restricted, AnswerKey, AnswerComplete, AnswerAlternatives, AnswerModel,
    AnswerModelKey, RegenerationAvailable };
constexpr auto last_model_setting = "chat/lastUsedModel";
constexpr auto workflow_model_setting = "workflows/lastUsedModel";

template<class Tag>
QString key(Id<Tag> id)
{
    return id.isValid() ? id.value.toString(QUuid::WithoutBraces) : QString{};
}

QString key(const ModelId &id)
{
    return key(id.provider) + u'/' + id.model;
}

const char *deployment_name(ProviderConfig::Deployment deployment)
{
    using Deployment = ProviderConfig::Deployment;
    switch (deployment) {
        case Deployment::LocalLibrary: return "local library";
        case Deployment::LocalServer: return "private server";
        case Deployment::RemoteServer: return "external server";
        case Deployment::Cloud: return "cloud";
    }
    return "unknown";
}

const char *model_exclusion(const ModelDescriptor &model)
{
    using Feature = OperationDescriptor::Feature;
    if (model.operations.empty())
        return nullptr;
    const auto generate = std::ranges::find(model.operations, Operation::Generate, &OperationDescriptor::operation);
    if (generate == model.operations.end())
        return "generation is unavailable";
    if (!accepts_text_exchange(*generate))
        return "text input and output are unavailable together";
    if (std::ranges::any_of(generate->features, [](const auto &feature) {
            return feature.feature == Feature::StreamingOutput && feature.support == Support::Unsupported;
        }))
        return "streaming output is explicitly unsupported";
    return nullptr;
}

std::optional<quint64> integer_setting(const QVariantMap &settings, const char *key)
{
    const auto text = settings.value(QLatin1String(key)).toString().trimmed();
    if (text.isEmpty())
        return std::nullopt;
    bool ok = false;
    const auto value = text.toULongLong(&ok);
    if (!ok || value > 1'000'000)
        throw std::invalid_argument{"Enter a whole number between 0 and 1000000."};
    return value;
}

std::optional<double> real_setting(const QVariantMap &settings, const char *key)
{
    const auto text = settings.value(QLatin1String(key)).toString().trimmed();
    if (text.isEmpty())
        return std::nullopt;
    bool ok = false;
    const auto value = text.toDouble(&ok);
    if (!ok || !std::isfinite(value))
        throw std::invalid_argument{"Enter a valid decimal number using a decimal point."};
    return value;
}

QString seconds_text(std::optional<std::chrono::seconds> value)
{
    return value ? QString::number(value->count()) : QString{};
}

template<class Value>
QString number_text(std::optional<Value> value)
{
    return value ? QString::number(*value) : QString{};
}

bool is_reasoning(const InferenceEvent &event)
{
    if (std::holds_alternative<InferenceEvent::ReasoningDelta>(event.payload))
        return true;
    const auto *part = std::get_if<Content>(&event.payload);
    return part && std::holds_alternative<ReasoningContent>(*part);
}

QString rendered_text(const QString &markdown)
{
    QTextDocument document;
    set_chat_markdown(document, markdown);
    return document.toPlainText();
}

QString formatted_answer(const AnswerExport &result, int format, bool thread)
{
    if (format < 0 || format > 2 || result.messages.empty())
        throw std::invalid_argument{"Choose an available answer format."};
    QJsonArray rows;
    QString text;
    for (const auto &message : result.messages) {
        const auto role = message.role == Message::Role::User ? QStringLiteral("user") : QStringLiteral("assistant");
        if (format == 2) {
            QJsonObject row{{"role", role}, {"content", message.markdown}};
            if (message.model) {
                row.insert("model", message.model->model);
                row.insert("provider", key(message.model->provider));
            }
            rows.append(row);
        } else {
            if (thread) {
                const auto label = message.role == Message::Role::User ? ChatModel::tr("You") : ChatModel::tr("Assistant");
                text += (format == 1 ? QStringLiteral("## ") : QString{}) + label + QStringLiteral("\n\n");
            }
            text += format == 0 && message.role == Message::Role::Assistant ? rendered_text(message.markdown) : message.markdown;
            if (thread)
                text += QStringLiteral("\n\n");
        }
    }
    if (format != 2)
        return text;
    return QString::fromUtf8(thread
        ? QJsonDocument(QJsonObject{{"title", result.title}, {"messages", rows}}).toJson()
        : QJsonDocument(rows.first().toObject()).toJson());
}

QVariantMap usage_row(const UsageTotal &usage, bool empty_is_zero = false)
{
    const auto number = [&](quint64 value, quint64 reported) {
        if (empty_is_zero && !usage.invocations)
            return QLocale().toString(value);
        return !reported ? ChatModel::tr("Unknown") : reported < usage.invocations
            ? ChatModel::tr("%1 (partial)").arg(QLocale().toString(value)) : QLocale().toString(value);
    };
    QStringList currencies;
    for (auto it = usage.costs.cbegin(); it != usage.costs.cend(); ++it)
        currencies.append(it.key() + u' ' + it.value());
    const auto costs = currencies.join(QStringLiteral(", "));
    return {{"input", number(usage.input, usage.reported_input)}, {"output", number(usage.output, usage.reported_output)},
        {"cost", !usage.reported_cost ? ChatModel::tr("Unknown") : usage.reported_cost < usage.invocations
            ? ChatModel::tr("%1 (partial)").arg(costs) : costs}};
}

} // namespace

ChatModel::ChatModel(IConversationService &conversations, IModelService &models, IEventSource &events,
                     IPromptService *prompts, QSettings *profile, bool workflow)
    : conversations_{conversations}, model_service_{models}, prompts_{prompts}, profile_{profile}, workflow_{workflow},
      last_used_model_{profile ? profile->value(workflow ? workflow_model_setting : last_model_setting).toString() : QString{}}
{
    using namespace std::chrono_literals;
    speech_program_ = QStandardPaths::findExecutable(QStringLiteral("espeak-ng"));
    if (speech_program_.isEmpty())
        speech_program_ = QStandardPaths::findExecutable(QStringLiteral("espeak"));
    speech_.setStandardOutputFile(QProcess::nullDevice());
    speech_.setStandardErrorFile(QProcess::nullDevice());
    connect(&speech_, &QProcess::started, this, [this] {
        speech_.write(speech_input_);
        speech_input_.clear();
        speech_.closeWriteChannel();
    });
    connect(&speech_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exit) {
        if (!speaking_answer_.isEmpty() && (code != 0 || exit != QProcess::NormalExit))
            setError(tr("Local speech playback failed."));
        speaking_answer_.clear();
        emit speechChanged();
    });
    connect(&speech_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        if (!speaking_answer_.isEmpty())
            setError(tr("Local speech playback could not start."));
        speaking_answer_.clear();
        speech_input_.clear();
        emit speechChanged();
    });
    composer_debounce_.setSingleShot(true);
    composer_debounce_.setInterval(160ms);
    connect(&composer_debounce_, &QTimer::timeout, this, [this] {
        if (composer_task_ && !composer_task_->isReady()) {
            composer_debounce_.start();
            return;
        }
        composer_task_ = updateComposer(composer_revision_, selected_, draft());
    });
    connect(this, &ChatModel::draftChanged, this, &ChatModel::refreshComposer);
    connect(this, &ChatModel::workflowInstructionsChanged, this, &ChatModel::refreshComposer);
    connect(this, &ChatModel::currentModelChanged, this, &ChatModel::refreshComposer);
    connect(this, &ChatModel::chatSettingsChanged, this, &ChatModel::refreshComposer);
    update_.setSingleShot(true);
    update_.setInterval(33ms);
    reasoning_period_.setSingleShot(true);
    reasoning_period_.setInterval(2s);
    connect(&reasoning_period_, &QTimer::timeout, this, [this] {
        if (reasoning_dirty_)
            refreshSoon();
    });
    connect(&update_, &QTimer::timeout, this, [this] {
        if (refresh_task_ && !refresh_task_->isReady()) {
            refreshSoon();
            return;
        }
        refresh_task_ = refresh();
    });
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        const auto &payload = event.payload;
        if (const auto *removed = std::get_if<BackendEvent::ConversationRemoved>(&payload)) {
            if (removed->id == selected_)
                stopSpeech();
            const auto prior = notes_.size();
            const auto session = key(removed->id);
            notes_.removeIf([&](const QVariant &entry) { return entry.toMap().value("session").toString() == session; });
            if (notes_.size() != prior)
                emit notesChanged();
        }
        if (std::holds_alternative<BackendEvent::ModelsChanged>(payload) ||
            std::holds_alternative<BackendEvent::ProvidersChanged>(payload) ||
            std::holds_alternative<BackendEvent::McpChanged>(payload) ||
            std::holds_alternative<BackendEvent::AssistantChanged>(payload) ||
            std::holds_alternative<BackendEvent::PersonalityChanged>(payload) ||
            std::holds_alternative<BackendEvent::ConversationChanged>(payload) ||
            std::holds_alternative<BackendEvent::ExecutionFinished>(payload))
            refreshComposer();
        if (std::holds_alternative<BackendEvent::ProvidersChanged>(payload) ||
            std::holds_alternative<BackendEvent::ModelsChanged>(payload) ||
            std::holds_alternative<BackendEvent::ModelAvailabilityChanged>(payload)) {
            models_dirty_ = true;
        } else if (std::holds_alternative<BackendEvent::ConversationChanged>(payload) ||
                   std::holds_alternative<BackendEvent::ConversationRemoved>(payload)) {
            list_dirty_ = true;
        } else if (const auto *output = std::get_if<BackendEvent::Output>(&payload)) {
            if (output->conversation != selected_)
                return;
            if (reasoning_period_.isActive() && is_reasoning(output->event)) {
                reasoning_dirty_ = true;
                return;
            }
        } else if (const auto *message = std::get_if<BackendEvent::MessageChanged>(&payload)) {
            if (message->conversation != selected_)
                return;
        } else if (!std::holds_alternative<BackendEvent::ExecutionStarted>(payload) &&
                   !std::holds_alternative<BackendEvent::ExecutionFinished>(payload)) {
            return;
        }
        refreshSoon();
    });
    refreshSoon();
}

QCoro::Task<void> ChatModel::shutdown()
{
    shutting_down_ = true;
    update_.stop();
    reasoning_period_.stop();
    composer_debounce_.stop();
    translation_stop_.request_stop();
    stopSpeech();
    if (composer_task_)
        co_await *composer_task_;
    if (command_task_)
        co_await *command_task_;
    if (refresh_task_)
        co_await *refresh_task_;
}

QString ChatModel::currentChat() const { return key(selected_); }

QString ChatModel::currentModel() const
{
    const auto selected = chat_settings_.value("selectedModel").toString();
    if (model_ids_.contains(selected))
        return selected;
    if (model_ids_.contains(last_used_model_))
        return last_used_model_;
    return models_.isEmpty() ? QString{} : models_.first().toMap().value("key").toString();
}

QString ChatModel::draft() const { return drafts_.value(selected_.value); }

QString ChatModel::workflowInstructions() const
{
    return instruction_drafts_.value(selected_.value, chat_settings_.value("workflowInstructions").toString());
}

void ChatModel::setWorkflowInstructions(const QString &text)
{
    if (!workflow_ || !selected_.isValid() || workflowInstructions() == text)
        return;
    instruction_drafts_.insert(selected_.value, text);
    emit workflowInstructionsChanged();
}

QVariantList ChatModel::draftAttachments() const
{
    QVariantList values;
    for (const auto &attachment : draft_attachments_.value(selected_.value))
        values.append(attachment.filename());
    return values;
}

void ChatModel::setDraft(const QString &text)
{
    if (!selected_.isValid() || draft() == text)
        return;
    drafts_.insert(selected_.value, text);
    emit draftChanged();
}

bool ChatModel::generating() const { return execution_ && !execution_->outcome; }
bool ChatModel::stopping() const { return generating() && execution_->cancellation_requested; }

int ChatModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant ChatModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount())
        return {};
    const auto &row = rows_[index.row()];
    switch (role) {
        case User: return row.user;
        case Answer: return row.answer;
        case Reasoning: return row.reasoning;
        case Status: return row.status;
        case Restricted: return row.restricted;
        case AnswerKey: return key(row.id);
        case AnswerComplete: return row.completed;
        case AnswerAlternatives: return row.alternatives;
        case AnswerModel: return row.model;
        case AnswerModelKey: return row.model_key;
        case RegenerationAvailable: return row.regeneration_available;
        default: return {};
    }
}

QHash<int, QByteArray> ChatModel::roleNames() const
{
    return {{User, "userMessage"}, {Answer, "answer"}, {Reasoning, "reasoning"}, {Status, "statusText"},
        {Restricted, "restrictedContent"}, {AnswerKey, "answerKey"},
        {AnswerComplete, "answerComplete"}, {AnswerAlternatives, "answerAlternatives"}, {AnswerModel, "answerModel"},
        {AnswerModelKey, "answerModelKey"}, {RegenerationAvailable, "regenerationAvailable"}};
}

void ChatModel::newChat(bool privateChat)
{
    if (!shutting_down_ && !command_pending_)
        command_task_ = run(create(privateChat ? StoragePolicy::MemoryOnly : StoragePolicy::Persistent));
}

void ChatModel::deleteChat(const QString &id)
{
    if (!shutting_down_ && !command_pending_)
        command_task_ = run(remove({QUuid{id}}));
}

void ChatModel::copyChat(const QString &id)
{
    if (!shutting_down_ && !command_pending_)
        command_task_ = run(copy({QUuid{id}}));
}

void ChatModel::selectChat(const QString &id)
{
    const auto match = std::ranges::find_if(chats_, [&id](const QVariant &entry) {
        return entry.toMap().value("key").toString() == id;
    });
    if (match != chats_.end())
        setChat({QUuid{id}});
}

void ChatModel::selectModel(const QString &key)
{
    if (shutting_down_ || command_pending_ || generating() || !selected_.isValid())
        return;
    if (key.isEmpty()) {
        if (!chat_settings_.value("selectedModel").toString().isEmpty())
            command_task_ = run(updateModel(selected_, std::nullopt));
    } else if (const auto model = model_ids_.constFind(key); model != model_ids_.cend() &&
        chat_settings_.value("explicitModel").toString() != key) {
        command_task_ = run(updateModel(selected_, *model));
    }
}

void ChatModel::selectAssistant(const QString &key)
{
    const assistant::AssistantId assistant{QUuid{key}};
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid() && assistant.isValid())
        command_task_ = run(updateAssistant(selected_, assistant));
}

QCoro::Task<void> ChatModel::updateAssistant(ConversationId id, assistant::AssistantId assistant)
{
    auto options = (co_await conversations_.get(id)).summary.options;
    if (options.assistant == assistant)
        co_return;
    options.assistant = assistant;
    co_await conversations_.update(id, std::move(options));
    if (id == selected_)
        show(co_await conversations_.get(id));
}

void ChatModel::saveChatSettings(const QVariantMap &values)
{
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid())
        command_task_ = run(update(selected_, values));
}

void ChatModel::previewPrompt(int mode, const QString &text, const QString &assistant_key)
{
    if (!shutting_down_ && !command_pending_ && selected_.isValid() && prompts_)
        command_task_ = run(preview(selected_, static_cast<PromptMode>(mode), text, assistant::AssistantId{QUuid{assistant_key}}));
}

QCoro::Task<void> ChatModel::preview(ConversationId id, PromptMode mode, QString text, assistant::AssistantId assistant)
{
    ConversationOptions options;
    options.prompt_mode = mode;
    options.root_prompt = text;
    options.assistant = assistant;
    const auto fallback = model_ids_.constFind(last_used_model_);
    const auto expanded = co_await prompts_->preview(id, std::move(options),
        fallback == model_ids_.cend() ? std::nullopt : std::optional{*fallback});
    if (id == selected_)
        emit promptPreviewReady(static_cast<int>(mode), text, {
            {"template", expanded.effective_template}, {"text", expanded.text},
            {"warnings", expanded.warnings}, {"context", expanded.context}, {"assistant", key(assistant)}
        });
}

void ChatModel::send()
{
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid() &&
        (!workflow_ || !workflowInstructions().trimmed().isEmpty()) &&
        (!draft().trimmed().isEmpty() || draft_attachments_.contains(selected_.value)))
        command_task_ = run(submit(selected_, draft()));
}

void ChatModel::saveWorkflowInstructions()
{
    if (workflow_ && !shutting_down_ && !command_pending_ && !generating() && selected_.isValid())
        command_task_ = run(saveInstructions(selected_, workflowInstructions()));
}

QCoro::Task<void> ChatModel::saveInstructions(ConversationId id, QString instructions)
{
    auto snapshot = co_await conversations_.get(id);
    snapshot.summary.options.workflow_instructions = instructions;
    co_await conversations_.update(id, std::move(snapshot.summary.options));
    if (instruction_drafts_.value(id.value) == instructions)
        instruction_drafts_.remove(id.value);
    if (id == selected_)
        show(co_await conversations_.get(id));
}

void ChatModel::clearWorkflowHistory(const QString &id)
{
    if (workflow_ && !shutting_down_ && !command_pending_ && !generating() && id == currentChat() && selected_.isValid())
        command_task_ = run(conversations_.clearWorkflowHistory(selected_));
}

void ChatModel::stop()
{
    if (!shutting_down_ && !command_pending_ && generating() && !stopping())
        command_task_ = run(conversations_.cancel(execution_->id));
}

std::optional<ModelId> ChatModel::fallbackModel() const
{
    const auto model = model_ids_.constFind(last_used_model_);
    return model == model_ids_.cend() ? std::nullopt : std::optional{*model};
}

QString ChatModel::modelLabel(const ModelId &id) const
{
    for (const auto &item : models_) {
        const auto row = item.toMap();
        if (row.value("key").toString() == key(id))
            return row.value("label").toString();
    }
    return tr("%1 · %2").arg(id.model, key(id.provider));
}

void ChatModel::refreshComposer()
{
    ++composer_revision_;
    if (!shutting_down_ && selected_.isValid())
        composer_debounce_.start();
}

void ChatModel::changeComposer(QVariantMap state)
{
    if (composer_ != state) {
        composer_ = std::move(state);
        emit composerChanged();
    }
}

QCoro::Task<void> ChatModel::updateComposer(quint64 revision, ConversationId id, QString draft)
{
    if (!id.isValid() || shutting_down_)
        co_return;
    QVariantMap result;
    try {
        const auto instructions = workflow_ ? std::optional{workflowInstructions()} : std::nullopt;
        const auto state = co_await conversations_.composer(id, std::move(draft), fallbackModel(),
            draft_attachments_.value(id.value), false, instructions);
        QVariantList attachment_types;
        for (const auto type : state.attachment_types)
            attachment_types.append(int(type));
        QVariantList parameters;
        QVariantMap effort;
        for (const auto &parameter : state.parameters) {
            const auto schema = parameter.schema.toVariantMap();
            QVariantMap row{{"key", parameter.key}, {"label", parameter.label.isEmpty() ? parameter.key : parameter.label},
                {"help", parameter.description}, {"schema", schema},
                {"value", state.overrides.value(parameter.key).toVariant()},
                {"inherited", state.inherited.value(parameter.key).toVariant()}};
            if (parameter.parameter == InferenceParameter::ReasoningEffort) {
                effort = std::move(row);
            } else {
                const bool slider = parameter.parameter == InferenceParameter::Temperature ||
                    parameter.parameter == InferenceParameter::TopP || parameter.parameter == InferenceParameter::TopK ||
                    parameter.parameter == InferenceParameter::RepetitionPenalty;
                row.insert("slider", slider);
                parameters.append(row);
            }
        }
        const auto &usage = state.usage;
        const QLocale locale;
        const auto format = [&](const std::optional<quint64> &count) {
            return count ? locale.toString(*count) : tr("Unknown");
        };
        result = {{"model", state.model ? key(*state.model) : QString{}},
            {"label", state.model ? modelLabel(*state.model) : QString{}},
            {"parameters", parameters}, {"effort", effort}, {"enabledTools", state.enabled_tools},
            {"attachmentTypes", attachment_types}, {"attachmentError", state.attachment_error},
            {"availableTools", state.available_tools}, {"webSubset", state.web_subset},
            {"assistantContextPolicy", int(state.assistant_context_mode)}, {"managingContext", state.managing_context}, {"contextError", state.context_error},
            {"occupied", format(usage.occupied)}, {"capacity", format(usage.capacity)}, {"free", format(usage.free())},
            {"usable", format(usage.usable())}, {"reserved", format(usage.reserved)}, {"estimated", usage.estimated},
            {"known", usage.capacity.has_value() && usage.occupied.has_value()},
            {"hasCount", usage.occupied.has_value()}, {"overflow", usage.overflows()},
            {"percent", usage.occupied && usage.capacity && *usage.capacity > 0
                ? double(*usage.occupied) / double(*usage.capacity) * 100.0 : 0.0}};
    } catch (const std::exception &exception) {
        LFLOG_TRACE << "Chat context estimate unavailable: " << exception.what();
    }
    if (selected_ == id && revision == composer_revision_ && !shutting_down_)
        changeComposer(std::move(result));
}

void ChatModel::draftInsert(const QString &text)
{
    if (!text.isEmpty()) {
        auto updated = draft();
        if (!updated.isEmpty() && !updated.back().isSpace())
            updated.append(u' ');
        updated.append(text);
        setDraft(updated);
    }
}

void ChatModel::insertTranscript(const QString &workflow, QString text, bool privateSource, bool confirmed)
{
    const ConversationId id{QUuid{workflow}};
    if (!workflow_ || shutting_down_ || command_pending_ || !id.isValid()) {
        emit transcriptHandoffFinished(false, tr("The workflow is unavailable. Try again when it is ready."));
        return;
    }
    command_task_ = run(checkTranscriptHandoff(id, std::move(text), privateSource, confirmed, ++handoff_generation_));
}

void ChatModel::cancelTranscriptHandoff()
{
    ++handoff_generation_;
    LFLOG_DEBUG << "Cancelled Transcript handoff before draft insertion";
}

QCoro::Task<void> ChatModel::checkTranscriptHandoff(ConversationId id, QString text, bool private_source,
    bool confirmed, quint64 generation)
{
    QString failure;
    try {
        const auto snapshot = co_await conversations_.get(id);
        const auto &options = snapshot.summary.options;
        if (generation != handoff_generation_ || shutting_down_)
            co_return;
        if (!options.workflow_instructions) {
            failure = tr("Choose an existing workflow.");
        } else if (private_source && options.storage == StoragePolicy::Persistent && !confirmed) {
            failure = tr("Confirm copying private text into a saved workflow.");
        } else if (text.size() > max_conversation_prompt_characters) {
            failure = tr("The transcript exceeds the workflow limit of %1 characters.")
                .arg(max_conversation_prompt_characters);
        } else if (text.trimmed().isEmpty()) {
            failure = tr("There is no transcript text to add.");
        } else {
            const auto draft = drafts_.value(id.value);
            const auto separator = draft.isEmpty() ? QString{} : QStringLiteral("\n\n");
            if (draft.size() > max_conversation_prompt_characters - separator.size() - text.size()) {
                failure = tr("The combined draft exceeds the workflow limit of %1 characters.")
                    .arg(max_conversation_prompt_characters);
            } else {
                auto combined = draft + separator + text;
                const auto instructions = instruction_drafts_.value(id.value, *options.workflow_instructions);
                LFLOG_DEBUG << "Checking Transcript workflow handoff, characters " << text.size()
                            << ", draft characters " << draft.size() << ", private source " << private_source
                            << ", destination policy " << int(options.storage) << ", confirmed " << confirmed;
                const auto checked = co_await conversations_.composer(id, combined, fallbackModel(),
                    draft_attachments_.value(id.value), true, instructions);
                if (generation != handoff_generation_ || shutting_down_)
                    co_return;
                const auto edited_instructions = instruction_drafts_.constFind(id.value);
                if (drafts_.value(id.value) != draft ||
                    (edited_instructions != instruction_drafts_.cend() && *edited_instructions != instructions)) {
                    failure = tr("The workflow draft changed during the check. Try again.");
                } else if (!checked.model) {
                    failure = tr("Choose a compatible text model for this workflow.");
                } else if (!checked.attachment_error.isEmpty()) {
                    failure = checked.attachment_error;
                } else if (!checked.input_checked) {
                    failure = tr("The workflow changed during the check. Try again.");
                } else if (checked.usage.overflows()) {
                    failure = tr("The combined draft and reply reservation exceed the workflow model’s context limit.");
                } else {
                    drafts_.insert(id.value, std::move(combined));
                    if (selected_ == id)
                        emit draftChanged();
                    else
                        setChat(id);
                    LFLOG_DEBUG << "Staged Transcript text in workflow draft for review";
                    emit transcriptHandoffFinished(true, {});
                    co_return;
                }
            }
        }
    } catch (const std::exception &) {
        LFLOG_TRACE << "Transcript workflow compatibility check failed in conversation service";
        failure = tr("The workflow’s storage or provider could not accept this draft.");
    }
    if (generation == handoff_generation_ && !shutting_down_) {
        LFLOG_TRACE << "Transcript handoff rejected before draft insertion";
        emit transcriptHandoffFinished(false, failure);
    }
}

void ChatModel::attachFile(const QString &chat, const QString &model, const QUrl &file, int modality)
{
    const auto selected_model = model_ids_.constFind(model);
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid() &&
        chat == currentChat() && model == composer_.value("model").toString() && selected_model != model_ids_.cend())
        command_task_ = run(attach(selected_, file, Modality(modality), *selected_model));
}

QCoro::Task<void> ChatModel::attach(ConversationId id, QUrl file, Modality type, ModelId model)
{
    if (draft_attachments_.value(id.value).size() >= 8)
        throw std::invalid_argument{"Attach up to eight files per message."};
    auto attachment = co_await conversations_.authorizeAttachment(id, std::move(file), type, model);
    draft_attachments_[id.value].push_back(std::move(attachment));
    if (id == selected_) {
        emit draftAttachmentsChanged();
        refreshComposer();
    }
}

void ChatModel::removeAttachment(int index)
{
    auto found = draft_attachments_.find(selected_.value);
    if (command_pending_ || found == draft_attachments_.end() || index < 0 || index >= std::ssize(*found))
        return;
    found->erase(found->begin() + index);
    if (found->empty())
        draft_attachments_.erase(found);
    emit draftAttachmentsChanged();
    refreshComposer();
}

void ChatModel::insertTextFile(const QString &chat, const QUrl &file)
{
    if (!shutting_down_ && !command_pending_ && chat == currentChat() && file.isLocalFile())
        command_task_ = run(insertFile(selected_, file.toLocalFile()));
}

QCoro::Task<void> ChatModel::insertFile(ConversationId id, QString path)
{
    const auto read = QtConcurrent::run([path]() -> std::pair<QString, QString> {
        QFile source{path};
        constexpr qint64 limit = 64 * 1024;
        if (!QFileInfo(path).isFile() || !source.open(QIODevice::ReadOnly) || source.isSequential() || source.size() > limit)
            return {{}, tr("Choose a local UTF-8 text file of up to 64 KiB.")};
        const auto bytes = source.read(limit + 1);
        QStringDecoder decoder{QStringDecoder::Utf8};
        const QString text = decoder(bytes);
        if (source.error() != QFileDevice::NoError || bytes.size() > limit || decoder.hasError() || text.contains(QChar::Null))
            return {{}, tr("The file could not be read as UTF-8 text.")};
        return {text, {}};
    });
    const auto [text, error] = co_await read;
    if (id == selected_) {
        if (!error.isEmpty())
            throw std::runtime_error{error.toStdString()};
        draftInsert(text);
    }
}

void ChatModel::setComposerTool(int mask, int subset)
{
    if (shutting_down_ || command_pending_ || !selected_.isValid() || mask <= 0 ||
        (quint32(mask) & ~all_chat_tools) || subset < 0 || (quint32(subset) & ~web_tools))
        return;
    const auto group = quint32(mask);
    const auto available = composer_.value("availableTools").toUInt();
    if (!(available & group))
        return;
    auto enabled = composer_.value("enabledTools").toUInt();
    auto web_subset = composer_.value("webSubset", web_tools).toUInt();
    if (group == web_tools) {
        if (subset)
            web_subset = quint32(subset) & available;
        const quint32 selected = web_subset & available;
        if (!selected)
            web_subset = available & web_tools;
        const bool on = (enabled & available & web_tools) != 0;
        enabled &= ~web_tools;
        if ((subset || !on) && web_subset)
            enabled |= web_subset;
    } else {
        const bool on = (enabled & available & group) != 0;
        if (on)
            enabled &= ~group;
        else
            enabled |= group;
    }
    command_task_ = run(updateTools(selected_, enabled, web_subset));
}

QCoro::Task<void> ChatModel::updateTools(ConversationId id, quint32 enabled, quint32 subset)
{
    co_await conversations_.setTools(id, enabled, subset);
    if (id == selected_) {
        auto updated = composer_;
        updated["enabledTools"] = enabled;
        updated["webSubset"] = subset;
        changeComposer(std::move(updated));
        refreshComposer();
    }
}

void ChatModel::setComposerParameter(const QString &name, const QVariant &value)
{
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid())
        command_task_ = run(conversations_.setParameter(selected_, name, QJsonValue::fromVariant(value), fallbackModel()));
}

void ChatModel::setContextPolicy(int policy)
{
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid()) {
        const auto mode = policy == -1 ? std::nullopt : std::optional{static_cast<ContextMode>(policy)};
        command_task_ = run(conversations_.setContextMode(selected_, mode));
    }
}

void ChatModel::retryContextMaintenance()
{
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid())
        command_task_ = run(conversations_.requestContextMaintenance(selected_, fallbackModel()));
}

void ChatModel::answerAction(const QString &chat, const QString &answer, const QString &action, const QVariant &argument)
{
    if (action == "speech" && speaking_answer_ == answer) {
        stopSpeech();
        return;
    }
    if (!shutting_down_ && !command_pending_ && chat == currentChat() && !QUuid(answer).isNull())
        command_task_ = run(actOnAnswer(ConversationId{QUuid(chat)}, MessageId{QUuid(answer)}, action, argument));
}

void ChatModel::stopSpeech()
{
    if (!speaking_answer_.isEmpty()) {
        speaking_answer_.clear();
        speech_input_.clear();
        speech_.kill();
        emit speechChanged();
    }
}

QCoro::Task<void> ChatModel::actOnAnswer(ConversationId id, MessageId answer, QString action, QVariant argument)
{
    if (action == "info") {
        const auto info = co_await conversations_.answerInfo(id, answer);
        if (id == selected_)
            emit answerInfoReady(key(id), key(answer), {{"model", info.model ? modelLabel(*info.model) : tr("Unknown model")},
                {"interaction", usage_row(info.interaction)}, {"conversation", usage_row(info.conversation, true)}});
    } else if (action == "translation") {
        translation_stop_ = std::stop_source{};
        const auto token = translation_stop_.get_token();
        QString text;
        try {
            text = co_await conversations_.translate(id, answer, argument.toString(), token);
        } catch (const std::exception &) {
            if (!token.stop_requested())
                throw;
            co_return;
        }
        if (id == selected_ && !token.stop_requested())
            emit translationReady(key(id), key(answer), text);
    } else if (action == "delete") {
        stopSpeech();
        co_await conversations_.deleteAnswer(id, answer);
    } else if (action == "branch" || action == "regenerate" || action == "alternative" || action == "model") {
        ConversationId destination;
        if (action == "branch") {
            destination = co_await conversations_.branch(id, answer);
        } else if (action == "alternative") {
            destination = co_await conversations_.selectAnswer(id, answer, MessageId{QUuid(argument.toString())});
        } else {
            const auto choice = model_ids_.constFind(argument.toString());
            if (action == "model" && choice == model_ids_.cend())
                throw std::invalid_argument{"Choose an available model."};
            destination = co_await conversations_.regenerate(id, answer,
                choice == model_ids_.cend() ? std::nullopt : std::optional{*choice});
        }
        if (id == selected_) {
            stopSpeech();
            setChat(destination);
        }
    } else if (action == "copy" || action == "note" || action == "speech") {
        const auto value = co_await conversations_.answerExport(id, answer, false);
        if (id != selected_)
            co_return;
        if (action == "copy") {
            QGuiApplication::clipboard()->setText(formatted_answer(value, argument.toInt(), false));
        } else if (action == "note") {
            const auto snapshot = co_await conversations_.get(id);
            if (id == selected_)
                emit noteDraftReady(key(id), key(answer), value.title, value.messages.at(0).markdown,
                    snapshot.summary.options.storage != StoragePolicy::Persistent);
        } else {
            if (!speechAvailable())
                throw std::invalid_argument{"No local speech playback service is available."};
            stopSpeech();
            if (speech_.state() != QProcess::NotRunning)
                throw std::runtime_error{"Wait for speech playback to stop."};
            speech_input_ = formatted_answer(value, 0, false).toUtf8();
            speaking_answer_ = key(answer);
            emit speechChanged();
            speech_.start(speech_program_, {QStringLiteral("--stdin")});
        }
    }
}

void ChatModel::exportAnswerFile(const QString &chat, const QString &answer, const QUrl &file, int format, bool thread)
{
    if (!shutting_down_ && !command_pending_ && !QUuid(chat).isNull() && !QUuid(answer).isNull())
        command_task_ = run(exportFile(ConversationId{QUuid(chat)}, MessageId{QUuid(answer)}, file, format, thread));
}

QCoro::Task<void> ChatModel::exportFile(ConversationId id, MessageId answer, QUrl file, int format, bool thread)
{
    if (!file.isLocalFile())
        throw std::invalid_argument{"Choose a local file."};
    const auto value = co_await conversations_.answerExport(id, answer, thread);
    const auto output = formatted_answer(value, format, thread).toUtf8();
    const auto path = file.toLocalFile();
    const auto write = QtConcurrent::run([path, output] {
        QSaveFile target{path};
        return target.open(QIODevice::WriteOnly) && target.write(output) == output.size() && target.commit();
    });
    if (!(co_await write))
        throw std::runtime_error{"The answer file could not be saved."};
}

void ChatModel::reloadNotes()
{
    if (!shutting_down_ && !command_pending_)
        command_task_ = run(readNotes());
}

QCoro::Task<void> ChatModel::readNotes()
{
    const auto list = co_await conversations_.notes();
    QVariantList notes;
    for (const auto &note : list)
        notes.append(QVariantMap{{"key", key(note.id)}, {"title", note.title}, {"markdown", note.markdown},
            {"session", key(note.private_session)}, {"private", note.private_session.isValid()}});
    if (notes_ != notes) {
        notes_ = std::move(notes);
        emit notesChanged();
    }
}

void ChatModel::saveNote(const QString &id, const QString &title, const QString &markdown, const QString &origin, const QString &answer)
{
    if (!shutting_down_ && !command_pending_)
        command_task_ = run(createNote(Note{{QUuid(id)}, title, markdown, {}},
            ConversationId{QUuid(origin)}, MessageId{QUuid(answer)}));
}

QCoro::Task<void> ChatModel::createNote(Note note, ConversationId origin, MessageId answer)
{
    const auto id = co_await conversations_.saveNote(std::move(note), origin, answer);
    co_await readNotes();
    emit noteSaved(key(id));
}

void ChatModel::deleteNote(const QString &id)
{
    if (!shutting_down_ && !command_pending_ && !QUuid(id).isNull())
        command_task_ = run(removeNote(DocumentId{QUuid(id)}));
}

QCoro::Task<void> ChatModel::removeNote(DocumentId id)
{
    co_await conversations_.removeNote(id);
    co_await readNotes();
    emit noteDeleted(key(id));
}

QCoro::Task<void> ChatModel::run(QCoro::Task<void> command)
{
    command_pending_ = true;
    emit commandPendingChanged();
    setError({});
    try {
        co_await command;
    } catch (const std::exception &exception) {
        LFLOG_WARN << "Chat command failed: " << exception.what();
        setError(QString::fromUtf8(exception.what()));
    }
    command_pending_ = false;
    emit commandPendingChanged();
    refreshSoon();
}

QCoro::Task<void> ChatModel::create(StoragePolicy storage)
{
    ConversationOptions options;
    options.storage = storage;
    if (workflow_)
        options.workflow_instructions.emplace();
    const auto id = co_await conversations_.create(std::move(options));
    setChat(id);
}

static QString retentionNotice(const ConversationExecution &execution)
{
    const bool answer = std::ranges::any_of(execution.retention_markers, &RetentionMarker::derived_answer);
    if (answer)
        return QObject::tr("Search results and the derived answer were not retained because of the provider’s retention policy.");
    if (!execution.retention_markers.empty())
        return QObject::tr("Search results were not retained because of the provider’s retention policy.");
    return {};
}

QCoro::Task<void> ChatModel::copy(ConversationId id)
{
    const auto conversation = co_await conversations_.get(id);
    auto title = conversation.summary.options.title.simplified();
    title.replace(u'\\', QStringLiteral("\\\\")).replace(u'#', QStringLiteral("\\#"));
    QString markdown = QStringLiteral("# ") + title + QStringLiteral("\n\n");
    for (const auto &message : conversation.messages) {
        const auto execution = std::ranges::find(conversation.executions, message.id, &ConversationExecution::reply);
        if (execution != conversation.executions.end() && execution->deleted)
            continue;
        markdown += (message.role == Message::Role::User ? tr("## You") : tr("## Assistant"))
            + QStringLiteral("\n\n");
        if (execution != conversation.executions.end() &&
            !contentMayPersist(execution->reply_policy.retention, StoragePolicy::Persistent)) {
            markdown += QStringLiteral("> ") + tr("This answer is excluded by the search provider’s retention policy.")
                + QStringLiteral("\n\n");
            continue;
        }
        QString answer;
        for (const auto &part : message.content)
            if (const auto *text = std::get_if<TextContent>(&part))
                answer += text->text;
        if (!answer.isEmpty())
            markdown += answer + QStringLiteral("\n\n");
        if (execution != conversation.executions.end()) {
            if (!execution->detail.isEmpty())
                markdown += QStringLiteral("> ") + execution->detail.simplified() + QStringLiteral("\n\n");
            if (const auto notice = retentionNotice(*execution); !notice.isEmpty())
                markdown += QStringLiteral("> ") + notice + QStringLiteral("\n\n");
        }
    }
    QGuiApplication::clipboard()->setText(markdown);
}

QCoro::Task<void> ChatModel::remove(ConversationId id)
{
    co_await conversations_.remove(id);
    drafts_.remove(id.value);
    instruction_drafts_.remove(id.value);
    draft_attachments_.remove(id.value);
    if (selected_ == id)
        setChat({});
}

QCoro::Task<void> ChatModel::update(ConversationId id, QVariantMap values)
{
    auto snapshot = co_await conversations_.get(id);
    auto options = std::move(snapshot.summary.options);
    const auto name = values.value("name").toString().trimmed();
    if (name.isEmpty())
        throw std::invalid_argument{"Enter a chat name."};
    options.title = name;
    if (values.contains("assistant")) {
        const assistant::AssistantId assistant{QUuid{values.value("assistant").toString()}};
        if (!assistant.isValid())
            throw std::invalid_argument{"Select an assistant."};
        options.assistant = assistant;
    }
    if (values.contains("contextHelper")) {
        options.context_helper = {QUuid(values.value("contextHelper").toString())};
    }
    if (values.contains("translationHelper"))
        options.translation_helper = {QUuid(values.value("translationHelper").toString())};
    if (values.contains("rootPrompt"))
        options.root_prompt = values.value("rootPrompt").toString();
    if (values.contains("promptMode"))
        options.prompt_mode = static_cast<PromptMode>(values.value("promptMode").toInt());
    options.context_tokens = integer_setting(values, "contextTokens");
    options.defaults.max_output_tokens = integer_setting(values, "maxOutputTokens");
    options.defaults.temperature = real_setting(values, "temperature");
    options.defaults.top_p = real_setting(values, "topP");
    if (const auto top_k = integer_setting(values, "topK"))
        options.defaults.top_k = quint32(*top_k);
    else
        options.defaults.top_k.reset();

    const auto timeout = [&values](const char *key) -> std::optional<std::chrono::seconds> {
        if (const auto seconds = integer_setting(values, key))
            return std::chrono::seconds{*seconds};
        return std::nullopt;
    };
    options.timeouts = {timeout("httpTimeout"), timeout("answerTimeout")};
    co_await conversations_.update(id, std::move(options));
    if (id == selected_)
        show(co_await conversations_.get(id));
    emit chatSettingsSaved();
}

QCoro::Task<void> ChatModel::updateModel(ConversationId id, std::optional<ModelId> model)
{
    auto snapshot = co_await conversations_.get(id);
    const bool has_attachments = draft_attachments_.contains(id.value) ||
        std::ranges::any_of(snapshot.messages, [](const auto &message) {
            return std::ranges::any_of(message.content, [](const auto &part) {
                return std::holds_alternative<AttachmentContent>(part);
            });
        });
    auto options = std::move(snapshot.summary.options);
    options.model = model;
    co_await conversations_.update(id, std::move(options), !model);
    if (id == selected_) {
        show(co_await conversations_.get(id));
        if (id == selected_ && has_attachments) {
            const auto checked = co_await conversations_.composer(id, draft(), fallbackModel(),
                draft_attachments_.value(id.value), true);
            if (id == selected_ && !checked.attachment_error.isEmpty())
                setError(checked.attachment_error);
        }
    }
}

QCoro::Task<void> ChatModel::submit(ConversationId id, QString text)
{
    SubmitMessage message{{}, {}, {}, {}};
    const auto instructions = workflow_ ? std::optional{workflowInstructions()} : std::nullopt;
    message.workflow_instructions = instructions;
    if (!text.isEmpty())
        message.content.emplace_back(TextContent{text});
    for (const auto &attachment : draft_attachments_.value(id.value))
        message.content.emplace_back(attachment);
    if (const auto fallback = model_ids_.constFind(last_used_model_); fallback != model_ids_.cend())
        message.fallback_model = *fallback;
    co_await conversations_.submit(id, std::move(message));
    if (instructions && instruction_drafts_.value(id.value) == *instructions)
        instruction_drafts_.remove(id.value);
    if (draft_attachments_.remove(id.value) && id == selected_) {
        emit draftAttachmentsChanged();
        refreshComposer();
    }
    auto snapshot = co_await conversations_.get(id);
    if (snapshot.summary.last_model) {
        last_used_model_ = key(*snapshot.summary.last_model);
        emit currentModelChanged();
    }
    // Private and temporary model use can seed new chats in this session only.
    if (profile_ && snapshot.summary.options.storage == StoragePolicy::Persistent)
        profile_->setValue(workflow_ ? workflow_model_setting : last_model_setting, last_used_model_);
    if (id == selected_)
        show(std::move(snapshot));
    if (drafts_.value(id.value) == text) {
        drafts_.remove(id.value);
        if (id == selected_)
            emit draftChanged();
    }
}

void ChatModel::refreshSoon()
{
    if (!shutting_down_ && !update_.isActive())
        update_.start();
}

QCoro::Task<void> ChatModel::refresh()
{
    try {
        if (std::exchange(list_dirty_, false)) {
            QVariantList chats;
            const auto summaries = co_await conversations_.list();
            bool selected_exists = false;
            auto grouped = summaries;
            std::stable_partition(grouped.begin(), grouped.end(), [](const ConversationSummary &chat) {
                return chat.options.storage != StoragePolicy::Persistent;
            });
            for (const auto &chat : grouped) {
                if (bool(chat.options.workflow_instructions) != workflow_)
                    continue;
                chats.append(QVariantMap{{"key", key(chat.id)}, {"label", chat.options.title},
                    {"private", chat.options.storage != StoragePolicy::Persistent},
                    {"section", workflow_
                        ? (chat.options.storage == StoragePolicy::Persistent ? tr("Saved workflows") : tr("Private workflows"))
                        : (chat.options.storage == StoragePolicy::Persistent ? tr("Saved chats") : tr("Private chats"))}});
                selected_exists |= chat.id == selected_;
            }
            if (chats_ != chats) {
                chats_ = std::move(chats);
                emit chatsChanged();
            }
            if (!selected_exists) {
                const auto first = std::ranges::find_if(summaries, [this](const auto &summary) {
                    return bool(summary.options.workflow_instructions) == workflow_;
                });
                setChat(first == summaries.end() ? ConversationId{} : first->id);
            }
        }
        if (selected_.isValid()) {
            const auto id = selected_;
            try {
                auto snapshot = co_await conversations_.get(id);
                if (id == selected_)
                    show(std::move(snapshot));
            } catch (...) {
                if (id == selected_ && !list_dirty_)
                    throw;
            }
        }
        if (std::exchange(models_dirty_, false)) {
            loading_models_ = true;
            emit loadingModelsChanged();
            co_await loadModels();
        }
    } catch (const std::exception &exception) {
        LFLOG_ERROR << "Could not refresh chat state or model choices: " << exception.what();
        setError(QString::fromUtf8(exception.what()));
    }
    if (loading_models_) {
        loading_models_ = false;
        emit loadingModelsChanged();
    }
}

QCoro::Task<void> ChatModel::loadModels()
{
    LFLOG_TRACE << "Loading chat model choices from the configured catalog";
    const auto providers = co_await model_service_.providers();
    QHash<QUuid, const ProviderConfig *> by_id;
    for (const auto &provider : providers) {
        by_id.insert(provider.id.value, &provider);
        LFLOG_TRACE << "Chat catalog provider " << key(provider.id).toStdString()
                    << ", type=" << provider.type.toStdString()
                    << ", deployment=" << deployment_name(provider.deployment)
                    << ", enabled=" << provider.enabled;
    }

    QVariantList choices;
    QHash<QString, ModelId> ids;
    qsizetype private_models = 0;
    const auto catalog = co_await model_service_.models();
    for (const auto &model : catalog) {
        const auto *provider = by_id.value(model.id.provider.value);
        const auto id = key(model.id);
        const char *exclusion = nullptr;
        if (!provider || !provider->enabled) {
            exclusion = "provider is missing or disabled";
        } else if (!private_inference_provider(provider->deployment)) {
            exclusion = "provider is not configured for private inference";
        } else {
            ++private_models;
            exclusion = model_exclusion(model);
        }

        LFLOG_TRACE << "Chat catalog model " << id.toStdString() << ": "
                    << (exclusion ? exclusion : "eligible for chat");
        if (!exclusion) {
            choices.append(QVariantMap{{"key", id}, {"label", tr("%1 · %2").arg(model.name, provider->name)}});
            ids.insert(id, model.id);
        }
    }

    LFLOG_DEBUG << "Chat model catalog: " << providers.size() << " configured providers, " << catalog.size()
                << " enabled models on enabled providers, " << private_models << " on private providers, "
                << choices.size() << " eligible for chat";
    QString availability;
    if (catalog.empty()) {
        availability = tr("Enable a model and its provider in Models.");
    } else if (private_models == 0) {
        availability = tr("Add a local model in Settings → Models. If you trust your server as private infrastructure, edit its provider and set Deployment to Private server (localhost or LAN).");
    } else if (choices.isEmpty()) {
        availability = tr("No enabled private model supports streaming text chat. Check its capabilities in Models.");
    }
    if (availability != model_availability_) {
        if (!availability.isEmpty())
            LFLOG_INFO << "The chat model picker is empty; see the catalog summary and model eligibility in the log";
        model_availability_ = std::move(availability);
        emit modelAvailabilityChanged();
    }
    model_ids_ = std::move(ids);
    if (models_ != choices) {
        models_ = std::move(choices);
        emit modelsChanged();
        emit currentModelChanged();
    }
}

void ChatModel::setChat(ConversationId id)
{
    if (selected_ == id)
        return;
    translation_stop_.request_stop();
    stopSpeech();
    selected_ = id;
    changeComposer({});
    reasoning_period_.stop();
    reasoning_dirty_ = false;
    setChatSettings({});
    execution_.reset();
    beginResetModel();
    rows_.clear();
    endResetModel();
    setError({});
    emit currentChatChanged();
    emit draftAttachmentsChanged();
    emit currentModelChanged();
    emit draftChanged();
    emit workflowInstructionsChanged();
    emit executionChanged();
    refreshSoon();
}

void ChatModel::show(Conversation snapshot)
{
    const auto &options = snapshot.summary.options;
    const auto selected = snapshot.summary.selectedModel();
    const auto old_instructions = chat_settings_.value("workflowInstructions").toString();
    setChatSettings({
        {"name", options.title}, {"assistant", key(options.assistant)},
        {"workflowInstructions", options.workflow_instructions.value_or(QString{})},
        {"explicitModel", options.model ? key(*options.model) : QString{}},
        {"selectedModel", selected ? key(*selected) : QString{}}, {"rootPrompt", options.root_prompt}, {"promptMode", static_cast<int>(options.prompt_mode)},
        {"httpTimeout", seconds_text(options.timeouts.http)}, {"answerTimeout", seconds_text(options.timeouts.answer)},
        {"contextTokens", number_text(options.context_tokens)},
        {"maxOutputTokens", number_text(options.defaults.max_output_tokens)},
        {"temperature", number_text(options.defaults.temperature)}, {"topP", number_text(options.defaults.top_p)},
        {"topK", number_text(options.defaults.top_k)},
        {"contextHelper", key(options.context_helper)}, {"translationHelper", key(options.translation_helper)},
        {"contextPolicyOverride", options.context_mode ? int(*options.context_mode) : -1},
        {"lockedContextPolicy", snapshot.summary.locked_context_mode ? int(*snapshot.summary.locked_context_mode) : -1}, {"private", options.storage != StoragePolicy::Persistent}
    });
    if (options.workflow_instructions && *options.workflow_instructions != old_instructions)
        emit workflowInstructionsChanged();
    reasoning_dirty_ = false;
    int row_index = 0;
    for (const auto &message : snapshot.messages) {
        Row row{message.id, message.role == Message::Role::User, {}, {}, {}};
        const auto omit_instructions = options.workflow_instructions && row.user && !message.content.empty();
        for (auto part_it = message.content.begin() + int(omit_instructions); part_it != message.content.end(); ++part_it) {
            const auto &part = *part_it;
            if (const auto *answer = std::get_if<TextContent>(&part))
                row.answer += answer->text;
            else if (const auto *attachment = std::get_if<AttachmentContent>(&part))
                row.answer += QStringLiteral("\n%1\n").arg(tr("Attachment: %1").arg(attachment->filename().simplified()));
            else if (const auto *reasoning = std::get_if<ReasoningContent>(&part))
                row.reasoning += reasoning->text;
        }
        if (!row.user) {
            const auto execution = std::ranges::find(snapshot.executions, message.id, &ConversationExecution::reply);
            if (execution != snapshot.executions.end()) {
                if (execution->deleted)
                    continue;
                row.restricted = !contentMayPersist(execution->reply_policy.retention, StoragePolicy::Persistent) ||
                    std::ranges::any_of(execution->retention_markers, &RetentionMarker::derived_answer);
                row.completed = execution->outcome.has_value();
                if (execution->model) {
                    row.model = modelLabel(*execution->model);
                    row.model_key = key(*execution->model);
                    row.regeneration_available = execution->root_snapshot.has_value();
                }
                const auto &prompt = snapshot.messages.at((execution - snapshot.executions.begin()) * 2);
                for (const auto &alternative : snapshot.alternatives)
                    if (alternative.prompt == prompt.id)
                        row.alternatives.append(QVariantMap{{"id", key(alternative.message.id)},
                            {"label", alternative.execution.model ? modelLabel(*alternative.execution.model) : tr("Unknown model")}});
                if (execution->outcome) {
                    const auto notice = retentionNotice(*execution);
                    row.status = execution->detail;
                    if (!notice.isEmpty())
                        row.status += (row.status.isEmpty() ? QString{} : QStringLiteral(" ")) + notice;
                    if (row.status.isEmpty() && row.answer.isEmpty())
                        row.status = tr("No answer text.");
                } else {
                    row.status = execution->cancellation_requested ? tr("Stopping…") : tr("Generating…");
                }

                if (!execution->outcome && !row.reasoning.isEmpty()) {
                    if (row_index >= rowCount() || rows_[row_index].reasoning.isEmpty()) {
                        reasoning_period_.start();
                    } else if (row.reasoning != rows_[row_index].reasoning) {
                        const auto &previous = rows_[row_index];
                        const bool reply_started = previous.answer.trimmed().isEmpty() && !row.answer.trimmed().isEmpty();
                        if (!reasoning_period_.isActive() || reply_started) {
                            reasoning_period_.start();
                        } else {
                            row.reasoning = previous.reasoning;
                            reasoning_dirty_ = true;
                        }
                    }
                }
            }
        }
        if (row_index >= rowCount()) {
            beginInsertRows({}, row_index, row_index);
            rows_.push_back(std::move(row));
            endInsertRows();
        } else if (rows_[row_index] != row) {
            rows_[row_index] = std::move(row);
            emit dataChanged(index(row_index), index(row_index));
        }
        ++row_index;
    }
    if (row_index < rowCount()) {
        beginRemoveRows({}, row_index, rowCount() - 1);
        rows_.resize(row_index);
        endRemoveRows();
    }
    if (!speaking_answer_.isEmpty() && std::ranges::none_of(rows_, [this](const Row &row) {
            return key(row.id) == speaking_answer_;
        }))
        stopSpeech();
    const auto was_generating = generating();
    const auto was_stopping = stopping();
    if (snapshot.executions.empty())
        execution_.reset();
    else {
        const auto &last = snapshot.executions.back();
        execution_ = ExecutionState{last.id, last.outcome, last.cancellation_requested};
    }
    if (!generating())
        reasoning_period_.stop();
    if (was_generating != generating() || was_stopping != stopping())
        emit executionChanged();
}

void ChatModel::setChatSettings(QVariantMap settings)
{
    if (settings != chat_settings_) {
        const bool model_changed = settings.value("selectedModel") != chat_settings_.value("selectedModel");
        chat_settings_ = std::move(settings);
        emit chatSettingsChanged();
        if (model_changed)
            emit currentModelChanged();
    }
}

void ChatModel::setError(QString error)
{
    if (error_ == error)
        return;
    error_ = std::move(error);
    emit errorChanged();
}

} // namespace gloriosus
