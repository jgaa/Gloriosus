#include "native_model_dialog.h"
#include <QLocale>
#include "modelcatalog.h"

#include <gloriosus/ip_address.h>

#include <QHostInfo>
#include <QTimer>
#include <QCoroTimer>
#include <QScopedValueRollback>
#include <QMap>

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

using Deployment = ProviderConfig::Deployment;

Deployment address_deployment(const QHostAddress &address)
{
    const auto ip = address.isInSubnet(QHostAddress{"::ffff:0:0"}, 96)
        ? QHostAddress{address.toIPv4Address()} : address;
    if (ip.isLoopback() || ip.isPrivateUse())
        return Deployment::LocalServer;
    return is_public_internet_address(ip) ? Deployment::Cloud : Deployment::RemoteServer;
}

QCoro::Task<Deployment> default_deployment(const QUrl &url, std::stop_token cancellation)
{
    const auto host = url.host();
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") || host.isEmpty() ||
        url.authority().contains(u'@') || cancellation.stop_requested())
        co_return Deployment::RemoteServer;
    if (const QHostAddress literal{host}; !literal.isNull())
        co_return address_deployment(literal);

    QTimer wake;
    wake.setSingleShot(true);
    QList<QHostAddress> addresses;
    const int lookup = QHostInfo::lookupHost(host, &wake, [&](const QHostInfo &result) {
        if (result.error() == QHostInfo::NoError)
            addresses = result.addresses();
        wake.start(0);
    });
    if (lookup < 0)
        co_return Deployment::RemoteServer;
    const std::stop_callback stop{cancellation, [&wake] {
        QMetaObject::invokeMethod(&wake, [&wake] { wake.start(0); }, Qt::QueuedConnection);
    }};
    wake.start(2000);
    co_await qCoro(wake).waitForTimeout();
    QHostInfo::abortHostLookup(lookup);
    if (addresses.isEmpty() || cancellation.stop_requested())
        co_return Deployment::RemoteServer;
    const auto deployment = address_deployment(addresses.front());
    co_return std::ranges::all_of(addresses, [deployment](const auto &address) {
        return address_deployment(address) == deployment;
    }) ? deployment : Deployment::RemoteServer;
}

QJsonObject load_options(const QVariant &settings)
{
    const auto values = settings.toMap();
    QJsonObject options;
    for (const auto *key : {"context", "threads", "gpu_layers", "slots"}) {
        const auto text = values.value(QLatin1String(key)).toString().trimmed();
        if (text.isEmpty())
            continue;
        bool valid = false;
        const auto value = QLocale{}.toInt(text, &valid);
        if (!valid)
            throw std::invalid_argument{"Model loading options require whole numbers."};
        options.insert(QLatin1String(key), value);
    }
    const auto attention = values.value(QStringLiteral("flash_attention")).toString();
    if (!attention.isEmpty())
        options.insert(QStringLiteral("flash_attention"), attention);
    return options;
}

