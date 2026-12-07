#include "modelcatalog.h"

#include <QTimer>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace gloriosus {
namespace {

enum Role { NameRole = Qt::UserRole + 1, DetailsRole, SelectableRole };

QString string(const QVariantMap &values, const QString &key)
{
    return values.value(key).toString();
}

ProviderId provider_id(const QString &value)
{
    return {QUuid::fromString(value)};
}

QString number(std::optional<quint64> value)
{
    return value ? QString::number(*value) : QString{};
}

QString decimal(std::optional<double> value)
{
    return value ? QString::number(*value, 'g', 17) : QString{};
}

std::optional<quint64> token_limit(const QVariantMap &settings, const QString &key)
{
    const auto value = string(settings, key).trimmed();
    if (value.isEmpty())
        return std::nullopt;
    bool valid = false;
    const auto result = value.toULongLong(&valid);
    if (!valid || result == 0 || !std::all_of(value.cbegin(), value.cend(), [](QChar digit) {
            return digit >= u'0' && digit <= u'9';
        }))
        throw std::invalid_argument{"Enter a positive whole number for token limits."};
    return result;
}

void apply_defaults(InferenceOptions &defaults, const QVariantMap &settings)
{
    auto read = [&settings](const QString &key) -> std::optional<double> {
        const auto text = string(settings, key).trimmed();
        if (text.isEmpty())
            return std::nullopt;
        bool valid = false;
        const double value = text.toDouble(&valid);
        if (!valid || !std::isfinite(value))
            throw std::invalid_argument{"Enter a valid decimal number using a decimal point."};
        return value;
    };
    defaults.temperature = read(QStringLiteral("temperature"));
    defaults.top_p = read(QStringLiteral("topP"));
    defaults.max_output_tokens = token_limit(settings, QStringLiteral("outputDefault"));
}

void apply_provider(ProviderConfig &config, const QVariantMap &settings)
{
    config.name = string(settings, QStringLiteral("name")).trimmed();
    config.endpoint = QUrl(string(settings, QStringLiteral("endpoint")).trimmed(), QUrl::StrictMode);
    config.enabled = settings.value(QStringLiteral("enabled")).toBool();
    config.deployment = static_cast<ProviderConfig::Deployment>(settings.value(QStringLiteral("deployment")).toInt());
    config.discovery_enabled = settings.value(QStringLiteral("discovery")).toBool();
    for (const auto &key : {QStringLiteral("chat_path"), QStringLiteral("models_path")}) {
        const auto path = string(settings, key).trimmed();
        if (path.isEmpty())
            config.options.remove(key);
        else
            config.options.insert(key, path);
    }
    apply_defaults(config.defaults, settings);
}

CredentialUpdate credential_update(const QVariantMap &settings)
{
    auto secret = string(settings, QStringLiteral("secret"));
    if (!secret.isEmpty())
        return {CredentialUpdate::Action::Replace, std::move(secret)};
    if (settings.value(QStringLiteral("clearSecret")).toBool())
        return {CredentialUpdate::Action::Clear, {}};
    return {};
}

} // namespace

ModelCatalog::ModelCatalog(IModelService &service, IEventSource &events) : service_{service}
{
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        if (std::holds_alternative<BackendEvent::ProvidersChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::ModelsChanged>(event.payload)) {
            if (stopping_ || refresh_pending_)
                return;
            refresh_pending_ = true;
            if (!busy_)
                QTimer::singleShot(0, this, [this] { if (refresh_pending_) refresh(); });
        }
    });
    refresh();
}

ModelCatalog::~ModelCatalog()
{
    stop();
}

void ModelCatalog::stop()
{
    stopping_ = true;
    if (task_ && !task_->isReady())
        QCoro::waitFor(*task_);
}

int ModelCatalog::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant ModelCatalog::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount())
        return {};

    const auto &row = rows_[index.row()];
    const auto &model = row.model.effective;
    switch (role) {
    case NameRole: return model.name;
    case DetailsRole: return tr("%1 · %2").arg(row.provider_name, model.id.model);
    case SelectableRole: return row.provider_enabled && row.model.config.enabled;
    default: return {};
    }
}

