#include "chatmodel.h"

#include <gloriosus/logging.h>

#include <QClipboard>
#include <QGuiApplication>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace gloriosus {
namespace {

enum Role { User = Qt::UserRole + 1, Answer, Reasoning, Status };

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

} // namespace

ChatModel::ChatModel(IConversationService &conversations, IModelService &models, IEventSource &events, IPromptService *prompts)
    : conversations_{conversations}, model_service_{models}, prompts_{prompts}
{
    using namespace std::chrono_literals;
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
    if (command_task_)
        co_await *command_task_;
    if (refresh_task_)
        co_await *refresh_task_;
}

QString ChatModel::currentChat() const { return key(selected_); }

QString ChatModel::currentModel() const
{
    if (const auto it = model_choices_.constFind(selected_.value); it != model_choices_.cend())
        return *it;
    return models_.isEmpty() ? QString{} : models_.first().toMap().value("key").toString();
}

QString ChatModel::draft() const { return drafts_.value(selected_.value); }

void ChatModel::setDraft(const QString &text)
{
    if (!selected_.isValid() || draft() == text)
        return;
    drafts_.insert(selected_.value, text.left(16 * 1024));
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
        default: return {};
    }
}

QHash<int, QByteArray> ChatModel::roleNames() const
{
    return {{User, "userMessage"}, {Answer, "answer"}, {Reasoning, "reasoning"}, {Status, "statusText"}};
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
    const auto model = model_ids_.constFind(key);
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid() &&
        model != model_ids_.cend() && model_choices_.value(selected_.value) != key)
        command_task_ = run(updateModel(selected_, *model));
}

void ChatModel::saveChatSettings(const QVariantMap &values)
{
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid())
        command_task_ = run(update(selected_, values));
}

void ChatModel::previewPrompt(int mode, const QString &text)
{
    if (!shutting_down_ && !command_pending_ && selected_.isValid() && prompts_)
        command_task_ = run(preview(selected_, static_cast<PromptMode>(mode), text));
}

QCoro::Task<void> ChatModel::preview(ConversationId id, PromptMode mode, QString text)
{
    ConversationOptions options;
    options.prompt_mode = mode;
    options.root_prompt = text;
    const auto expanded = co_await prompts_->preview(id, std::move(options));
    if (id == selected_)
        emit promptPreviewReady(static_cast<int>(mode), text, {
            {"template", expanded.effective_template}, {"text", expanded.text},
            {"warnings", expanded.warnings}, {"context", expanded.context}
        });
}

void ChatModel::send()
{
    const auto model = model_ids_.constFind(currentModel());
    if (!shutting_down_ && !command_pending_ && !generating() && selected_.isValid() &&
        model != model_ids_.cend() && !draft().trimmed().isEmpty())
        command_task_ = run(submit(selected_, *model, draft()));
}

void ChatModel::stop()
{
    if (!shutting_down_ && !command_pending_ && generating() && !stopping())
        command_task_ = run(conversations_.cancel(execution_->id));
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
    setChat(co_await conversations_.create(std::move(options)));
}

QCoro::Task<void> ChatModel::copy(ConversationId id)
{
    const auto conversation = co_await conversations_.get(id);
    auto title = conversation.summary.options.title.simplified();
    title.replace(u'\\', QStringLiteral("\\\\")).replace(u'#', QStringLiteral("\\#"));
    QString markdown = QStringLiteral("# ") + title + QStringLiteral("\n\n");
    for (const auto &message : conversation.messages) {
        markdown += (message.role == Message::Role::User ? tr("## You") : tr("## Assistant"))
            + QStringLiteral("\n\n");
        QString answer;
        QString reasoning;
        for (const auto &part : message.content) {
            if (const auto *text = std::get_if<TextContent>(&part))
                answer += text->text;
            else if (const auto *thought = std::get_if<ReasoningContent>(&part))
                reasoning += thought->text;
        }
        if (!reasoning.isEmpty()) {
            reasoning.replace(u'\n', QStringLiteral("\n> "));
            markdown += QStringLiteral("> **") + tr("Reasoning") + QStringLiteral("**\n>\n> ")
                + reasoning + QStringLiteral("\n\n");
        }
        if (!answer.isEmpty())
            markdown += answer + QStringLiteral("\n\n");
        const auto execution = std::ranges::find(conversation.executions, message.id, &ConversationExecution::reply);
        if (execution != conversation.executions.end() && !execution->detail.isEmpty())
            markdown += QStringLiteral("> ") + execution->detail.simplified() + QStringLiteral("\n\n");
    }
    QGuiApplication::clipboard()->setText(markdown);
}