QCoro::Task<void> apply_provider(ProviderConfig &config, const QVariantMap &settings,
    std::stop_token cancellation = {})
{
    config.name = string(settings, QStringLiteral("name")).trimmed();
    if (config.type == QLatin1String(embedded_llama_type)) {
        config.deployment = Deployment::LocalLibrary;
        config.endpoint = QUrl{};
        config.enabled = settings.value(QStringLiteral("enabled")).toBool();
        config.discovery_enabled = true;
        if (settings.contains(QStringLiteral("localLoadOptions")))
            config.options = load_options(settings.value(QStringLiteral("localLoadOptions")));
        apply_defaults(config.defaults, settings);
        co_return;
    }
    config.endpoint = QUrl(string(settings, QStringLiteral("endpoint")).trimmed(), QUrl::StrictMode);
    config.enabled = settings.value(QStringLiteral("enabled")).toBool();
    const auto scope = settings.value(QStringLiteral("deployment")).toInt();
    config.discovery_enabled = settings.value(QStringLiteral("discovery")).toBool();
    for (const auto &key : {QStringLiteral("chat_path"), QStringLiteral("models_path")}) {
        const auto path = string(settings, key).trimmed();
        if (path.isEmpty())
            config.options.remove(key);
        else
            config.options.insert(key, path);
    }
    apply_defaults(config.defaults, settings);
    if (scope == 0)
        config.deployment = co_await default_deployment(config.endpoint, cancellation);
    else
        config.deployment = static_cast<Deployment>(scope);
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

QVariantMap connection_settings(const QVariantMap &settings, Deployment deployment)
{
    QVariantMap result;
    for (const auto *key : {"type", "endpoint", "models_path", "secret", "clearSecret", "discovery", "enabled"})
        result.insert(QLatin1String(key), settings.value(QLatin1String(key)));
    result.insert(QStringLiteral("deployment"), static_cast<int>(deployment));
    return result;
}

using Feature = OperationDescriptor::Feature;
constexpr Feature features[] = {Feature::Reasoning, Feature::ToolCalling, Feature::StructuredOutput,
                                Feature::StreamingOutput};

int feature_support(const std::vector<OperationDescriptor::FeatureSupport> &values, Feature feature)
{
    const auto found = std::ranges::find(values, feature, &OperationDescriptor::FeatureSupport::feature);
    return found == values.end() ? 0 : static_cast<int>(found->support);
}

QVariantList modality_list(const ModelDescriptor &model, bool output)
{
    QVariantList list;
    for (const auto &operation : model.operations) {
        if (operation.operation != Operation::Generate)
            continue;
        for (const auto &combination : operation.combinations) {
            const auto collect = [&list](const std::vector<Modality> &modalities) {
                for (auto modality : modalities) {
                    if (!list.contains(static_cast<int>(modality)))
                        list.append(static_cast<int>(modality));
                }
            };
            if (output) {
                collect(combination.output);
            } else {
                collect(combination.requiredInput);
                collect(combination.optionalInput);
            }
        }
    }
    return list;
}

QStringList capability_icons(const ModelDescriptor &model)
{
    QStringList icons;
    for (const auto &operation : model.operations) {
        for (const auto &capability : operation.features) {
            if (capability.support != Support::Supported)
                continue;
            switch (capability.feature) {
            case Feature::Reasoning: icons.append(QStringLiteral("reasoning")); break;
            case Feature::ToolCalling: icons.append(QStringLiteral("tools")); break;
            case Feature::StructuredOutput: icons.append(QStringLiteral("structured")); break;
            case Feature::StreamingOutput: icons.append(QStringLiteral("streaming")); break;
            default: break;
            }
        }
    }
    const auto input = modality_list(model, false);
    if (input.contains(static_cast<int>(Modality::Image)))
        icons.append(QStringLiteral("vision"));
    if (input.contains(static_cast<int>(Modality::Audio)))
        icons.append(QStringLiteral("audio"));
    if (input.contains(static_cast<int>(Modality::Video)))
        icons.append(QStringLiteral("video"));
    icons.removeDuplicates();
    return icons;
}

QVariantMap describe_model(const ModelDescriptor &model)
{
    return {
        {QStringLiteral("nativeId"), model.id.model},
        {QStringLiteral("name"), model.name},
        {QStringLiteral("group"), model.group.isEmpty() ? model.name : model.group},
        {QStringLiteral("icons"), capability_icons(model)}
    };
}

} // namespace

ModelCatalog::ModelCatalog(IModelService &service, IEventSource &events) : service_{service}
{
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        if (stopping_ || refresh_pending_)
            return;
        if (const auto *changed = std::get_if<BackendEvent::ModelAvailabilityChanged>(&event.payload)) {
            if (loading_)
                refresh_pending_ = true;
            else
                updateAvailability(*changed);
        } else if (std::holds_alternative<BackendEvent::ProvidersChanged>(event.payload) ||
                   std::holds_alternative<BackendEvent::ModelsChanged>(event.payload)) {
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
    cancelRefresh();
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
    case SelectableRole: return row.provider_enabled && row.model.config.enabled &&
        model.metadata.value("local_available").toBool(true);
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
                                {QStringLiteral("name"), provider.name},
                                {QStringLiteral("deployment"), static_cast<int>(provider.deployment)},
                                {QStringLiteral("enabled"), provider.enabled},
                                {QStringLiteral("type"), provider.type}});
    return list;
}

