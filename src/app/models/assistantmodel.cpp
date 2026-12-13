#include "assistantmodel.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace gloriosus {
namespace {

template<class Tag>
QString key(Id<Tag> id)
{
    return id.isValid() ? id.value.toString(QUuid::WithoutBraces) : QString{};
}

QString model_key(const ModelId &id) { return key(id.provider) + u'/' + id.model; }

std::optional<ModelId> model_id(const QString &value)
{
    const auto slash = value.indexOf(u'/');
    if (value.isEmpty())
        return {};
    if (slash < 0)
        throw std::invalid_argument{"Select a valid preferred model."};
    return ModelId{{QUuid{value.first(slash)}}, value.sliced(slash + 1)};
}

template<class T>
QString number(const std::optional<T> &value)
{
    return value ? QString::number(*value, 'g', std::numeric_limits<double>::max_digits10) : QString{};
}

template<>
QString number(const std::optional<quint64> &value)
{
    return value ? QString::number(*value) : QString{};
}

template<class T>
std::optional<T> parse(const QVariantMap &draft, const char *field)
{
    const auto text = draft.value(QLatin1String(field)).toString().trimmed();
    if (text.isEmpty())
        return {};
    bool ok = false;
    T result;
    if constexpr (std::is_floating_point_v<T>)
        result = text.toDouble(&ok);
    else
        result = text.toULongLong(&ok);
    if (!ok)
        throw std::invalid_argument{"Enter a valid number for each inference default."};
    return result;
}

} // namespace

AssistantModel::AssistantModel(assistant::IAssistantService &service, IEventSource &events, IModelService &models)
    : service_{service}, model_service_{models}
{
    refresh_timer_.setSingleShot(true);
    refresh_timer_.setInterval(25);
    connect(&refresh_timer_, &QTimer::timeout, this, [this] {
        if (busy_ || (refresh_task_ && !refresh_task_->isReady())) {
            refresh_timer_.start();
            return;
        }
        refresh_task_ = refresh();
    });
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        if (!stopping_ && (std::holds_alternative<BackendEvent::AssistantChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::PersonalityChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::DefaultAssistantChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::ProvidersChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::ModelsChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::ModelAvailabilityChanged>(event.payload)))
            refresh_timer_.start();
    });
    refresh_timer_.start();
}

QCoro::Task<void> AssistantModel::shutdown()
{
    stopping_ = true;
    refresh_timer_.stop();
    if (command_task_)
        co_await *command_task_;
    if (refresh_task_)
        co_await *refresh_task_;
}

QString AssistantModel::neutralKey() const { return key(assistant::neutral_id); }

void AssistantModel::setError(QString message)
{
    if (error_ == message)
        return;
    error_ = std::move(message);
    emit errorChanged();
}

void AssistantModel::clearError() { setError({}); }

void AssistantModel::refreshCatalog()
{
    if (!stopping_)
        refresh_timer_.start();
}

QCoro::Task<void> AssistantModel::refresh()
{
    try {
        const auto previous_profile = catalog_.profile_template;
        catalog_ = co_await service_.catalog();
        QVariantList models;
        const auto providers = co_await model_service_.providers();
        const auto available = co_await model_service_.models();
        for (const auto &model : available) {
            const auto provider = std::ranges::find(providers, model.id.provider, &ProviderConfig::id);
            if (provider != providers.end())
                models.append(QVariantMap{{"key", model_key(model.id)},
                    {"label", tr("%1 · %2").arg(model.name, provider->name)}});
        }
        QVariantList assistants;
        QVariantList personalities;
        for (const auto &value : catalog_.assistants) {
            const bool is_default = value.id == catalog_.default_id;
            assistants.append(QVariantMap{{"key", key(value.id)}, {"name", value.name},
                {"label", is_default ? tr("%1 · Default").arg(value.name) : value.name},
                {"description", value.description}, {"instructions", value.root.text},
                {"mode", int(value.root.mode)}, {"personality", key(value.personality)}, {"default", is_default},
                {"contextPolicy", int(value.default_context_mode)},
                {"model", value.preferred_model ? model_key(*value.preferred_model) : QString{}},
                {"temperature", number(value.defaults.temperature)}, {"topP", number(value.defaults.top_p)},
                {"outputDefault", number(value.defaults.max_output_tokens)}, {"updatedAt", value.updated_at}});
        }
        for (const auto &value : catalog_.personalities) {
            personalities.append(QVariantMap{{"key", key(value.id)}, {"name", value.name},
                {"label", value.packaged ? tr("%1 · Packaged").arg(value.name) : value.name},
                {"description", value.description}, {"instructions", value.instructions},
                {"packaged", value.packaged}, {"updatedAt", value.updated_at}});
        }
        if (assistants_ != assistants || personalities_ != personalities || models_ != models || previous_profile != catalog_.profile_template) {
            assistants_ = std::move(assistants);
            personalities_ = std::move(personalities);
            models_ = std::move(models);
            emit catalogChanged();
        }
    } catch (const std::exception &error) {
        setError(QString::fromUtf8(error.what()));
    }
}