QCoro::Task<void> ChatModel::remove(ConversationId id)
{
    co_await conversations_.remove(id);
    drafts_.remove(id.value);
    model_choices_.remove(id.value);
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

QCoro::Task<void> ChatModel::updateModel(ConversationId id, ModelId model)
{
    auto snapshot = co_await conversations_.get(id);
    auto options = std::move(snapshot.summary.options);
    options.model = model;
    co_await conversations_.update(id, std::move(options));
    const auto model_key = key(model);
    LFLOG_TRACE << "Chat selected model " << model_key.toStdString();
    model_choices_.insert(id.value, model_key);
    if (selected_ == id)
        emit currentModelChanged();
}

QCoro::Task<void> ChatModel::submit(ConversationId id, ModelId model, QString text)
{
    SubmitMessage message{{TextContent{text}}, model, {}};
    co_await conversations_.submit(id, std::move(message));
    if (id == selected_)
        show(co_await conversations_.get(id));
    model_choices_.insert(id.value, key(model));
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
                chats.append(QVariantMap{{"key", key(chat.id)}, {"label", chat.options.title},
                    {"section", chat.options.storage == StoragePolicy::Persistent ? tr("Saved chats") : tr("Private chats")}});
                if (chat.options.model && !model_choices_.contains(chat.id.value))
                    model_choices_.insert(chat.id.value, key(*chat.options.model));
                selected_exists |= chat.id == selected_;
            }
            if (chats_ != chats) {
                chats_ = std::move(chats);
                emit chatsChanged();
            }
            if (!selected_exists)
                setChat(summaries.empty() ? ConversationId{} : summaries.front().id);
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
        } else if (provider->deployment != ProviderConfig::Deployment::LocalServer) {
            exclusion = "provider is not configured as a private server";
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
                << " enabled models on enabled providers, " << private_models << " on private servers, "
                << choices.size() << " eligible for chat";
    QString availability;
    if (catalog.empty()) {
        availability = tr("Enable a model and its provider in Models.");
    } else if (private_models == 0) {
        availability = tr("Chat uses private servers. If your server is private infrastructure, edit its provider in Models and set Deployment to Private server (localhost or LAN).");
    } else if (choices.isEmpty()) {
        availability = tr("No enabled model on a private server supports streaming text chat. Check its capabilities in Models.");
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
    selected_ = id;
    reasoning_period_.stop();
    reasoning_dirty_ = false;
    setChatSettings({});
    execution_.reset();
    beginResetModel();
    rows_.clear();
    endResetModel();
    setError({});
    emit currentChatChanged();
    emit currentModelChanged();
    emit draftChanged();
    emit executionChanged();
    refreshSoon();
}

void ChatModel::show(Conversation snapshot)
{
    const auto &options = snapshot.summary.options;
    setChatSettings({
        {"name", options.title}, {"rootPrompt", options.root_prompt}, {"promptMode", static_cast<int>(options.prompt_mode)},
        {"httpTimeout", seconds_text(options.timeouts.http)}, {"answerTimeout", seconds_text(options.timeouts.answer)},
        {"contextTokens", number_text(options.context_tokens)},
        {"maxOutputTokens", number_text(options.defaults.max_output_tokens)},
        {"temperature", number_text(options.defaults.temperature)}, {"topP", number_text(options.defaults.top_p)},
        {"topK", number_text(options.defaults.top_k)}
    });
    reasoning_dirty_ = false;
    int row_index = 0;
    for (const auto &message : snapshot.messages) {
        Row row{message.id, message.role == Message::Role::User, {}, {}, {}};
        for (const auto &part : message.content) {
            if (const auto *answer = std::get_if<TextContent>(&part))
                row.answer += answer->text;
            else if (const auto *reasoning = std::get_if<ReasoningContent>(&part))
                row.reasoning += reasoning->text;
        }
        if (!row.user) {
            const auto execution = std::ranges::find(snapshot.executions, message.id, &ConversationExecution::reply);
            if (execution != snapshot.executions.end()) {
                if (execution->outcome)
                    row.status = execution->detail.isEmpty() && row.answer.isEmpty() ? tr("No answer text.") : execution->detail;
                else
                    row.status = execution->cancellation_requested ? tr("Stopping…") : tr("Generating…");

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
    const auto was_generating = generating();
    const auto was_stopping = stopping();
    execution_ = snapshot.executions.empty() ? std::nullopt
        : std::optional{std::move(snapshot.executions.back())};
    if (!generating())
        reasoning_period_.stop();
    if (was_generating != generating() || was_stopping != stopping())
        emit executionChanged();
}

void ChatModel::setChatSettings(QVariantMap settings)
{
    if (settings != chat_settings_) {
        chat_settings_ = std::move(settings);
        emit chatSettingsChanged();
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