QVariantMap ModelCatalog::modelSettings(int row) const
{
    if (row < 0 || row >= rowCount())
        return {};
    const auto &record = rows_[row].model;
    const auto &model = record.config;
    const auto &overrides = model.overrides;
    const auto *provider = findProvider(model.id.provider);
    const auto inherited = record.discovered.value_or(ModelDescriptor{});
    const auto operation = std::ranges::find(inherited.operations, Operation::Generate, &OperationDescriptor::operation);
    QVariantList feature_overrides;
    QVariantList inherited_features;
    for (const auto feature : features) {
        feature_overrides.append(overrides.generation_features ? feature_support(*overrides.generation_features, feature) : 0);
        inherited_features.append(operation == inherited.operations.end() ? 0 : feature_support(operation->features, feature));
    }
    return {
        {QStringLiteral("existing"), true},
        {QStringLiteral("localAvailable"), record.effective.metadata.value("local_available").toBool()},
        {QStringLiteral("residencyGroup"), record.effective.metadata.value("residency_group").toString()},
        {QStringLiteral("localLoadOptions"), record.effective.metadata.value("local_load_options").toObject().toVariantMap()},
        {QStringLiteral("provider"), model.id.provider.value.toString(QUuid::WithoutBraces)},
        {QStringLiteral("nativeId"), model.id.model},
        {QStringLiteral("name"), overrides.name.value_or(QString{})},
        {QStringLiteral("inheritedName"), inherited.name.isEmpty() ? model.id.model : inherited.name},
        {QStringLiteral("group"), overrides.group.value_or(QString{})},
        {QStringLiteral("inheritedGroup"), record.defaultGroup},
        {QStringLiteral("description"), overrides.description.value_or(QString{})},
        {QStringLiteral("inheritedDescription"), inherited.description},
        {QStringLiteral("enabled"), model.enabled},
        {QStringLiteral("context"), number(overrides.context_tokens)},
        {QStringLiteral("inheritedContext"), number(inherited.contextTokens)},
        {QStringLiteral("trainingContext"), number(inherited.training_context_tokens)},
        {QStringLiteral("discoveredUnloaded"), inherited.loadState == ModelDescriptor::LoadState::Unloaded},
        {QStringLiteral("budget"), number(overrides.context_budget)},
        {QStringLiteral("inputLimit"), number(overrides.max_input_tokens)},
        {QStringLiteral("inheritedInputLimit"), number(inherited.max_input_tokens)},
        {QStringLiteral("outputLimit"), number(overrides.max_output_tokens)},
        {QStringLiteral("inheritedOutputLimit"), number(inherited.max_output_tokens)},
        {QStringLiteral("temperature"), decimal(model.defaults.temperature)},
        {QStringLiteral("inheritedTemperature"), decimal(provider && provider->defaults.temperature ?
            provider->defaults.temperature : inherited.defaults.temperature)},
        {QStringLiteral("topP"), decimal(model.defaults.top_p)},
        {QStringLiteral("inheritedTopP"), decimal(provider && provider->defaults.top_p ?
            provider->defaults.top_p : inherited.defaults.top_p)},
        {QStringLiteral("outputDefault"), number(model.defaults.max_output_tokens)},
        {QStringLiteral("inheritedOutputDefault"), number(provider && provider->defaults.max_output_tokens ?
            provider->defaults.max_output_tokens : inherited.defaults.max_output_tokens)},
        {QStringLiteral("featureOverrides"), feature_overrides},
        {QStringLiteral("inheritedFeatures"), inherited_features},
        {QStringLiteral("inputOverride"), overrides.input_modalities.has_value()},
        {QStringLiteral("outputOverride"), overrides.output_modalities.has_value()},
        {QStringLiteral("inputModalities"), modality_list(record.effective, false)},
        {QStringLiteral("outputModalities"), modality_list(record.effective, true)},
        {QStringLiteral("inheritedInput"), modality_list(inherited, false)},
        {QStringLiteral("inheritedOutput"), modality_list(inherited, true)}
    };
}

QVariantMap ModelCatalog::settingsForModel(const QString &provider, const QString &model) const
{
    const ModelId id{provider_id(provider), model};
    const auto row = std::ranges::find_if(rows_, [&id](const Row &entry) { return entry.model.config.id == id; });
    return modelSettings(static_cast<int>(row - rows_.begin()));
}