QHash<int, QByteArray> ModelCatalog::roleNames() const
{
    return {{NameRole, "modelName"}, {DetailsRole, "details"}, {SelectableRole, "selectable"}};
}

QVariantList ModelCatalog::providerTypes() const
{
    QVariantList list;
    for (const auto &type : types_) {
        list.append(QVariantMap{{QStringLiteral("key"), type.key}, {QStringLiteral("name"), type.name},
            {QStringLiteral("description"), type.description},
            {QStringLiteral("supportsDiscovery"), type.supports_discovery}});
    }
    return list;
}

QVariantList ModelCatalog::providers() const
{
    QVariantList list;
    for (const auto &provider : providers_)
        list.append(QVariantMap{{QStringLiteral("id"), provider.id.value.toString(QUuid::WithoutBraces)},
                                {QStringLiteral("name"), provider.name}});
    return list;
}

QVariantMap ModelCatalog::modelSettings(int row) const
{
    if (row < 0 || row >= rowCount())
        return {};
    const auto &model = rows_[row].model.config;
    const auto &overrides = model.overrides;
    return {
        {QStringLiteral("existing"), true},
        {QStringLiteral("provider"), model.id.provider.value.toString(QUuid::WithoutBraces)},
        {QStringLiteral("nativeId"), model.id.model},
        {QStringLiteral("name"), overrides.name.value_or(QString{})},
        {QStringLiteral("description"), overrides.description.value_or(QString{})},
        {QStringLiteral("enabled"), model.enabled},
        {QStringLiteral("context"), number(overrides.context_tokens)},
        {QStringLiteral("budget"), number(overrides.context_budget)},
        {QStringLiteral("inputLimit"), number(overrides.max_input_tokens)},
        {QStringLiteral("outputLimit"), number(overrides.max_output_tokens)},
        {QStringLiteral("temperature"), decimal(model.defaults.temperature)},
        {QStringLiteral("topP"), decimal(model.defaults.top_p)},
        {QStringLiteral("outputDefault"), number(model.defaults.max_output_tokens)}
    };
}

QVariantMap ModelCatalog::providerSettings(const QString &id) const
{
    const auto *provider = findProvider(provider_id(id));
    if (!provider)
        return {};
    return {
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), provider->name},
        {QStringLiteral("endpoint"), provider->endpoint.toString(QUrl::FullyEncoded)},
        {QStringLiteral("chat_path"), provider->options.value(QStringLiteral("chat_path")).toString()},
        {QStringLiteral("models_path"), provider->options.value(QStringLiteral("models_path")).toString()},
        {QStringLiteral("enabled"), provider->enabled},
        {QStringLiteral("deployment"), static_cast<int>(provider->deployment)},
        {QStringLiteral("discovery"), provider->discovery_enabled},
        {QStringLiteral("temperature"), decimal(provider->defaults.temperature)},
        {QStringLiteral("topP"), decimal(provider->defaults.top_p)},
        {QStringLiteral("outputDefault"), number(provider->defaults.max_output_tokens)}
    };
}

const ProviderConfig *ModelCatalog::findProvider(ProviderId id) const
{
    const auto it = std::ranges::find(providers_, id, &ProviderConfig::id);
    return it == providers_.end() ? nullptr : &*it;
}

const ModelRecord *ModelCatalog::findModel(const ModelId &id) const
{
    const auto it = std::ranges::find_if(rows_, [&id](const Row &row) { return row.model.config.id == id; });
    return it == rows_.end() ? nullptr : &it->model;
}

void ModelCatalog::refresh()
{
    if (!stopping_ && !busy_)
        task_.emplace(run());
}

void ModelCatalog::clearError()
{
    setError({});
}

void ModelCatalog::saveModel(QVariantMap settings, QVariantMap newProvider)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(storeModel(std::move(settings), std::move(newProvider))));
}

void ModelCatalog::saveProvider(QVariantMap settings)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(storeProvider(std::move(settings))));
}