assistant::Definition AssistantModel::definition(const QVariantMap &draft) const
{
    assistant::Definition value;
    value.id = {QUuid{draft.value("key").toString()}};
    if (const auto saved = std::ranges::find(catalog_.assistants, value.id, &assistant::Definition::id);
            saved != catalog_.assistants.end())
        value = *saved;
    value.name = draft.value("name").toString();
    value.description = draft.value("description").toString();
    value.root = {static_cast<PromptMode>(draft.value("mode").toInt()), draft.value("instructions").toString()};
    value.personality = {QUuid{draft.value("personality").toString()}};
    value.preferred_model = model_id(draft.value("model").toString());
    if (draft.contains("contextPolicy"))
        value.default_context_mode = static_cast<ContextMode>(draft.value("contextPolicy").toInt());
    value.defaults.temperature = parse<double>(draft, "temperature");
    value.defaults.top_p = parse<double>(draft, "topP");
    value.defaults.max_output_tokens = parse<quint64>(draft, "outputDefault");
    value.updated_at = draft.value("updatedAt").toLongLong();
    return value;
}

QCoro::Task<void> AssistantModel::command(QCoro::Task<void> task)
{
    busy_ = true;
    emit busyChanged();
    clearError();
    try {
        co_await task;
    } catch (const std::exception &error) {
        setError(QString::fromUtf8(error.what()));
    }
    busy_ = false;
    emit busyChanged();
}

void AssistantModel::save(bool personality, const QVariantMap &draft)
{
    if (!busy_ && !stopping_)
        command_task_ = command(saveDraft(personality, draft));
}

QCoro::Task<void> AssistantModel::saveDraft(bool personality, QVariantMap draft)
{
    QString id;
    if (personality) {
        assistant::Personality value{{QUuid{draft.value("key").toString()}}, draft.value("name").toString(),
            draft.value("description").toString(), draft.value("instructions").toString(),
            false, 0, draft.value("updatedAt").toLongLong()};
        id = key(co_await service_.save(std::move(value)));
    } else {
        id = key(co_await service_.save(definition(draft)));
    }
    if (refresh_task_ && !refresh_task_->isReady())
        co_await *refresh_task_;
    co_await refresh();
    emit saved(id);
}

void AssistantModel::remove(bool personality, const QString &id)
{
    if (!busy_ && !stopping_)
        command_task_ = command(personality ? service_.remove(assistant::PersonalityId{QUuid{id}}) :
            service_.remove(assistant::AssistantId{QUuid{id}}));
}

void AssistantModel::designateDefault(const QString &id)
{
    if (!busy_ && !stopping_)
        command_task_ = command(service_.designateDefault({QUuid{id}}));
}

void AssistantModel::preview(const QVariantMap &draft)
{
    if (!busy_ && !stopping_)
        command_task_ = command(previewDraft(draft));
}

QCoro::Task<void> AssistantModel::previewDraft(QVariantMap draft)
{
    const auto preview = co_await service_.preview(definition(draft));
    emit previewReady({{"template", preview.effective_template}, {"text", preview.text},
        {"warnings", preview.warnings}, {"context", preview.context}, {"parent", preview.parent_template}});
}

void AssistantModel::exportFile(bool personality, const QString &id, const QUrl &file)
{
    if (!busy_ && !stopping_ && file.isLocalFile())
        command_task_ = command(personality ? service_.exportFile(assistant::PersonalityId{QUuid{id}}, file.toLocalFile()) :
            service_.exportFile(assistant::AssistantId{QUuid{id}}, file.toLocalFile()));
}

void AssistantModel::importFile(bool personality, const QUrl &file)
{
    if (!busy_ && !stopping_ && file.isLocalFile())
        command_task_ = command(importDefinition(personality, file.toLocalFile()));
}

QCoro::Task<void> AssistantModel::importDefinition(bool personality, QString path)
{
    const auto result = co_await service_.importFile(std::move(path), !personality);
    if (refresh_task_ && !refresh_task_->isReady())
        co_await *refresh_task_;
    co_await refresh();
    emit imported(personality ? key(result.personality) : key(result.assistant), result.warnings.join(u'\n'));
}

} // namespace gloriosus