QVariantList ModelCatalog::modelGroups(const QString &provider) const
{
    const auto id = provider_id(provider);
    struct Group {
        QString name;
        QVariantList models;
    };
    QMap<QString, Group> groups;
    for (const auto &row : rows_) {
        if (row.model.config.id.provider != id)
            continue;
        auto item = describe_model(row.model.effective);
        item.insert(QStringLiteral("enabled"), row.model.config.enabled);
        item.insert(QStringLiteral("available"), row.model.effective.metadata.value("local_available").toBool());
        const auto name = row.model.effective.group;
        auto &group = groups[name.toCaseFolded()];
        if (group.models.isEmpty())
            group.name = name;
        group.models.append(std::move(item));
    }
    QVariantList list;
    for (const auto &group : std::as_const(groups))
        list.append(QVariantMap{{QStringLiteral("name"), group.name}, {QStringLiteral("models"), group.models}});
    return list;
}

bool ModelCatalog::modelEnabled(const QString &provider, const QString &model) const
{
    const auto *record = findModel({provider_id(provider), model});
    return record && record->config.enabled;
}

void ModelCatalog::updateAvailability(const BackendEvent::ModelAvailabilityChanged &changed)
{
    const auto row = std::ranges::find_if(rows_, [&changed](const Row &entry) {
        return entry.model.config.id == changed.model;
    });
    if (row == rows_.end() || row->model.config.enabled == changed.enabled)
        return;

    row->model.config.enabled = changed.enabled;
    const auto updated = index(static_cast<int>(row - rows_.begin()));
    emit dataChanged(updated, updated, {SelectableRole});
    emit modelAvailabilityChanged(changed.model.provider.value.toString(QUuid::WithoutBraces), changed.model.model);
}

QVariantList ModelCatalog::preview() const
{
    QVariantList list;
    if (preview_) {
        for (const auto &model : *preview_)
            list.append(describe_model(model));
    }
    return list;
}

QVariantMap ModelCatalog::providerSettings(const QString &id) const
{
    const auto *provider = findProvider(provider_id(id));
    if (!provider)
        return {};
    return {
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), provider->type},
        {QStringLiteral("name"), provider->name},
        {QStringLiteral("endpoint"), provider->endpoint.toString(QUrl::FullyEncoded)},
        {QStringLiteral("chat_path"), provider->options.value(QStringLiteral("chat_path")).toString()},
        {QStringLiteral("models_path"), provider->options.value(QStringLiteral("models_path")).toString()},
        {QStringLiteral("localLoadOptions"), provider->options.toVariantMap()},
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

void ModelCatalog::saveModel(QVariantMap settings)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(storeModel(std::move(settings))));
}

void ModelCatalog::saveProvider(QVariantMap settings)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(storeProvider(std::move(settings))));
}

void ModelCatalog::setModelEnabled(const QString &provider, const QString &model, bool enabled)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(service_.setModelEnabled({provider_id(provider), model}, enabled), false, false));
}

void ModelCatalog::previewProvider(QVariantMap settings)
{
    if (stopping_ || busy_)
        return;
    discardPreview();
    cancellation_.emplace();
    task_.emplace(run(fetchPreview(std::move(settings), cancellation_->get_token()), false, false));
}

void ModelCatalog::refreshProvider(const QString &id)
{
    if (stopping_ || busy_)
        return;
    cancellation_.emplace();
    task_.emplace(run(fetchProvider(provider_id(id), cancellation_->get_token()), false));
}

void ModelCatalog::cancelRefresh()
{
    if (cancellation_)
        cancellation_->request_stop();
}

void ModelCatalog::discardPreview()
{
    if (!preview_)
        return;
    preview_.reset();
    preview_connection_.clear();
    emit previewChanged();
}

QCoro::Task<void> ModelCatalog::fetchPreview(QVariantMap settings, std::stop_token cancellation)
{
    ProviderConfig config;
    config.type = string(settings, QStringLiteral("type"));
    co_await apply_provider(config, settings, cancellation);
    auto connection = connection_settings(settings, config.deployment);
    auto models = co_await service_.previewModels(std::move(config), credential_update(settings), cancellation);
    preview_connection_ = std::move(connection);
    preview_ = std::move(models);
    emit previewChanged();
}

QCoro::Task<void> ModelCatalog::fetchProvider(ProviderId id, std::stop_token cancellation)
{
    co_await service_.refreshModels(id, cancellation);
}

void ModelCatalog::chooseLocalFiles(const QString &provider, bool directory, const QString &locate)
{
    if (stopping_ || busy_)
        return;
    cancellation_.emplace();
    task_.emplace(run(importLocalFiles(provider_id(provider), directory, locate, cancellation_->get_token()), false));
}