void ModelCatalog::removeModel(const QString &provider, const QString &model)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(service_.removeModelConfig({provider_id(provider), model})));
}

void ModelCatalog::removeProvider(const QString &provider)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(service_.removeProvider(provider_id(provider))));
}

QCoro::Task<void> ModelCatalog::storeModel(QVariantMap settings, QVariantMap newProvider)
{
    const ModelId id{provider_id(string(settings, QStringLiteral("provider"))),
                     string(settings, QStringLiteral("nativeId"))};
    const bool editing = settings.value(QStringLiteral("existing")).toBool();
    ModelConfig model;
    model.id = id;
    model.manual = true;
    if (editing) {
        const auto *existing = findModel(id);
        if (!existing)
            throw std::invalid_argument{"The model no longer exists."};
        model = existing->config;
    }

    auto &overrides = model.overrides;
    const auto name = string(settings, QStringLiteral("name")).trimmed();
    overrides.name = name.isEmpty() ? std::nullopt : std::optional{name};
    const auto description = string(settings, QStringLiteral("description"));
    overrides.description = description.isEmpty() ? std::nullopt : std::optional{description};
    overrides.context_tokens = token_limit(settings, QStringLiteral("context"));
    overrides.context_budget = token_limit(settings, QStringLiteral("budget"));
    overrides.max_input_tokens = token_limit(settings, QStringLiteral("inputLimit"));
    overrides.max_output_tokens = token_limit(settings, QStringLiteral("outputLimit"));
    model.enabled = settings.value(QStringLiteral("enabled")).toBool();
    apply_defaults(model.defaults, settings);

    if (editing) {
        co_await service_.configureModel(std::move(model));
    } else if (newProvider.isEmpty()) {
        co_await service_.addModel(std::move(model));
    } else {
        ProviderConfig provider;
        provider.type = string(newProvider, QStringLiteral("type"));
        apply_provider(provider, newProvider);
        co_await service_.addProviderWithModel(std::move(provider), credential_update(newProvider), std::move(model));
    }
}

QCoro::Task<void> ModelCatalog::storeProvider(QVariantMap settings)
{
    const auto *existing = findProvider(provider_id(string(settings, QStringLiteral("id"))));
    if (!existing)
        throw std::invalid_argument{"The provider no longer exists."};
    auto provider = *existing;
    apply_provider(provider, settings);
    co_await service_.updateProvider(std::move(provider), credential_update(settings));
}

QCoro::Task<void> ModelCatalog::load()
{
    auto types = co_await service_.providerTypes();
    auto providers = co_await service_.providers();
    std::vector<Row> rows;
    for (const auto &provider : providers) {
        if (stopping_)
            co_return;
        auto records = co_await service_.modelRecords(provider.id);
        for (auto &record : records)
            rows.push_back({std::move(record), provider.name, provider.enabled});
    }
    if (stopping_ || refresh_pending_)
        co_return;
    beginResetModel();
    types_ = std::move(types);
    providers_ = std::move(providers);
    rows_ = std::move(rows);
    endResetModel();
    emit catalogChanged();
}

QCoro::Task<void> ModelCatalog::run(std::optional<QCoro::Task<void>> command)
{
    busy_ = true;
    emit busyChanged();
    clearError();
    bool committed = false;
    try {
        if (command) {
            co_await *command;
            committed = true;
        }
    } catch (const std::exception &error) {
        setError(QString::fromUtf8(error.what()));
    }
    try {
        if (!command || committed || refresh_pending_) {
            do {
                refresh_pending_ = false;
                if (stopping_)
                    break;
                co_await load();
            } while (refresh_pending_);
        }
    } catch (const std::exception &error) {
        setError(QString::fromUtf8(error.what()));
    }
    if (committed && !stopping_)
        emit saved();
    busy_ = false;
    emit busyChanged();
}

void ModelCatalog::setError(QString value)
{
    if (error_ == value)
        return;
    error_ = std::move(value);
    emit errorChanged();
}

} // namespace gloriosus