QCoro::Task<void> ModelCatalog::importLocalFiles(ProviderId provider, bool directory, QString locate, std::stop_token stop)
{
    auto files = co_await select_model_files(directory, stop);
    if (!files.isEmpty())
        co_await service_.importLocalModels(provider, std::move(files), directory,
            locate.isEmpty() ? std::nullopt : std::optional{ModelId{provider, std::move(locate)}}, stop);
}

void ModelCatalog::removeLocalModel(const QString &provider, const QString &model)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(service_.removeModelConfig({provider_id(provider), model})));
}

void ModelCatalog::setLocalModelLoaded(const QString &provider, const QString &model, bool loaded)
{
    if (stopping_ || busy_)
        return;
    cancellation_.emplace();
    task_.emplace(run(service_.setLocalModelLoaded({provider_id(provider), model}, loaded, cancellation_->get_token()), false));
}

QString ModelCatalog::localModelState(const QString &provider, const QString &model) const
{
    const auto state = service_.localModelState({provider_id(provider), model});
    if (state == u"queued") return tr("Queued");
    if (state == u"loading") return tr("Loading");
    if (state == u"active") return tr("In use");
    if (state == u"ready") return tr("Loaded");
    if (state == u"unloading") return tr("Unloading");
    if (state == u"failed") return tr("Load failed");
    return tr("Unloaded");
}

QVariantList ModelCatalog::residencyGroups(const QString &provider) const
{
    QVariantList result;
    for (const auto &group : residency_groups_) {
        if (group.provider != provider_id(provider))
            continue;
        result.append(QVariantMap{
            {QStringLiteral("id"), group.id.value.toString(QUuid::WithoutBraces)},
            {QStringLiteral("name"), group.name},
            {QStringLiteral("capacity"), group.max_loaded_models},
            {QStringLiteral("idleSeconds"), group.idle_timeout ? QString::number(group.idle_timeout->count()) : QString{}},
            {QStringLiteral("loadOptions"), group.load_defaults.toVariantMap()}
        });
    }
    return result;
}

void ModelCatalog::saveResidencyGroup(const QString &provider, QVariantMap settings)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(storeResidencyGroup(provider_id(provider), std::move(settings))));
}

QCoro::Task<void> ModelCatalog::storeResidencyGroup(ProviderId provider, QVariantMap settings)
{
    ResidencyGroup group;
    group.provider = provider;
    group.id = {QUuid::fromString(string(settings, QStringLiteral("id")))};
    group.name = string(settings, QStringLiteral("name")).trimmed();
    group.max_loaded_models = settings.value(QStringLiteral("capacity")).toInt();
    const auto idle = string(settings, QStringLiteral("idleSeconds")).trimmed();
    if (!idle.isEmpty()) {
        bool valid = false;
        const auto seconds = idle.toLongLong(&valid);
        if (!valid || seconds <= 0)
            throw std::invalid_argument{"Enter a positive idle timeout in seconds."};
        group.idle_timeout = std::chrono::seconds{seconds};
    }
    group.load_defaults = load_options(settings.value(QStringLiteral("loadOptions")));
    co_await service_.configureLocalGroup(std::move(group));
}

void ModelCatalog::removeProvider(const QString &provider)
{
    if (!stopping_ && !busy_)
        task_.emplace(run(service_.removeProvider(provider_id(provider))));
}

QCoro::Task<void> ModelCatalog::storeModel(QVariantMap settings)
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

    if (settings.value(QStringLiteral("restore")).toBool()) {
        model.overrides = {};
        model.defaults = {};
    }
    auto &overrides = model.overrides;
    const auto name = string(settings, QStringLiteral("name")).trimmed();
    overrides.name = name.isEmpty() ? std::nullopt : std::optional{name};
    const auto group = string(settings, QStringLiteral("group")).trimmed();
    overrides.group = group.isEmpty() ? std::nullopt : std::optional{group};
    const auto description = string(settings, QStringLiteral("description"));
    overrides.description = description.isEmpty() ? std::nullopt : std::optional{description};
    overrides.context_tokens = token_limit(settings, QStringLiteral("context"));
    overrides.context_budget = token_limit(settings, QStringLiteral("budget"));
    overrides.max_input_tokens = token_limit(settings, QStringLiteral("inputLimit"));
    overrides.max_output_tokens = token_limit(settings, QStringLiteral("outputLimit"));
    model.enabled = settings.value(QStringLiteral("enabled")).toBool();
    apply_defaults(model.defaults, settings);
    if (settings.contains(QStringLiteral("featureOverrides"))) {
        const auto values = settings.value(QStringLiteral("featureOverrides")).toList();
        std::vector<OperationDescriptor::FeatureSupport> capabilities;
        for (size_t i = 0; i < std::size(features); ++i) {
            const auto support = static_cast<Support>(values.value(i).toInt());
            if (support == Support::Supported || support == Support::Unsupported)
                capabilities.push_back({features[i], support});
        }
        overrides.generation_features = capabilities.empty() ? std::nullopt : std::optional{std::move(capabilities)};
        const auto read_modalities = [&settings](const QString &override_key, const QString &value_key)
            -> std::optional<std::vector<Modality>> {
            if (!settings.value(override_key).toBool())
                return std::nullopt;
            std::vector<Modality> modalities;
            for (const auto &value : settings.value(value_key).toList()) {
                bool ok = false;
                const auto ordinal = value.toInt(&ok);
                if (!ok || ordinal < 0 || ordinal > static_cast<int>(Modality::Vector))
                    throw std::invalid_argument{"Invalid model modality."};
                modalities.push_back(static_cast<Modality>(ordinal));
            }
            return modalities;
        };
        overrides.input_modalities = read_modalities(QStringLiteral("inputOverride"), QStringLiteral("inputModalities"));
        overrides.output_modalities = read_modalities(QStringLiteral("outputOverride"), QStringLiteral("outputModalities"));
    }

    if (editing && settings.contains(QStringLiteral("residencyGroup"))) {
        const auto *existing = findModel(id);
        const auto group = string(settings, QStringLiteral("residencyGroup"));
        auto options = load_options(settings.value(QStringLiteral("localLoadOptions")));
        const auto metadata = existing->effective.metadata;
        if (group != metadata.value("residency_group").toString() ||
            options != metadata.value("local_load_options").toObject())
            co_await service_.configureLocalModel(id, {QUuid::fromString(group)}, std::move(options));
    }

    if (editing)
        co_await service_.configureModel(std::move(model));
    else
        co_await service_.addModel(std::move(model));
}

QCoro::Task<void> ModelCatalog::storeProvider(QVariantMap settings)
{
    if (string(settings, QStringLiteral("id")).isEmpty()) {
        ProviderConfig provider;
        provider.type = string(settings, QStringLiteral("type"));
        co_await apply_provider(provider, settings);
        if (stopping_)
            co_return;
        const auto credential = credential_update(settings);
        ProviderId id;
        if (preview_ && preview_connection_ == connection_settings(settings, provider.deployment))
            id = co_await service_.addProviderWithCatalog(std::move(provider), credential, *preview_);
        else
            id = co_await service_.addProvider(std::move(provider), credential);
        discardPreview();
        emit providerAdded(id.value.toString(QUuid::WithoutBraces));
        co_return;
    }
    const auto *existing = findProvider(provider_id(string(settings, QStringLiteral("id"))));
    if (!existing)
        throw std::invalid_argument{"The provider no longer exists."};
    auto provider = *existing;
    co_await apply_provider(provider, settings);
    if (stopping_)
        co_return;
    co_await service_.updateProvider(std::move(provider), credential_update(settings));
}

QCoro::Task<void> ModelCatalog::load()
{
    const QScopedValueRollback loading{loading_, true};
    auto types = co_await service_.providerTypes();
    auto providers = co_await service_.providers();
    std::vector<Row> rows;
    std::vector<ResidencyGroup> residency_groups;
    for (const auto &provider : providers) {
        if (stopping_)
            co_return;
        if (provider.type == QLatin1String(embedded_llama_type))
            residency_groups = co_await service_.residencyGroups(provider.id);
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
    residency_groups_ = std::move(residency_groups);
    endResetModel();
    emit catalogChanged();
}

QCoro::Task<void> ModelCatalog::run(std::optional<QCoro::Task<void>> command, bool editing, bool reload)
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
        if (!command || reload || refresh_pending_) {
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
    if (committed && editing && !stopping_)
        emit saved();
    cancellation_.reset();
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
