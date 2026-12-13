#include "model_service.h"

#include "catalog_values.h"

#ifdef GLORIOSUS_LOCAL_LLAMA
#include "../inference/embedded_llama_provider.h"
#endif
#include "../inference/openai_compatible/model_discovery.h"
#include "../storage/database_task.h"
#include "../inference/openai_compatible/openai_provider.h"

#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QFuture>
#include <QHash>
#include <QScopeGuard>


#include <stdexcept>
#include <utility>

namespace gloriosus {
namespace {

QString uuid(ProviderId id)
{
    return id.value.toString(QUuid::WithoutBraces);
}

using storage::Access;
using storage::Database;
using storage::Statement;
using storage::database_task;

ProviderId read_provider_id(const QString &text)
{
    const ProviderId id{QUuid::fromString(text)};
    if (!id.isValid() || uuid(id) != text) {
        LFLOG_TRACE << "Read SQLite model catalog: invalid provider UUID";
        throw std::runtime_error{"Invalid provider ID in the catalog."};
    }
    return id;
}

ProviderConfig read_provider(const Statement &row)
{
    ProviderConfig config;
    config.id = read_provider_id(row.text(0));
    config.type = row.text(1);
    config.name = row.text(2);
    config.enabled = row.integer(3) != 0;
    config.deployment = static_cast<ProviderConfig::Deployment>(row.integer(4));
    config.endpoint = QUrl::fromEncoded(row.text(5).toUtf8(), QUrl::StrictMode);
    config.discovery_enabled = row.integer(6) != 0;
    config.options = catalog::decode_options(row.text(7));
    config.defaults = catalog::decode_defaults(row.text(8));
    catalog::validate(config);
    return config;
}

ModelConfig read_model(const Statement &row)
{
    ModelConfig config;
    config.id = {read_provider_id(row.text(0)), row.text(1)};
    config.enabled = row.integer(2) != 0;
    config.manual = row.integer(3) != 0;
    config.overrides = catalog::decode_overrides(row.text(4));
    config.defaults = catalog::decode_defaults(row.text(5));
    catalog::validate(config);
    return config;
}

void write_credential(Database &db, ProviderId id, const CredentialUpdate &credential)
{
    switch (credential.action) {
    case CredentialUpdate::Action::Keep:
        return;
    case CredentialUpdate::Action::Clear:
        db.write("DELETE FROM provider_credential WHERE provider_id = ?", uuid(id));
        return;
    case CredentialUpdate::Action::Replace:
        db.write(R"sql(
            INSERT INTO provider_credential(provider_id, secret) VALUES (?, ?)
            ON CONFLICT(provider_id) DO UPDATE SET secret = excluded.secret
        )sql", uuid(id), credential.secret);
        return;
    }
}

void insert_provider(Database &db, const ProviderConfig &config, const CredentialUpdate &credential)
{
    catalog::validate(config);
    catalog::validate(credential);
    db.write(R"sql(
        INSERT INTO provider_config(id, type, name, enabled, deployment, endpoint,
                                    discovery_enabled, options, defaults)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
    )sql", uuid(config.id), config.type, config.name, config.enabled, static_cast<int>(config.deployment),
        QString::fromLatin1(config.endpoint.toEncoded()), config.discovery_enabled,
        catalog::encode(config.options), catalog::encode(config.defaults));
    write_credential(db, config.id, credential);
}

void write_model(Database &db, const ModelConfig &config, bool replace)
{
    catalog::validate(config);

    auto provider = db.prepare("SELECT 1 FROM provider_config WHERE id = ?", uuid(config.id.provider));
    if (!provider.next())
        throw std::invalid_argument{"The provider no longer exists."};

    if (config.manual) {
        auto kind = db.prepare("SELECT type FROM provider_config WHERE id = ?", uuid(config.id.provider));
        if (kind.next() && kind.text(0) == QLatin1String(embedded_llama_type))
            throw std::invalid_argument{"Change the GGUF file in Embedded llama provider settings."};
    }
    auto existing = db.prepare(R"sql(
        SELECT m.manual OR d.model_id IS NOT NULL
        FROM model_config AS m LEFT JOIN model_discovery AS d USING (provider_id, model_id)
        WHERE m.provider_id = ? AND m.model_id = ?
    )sql", uuid(config.id.provider), config.id.model);
    const bool active = existing.next() && existing.integer(0);
    if (active && !replace)
        throw std::invalid_argument{"This model ID is already configured for the selected provider."};
    if (!config.manual && (!replace || !active))
        throw std::invalid_argument{"The discovered model is no longer available."};
    db.write(R"sql(
        INSERT INTO model_config(provider_id, model_id, enabled, manual, overrides, defaults)
        VALUES (?, ?, ?, ?, ?, ?)
        ON CONFLICT(provider_id, model_id) DO UPDATE SET enabled = excluded.enabled,
            manual = excluded.manual, overrides = excluded.overrides, defaults = excluded.defaults
    )sql", uuid(config.id.provider), config.id.model, config.enabled, config.manual,
        catalog::encode(config.overrides), catalog::encode(config.defaults));
}

ModelRecord read_record(const Statement &row)
{
    auto config = read_model(row);
    std::optional<ModelDescriptor> discovered;
    if (!row.isNull(6))
        discovered = catalog::decode_descriptor(config.id, row.text(6));
    return catalog::resolve_model(std::move(config), std::move(discovered));
}

void retain_provisional(ModelDescriptor &current, const ModelDescriptor &prior)
{
    if (!current.metadata.value("llama_cpp").toBool() || !prior.metadata.value("llama_cpp").toBool() ||
        !prior.metadata.contains("props_observed_at"))
        return;
    const auto new_template = current.metadata.value("chat_template_sha256");
    if (new_template.isString() && new_template != prior.metadata.value("chat_template_sha256"))
        return;

    if (!current.metadata.contains("props_observed_at")) {
        current.metadata.insert("props_observed_at", prior.metadata.value("props_observed_at"));
        current.metadata.insert("props_provisional", true);
        if (!current.contextTokens)
            current.contextTokens = prior.contextTokens;
    }

    auto media = current.metadata.value("native_inputs").toObject();
    const auto prior_media = prior.metadata.value("native_inputs").toObject();
    for (auto item = prior_media.begin(); item != prior_media.end(); ++item) {
        if (!media.contains(item.key())) {
            auto observation = item.value().toObject();
            observation.insert("provisional", true);
            media.insert(item.key(), observation);
        }
    }
    if (!media.isEmpty())
        current.metadata.insert("native_inputs", media);
    for (const auto key : {"chat_template_sha256", "template_tool_compatibility", "reasoning_effort_observation"})
        if (!current.metadata.contains(key) && prior.metadata.contains(key))
            current.metadata.insert(key, prior.metadata.value(key));

    if (prior.operations.empty())
        return;
    if (current.operations.empty())
        current.operations.emplace_back();
    auto &operation = current.operations.front();
    const auto &prior_operation = prior.operations.front();
    for (const auto &feature : prior_operation.features)
        if (std::ranges::find(operation.features, feature.feature, &OperationDescriptor::FeatureSupport::feature) ==
            operation.features.end())
            operation.features.push_back(feature);
    for (const auto &parameter : prior_operation.parameters)
        if (std::ranges::find(operation.parameters, parameter.key, &ParameterDescriptor::key) == operation.parameters.end())
            operation.parameters.push_back(parameter);

    for (const auto type : {Modality::Image, Modality::Audio, Modality::Video}) {
        if (!media.value(QString::number(int(type))).toObject().value("supported").toBool())
            continue;
        if (operation.combinations.empty())
            operation.combinations.push_back({{Modality::Text}, {}, {Modality::Text}});
        for (auto &mode : operation.combinations) {
            if (std::ranges::find(mode.requiredInput, type) == mode.requiredInput.end() &&
                std::ranges::find(mode.optionalInput, type) == mode.optionalInput.end())
                mode.optionalInput.push_back(type);
        }
    }
}

void replace_snapshot(Database &db, ProviderId id, const std::vector<ModelDescriptor> &models)
{
    const auto provider = uuid(id);
    const auto overrides = catalog::encode(ModelOverrides{});
    const auto defaults = catalog::encode(InferenceOptions{});
    db.write("DELETE FROM model_discovery WHERE provider_id = ?", provider);
    for (const auto &model : models) {
        catalog::validate_native_id(model.id.model);
        db.write(R"sql(
            INSERT INTO model_config(provider_id, model_id, enabled, manual, overrides, defaults)
            VALUES (?, ?, 1, 0, ?, ?)
            ON CONFLICT(provider_id, model_id) DO NOTHING
        )sql", provider, model.id.model, overrides, defaults);
        db.write(R"sql(
            INSERT INTO model_discovery(provider_id, model_id, descriptor) VALUES (?, ?, ?)
        )sql", provider, model.id.model, catalog::encode(model));
    }
    db.write(R"sql(
        DELETE FROM model_config
        WHERE provider_id = ? AND manual = 0 AND enabled = 1 AND overrides = ? AND defaults = ?
          AND NOT EXISTS (
            SELECT 1 FROM model_discovery AS d
            WHERE d.provider_id = model_config.provider_id AND d.model_id = model_config.model_id
          )
    )sql", provider, overrides, defaults);
}

struct DiscoveryConnection {
    ProviderConfig config;
    QString secret;
};

QString read_secret(const Statement &row, int column = 9)
{
    if (row.isNull(column))
        return {};
    CredentialUpdate credential{CredentialUpdate::Action::Replace, row.text(column)};
    catalog::validate(credential);
    return std::move(credential.secret);
}

DiscoveryConnection read_connection(Database &db, ProviderId id)
{
    auto row = db.prepare(R"sql(
        SELECT p.id, p.type, p.name, p.enabled, p.deployment, p.endpoint, p.discovery_enabled,
            p.options, p.defaults, c.secret
        FROM provider_config AS p LEFT JOIN provider_credential AS c ON c.provider_id = p.id
        WHERE p.id = ?
    )sql", uuid(id));
    if (!row.next())
        throw std::invalid_argument{"The provider no longer exists."};
    auto provider = read_provider(row);
    if (!provider.enabled || !provider.discovery_enabled)
        throw std::invalid_argument{"Discovery is disabled for this provider."};
    return {std::move(provider), read_secret(row)};
}

bool same_discovery_settings(const DiscoveryConnection &a, const DiscoveryConnection &b)
{
    return a.config.id == b.config.id && a.config.endpoint == b.config.endpoint &&
        a.config.options == b.config.options && a.config.type == b.config.type &&
        a.config.deployment == b.config.deployment && a.config.enabled == b.config.enabled &&
        a.config.discovery_enabled == b.config.discovery_enabled && a.secret == b.secret;
}

bool embedded(const ProviderConfig &config)
{
    return config.type == QLatin1String(embedded_llama_type);
}

void validate_provider_credential(const ProviderConfig &config, const CredentialUpdate &credential)
{
    catalog::validate(credential);
    if (embedded(config) && credential.action == CredentialUpdate::Action::Replace)
        throw std::invalid_argument{"Embedded llama does not accept API credentials."};
}

QCoro::Task<std::vector<ModelDescriptor>> discover(ProviderConfig config, QString secret,
                                                       std::stop_token cancellation,
    std::optional<std::chrono::steady_clock::time_point> deadline = {})
{
    std::optional<std::vector<ModelDescriptor>> models;
    const ExecutionContext context{{}, cancellation, deadline};
    if (embedded(config)) {
#ifdef GLORIOSUS_LOCAL_LLAMA
        if (!secret.isEmpty())
            throw std::invalid_argument{"Embedded llama does not accept API credentials."};
        inference::EmbeddedLlamaProvider provider{std::move(config)};
        models = co_await provider.discover(context);
#else
        throw std::invalid_argument{"Embedded llama is unavailable in this build."};
#endif
    } else {
        inference::openai::Provider provider{std::move(config), std::move(secret)};
        models = co_await provider.discover(context);
    }
    if (!models)
        throw std::invalid_argument{"Discovery is disabled for this provider."};
    co_return std::move(*models);
}

class ModelService final : public IModelService {
public:
    ModelService(QString database_path, IEventSource &events)
        : database_path_{std::move(database_path)}, events_{events} {}

    QCoro::Task<std::vector<ProviderType>> providerTypes() override
    {
        const QJsonObject path_schema{{QStringLiteral("type"), QStringLiteral("string")}};
        std::vector<ProviderType> types{{
            QString::fromLatin1(catalog::openai_compatible),
            QCoreApplication::translate("ModelService", "General OpenAI"),
            QCoreApplication::translate("ModelService", "OpenAI-compatible servers, including llama.cpp."),
            {
                {QStringLiteral("chat_path"), QCoreApplication::translate("ModelService", "Chat completions path"),
                    {}, path_schema, QJsonValue{QStringLiteral("/v1/chat/completions")}, {}, Support::Supported},
                {QStringLiteral("models_path"), QCoreApplication::translate("ModelService", "Model listing path"),
                    {}, path_schema, QJsonValue{QStringLiteral("/v1/models")}, {}, Support::Supported}
            },
            true
        }};
#ifdef GLORIOSUS_LOCAL_LLAMA
        types.push_back({QString::fromLatin1(embedded_llama_type),
            QCoreApplication::translate("ModelService", "Embedded llama"),
            QCoreApplication::translate("ModelService", "Load a GGUF model on this device for private chats."), {}, true});
#endif
        co_return types;
    }

    QCoro::Task<std::vector<ProviderConfig>> providers() override
    {
        co_return co_await database_task(database_path_, "list providers", Access::Read, [](Database &db) {
            auto rows = db.prepare(R"sql(
                SELECT id, type, name, enabled, deployment, endpoint, discovery_enabled, options, defaults
                FROM provider_config ORDER BY name COLLATE NOCASE, id
            )sql");
            std::vector<ProviderConfig> values;
            while (rows.next())
                values.push_back(read_provider(rows));
            return values;
        });
    }

    QCoro::Task<ProviderId> addProvider(ProviderConfig config, CredentialUpdate credential) override
    {
        return add_provider(std::move(config), std::move(credential), std::nullopt);
    }

    QCoro::Task<std::vector<ModelDescriptor>> previewModels(ProviderConfig config,
        CredentialUpdate credential, std::stop_token cancellation) override
    {
        catalog::validate(config);
        validate_provider_credential(config, credential);
        if (config.id.isValid() || !config.enabled || !config.discovery_enabled)
            throw std::invalid_argument{"Enable discovery to refresh a new provider."};
        co_return co_await discover(std::move(config), std::move(credential.secret), cancellation);
    }

    QCoro::Task<ProviderId> addProviderWithCatalog(ProviderConfig config, CredentialUpdate credential,
        std::vector<ModelDescriptor> preview) override
    {
        return add_provider(std::move(config), std::move(credential), std::nullopt, std::move(preview));
    }

    QCoro::Task<ProviderId> addProviderWithModel(ProviderConfig config, CredentialUpdate credential,
                                               ModelConfig model) override
    {
        return add_provider(std::move(config), std::move(credential), std::move(model));
    }

    QCoro::Task<void> updateProvider(ProviderConfig config, CredentialUpdate credential) override
    {
        const auto id = config.id;
        ++configuration_revisions_[id.value];
        private_observations_.remove(id.value);
        catalog::validate(config);
        validate_provider_credential(config, credential);
        std::optional<std::vector<ModelDescriptor>> local_snapshot;
        if (embedded(config))
            local_snapshot = co_await discover(config, {}, {});
        const auto update = [config = std::move(config), credential = std::move(credential),
                             local_snapshot = std::move(local_snapshot)](Database &db) {
            auto row = db.prepare("SELECT endpoint, deployment, discovery_enabled, options FROM provider_config WHERE id = ?", uuid(config.id));
            const bool invalidate = row.next() && (row.text(0) != QString::fromLatin1(config.endpoint.toEncoded()) ||
                row.integer(1) != int(config.deployment) || row.integer(2) != int(config.discovery_enabled) ||
                row.text(3) != catalog::encode(config.options) || credential.action != CredentialUpdate::Action::Keep);

            db.write(R"sql(
                UPDATE provider_config SET name = ?, enabled = ?, deployment = ?, endpoint = ?,
                    discovery_enabled = ?, options = ?, defaults = ? WHERE id = ? AND type = ?
            )sql", config.name, config.enabled, static_cast<int>(config.deployment),
                QString::fromLatin1(config.endpoint.toEncoded()), config.discovery_enabled,
                catalog::encode(config.options), catalog::encode(config.defaults), uuid(config.id), config.type);
            if (!db.changes())
                throw std::invalid_argument{"The provider no longer exists or its type changed."};
            write_credential(db, config.id, credential);
            if (local_snapshot) {
                replace_snapshot(db, config.id, *local_snapshot);
            } else if (invalidate) {
                auto discovered = db.prepare("SELECT model_id FROM model_discovery WHERE provider_id = ?", uuid(config.id));
                std::vector<QString> native_ids;
                while (discovered.next())
                    native_ids.push_back(discovered.text(0));
                for (const auto &native_id : native_ids) {
                    ModelDescriptor reset;
                    reset.id = {config.id, native_id};
                    db.write("UPDATE model_discovery SET descriptor = ? WHERE provider_id = ? AND model_id = ?",
                        catalog::encode(reset), uuid(config.id), native_id);
                }
            }
        };
        co_await database_task(database_path_, "update provider", Access::Write, update);
        private_observations_.remove(id.value);
        retry_after_.clear();
        provider_changed(id);
        model_changed(id);
    }

    QCoro::Task<void> removeProvider(ProviderId id) override
    {
        ++configuration_revisions_[id.value];
        private_observations_.remove(id.value);
        co_await database_task(database_path_, "remove provider", Access::Write, [id](Database &db) {
            db.write("DELETE FROM provider_config WHERE id = ?", uuid(id));
        });
        private_observations_.remove(id.value);
        provider_changed(id);
        model_changed(id);
    }

    QCoro::Task<std::vector<ModelDescriptor>> models() override
    {
        co_return co_await database_task(database_path_, "list selectable models", Access::Read, [](Database &db) {
            auto rows = db.prepare(R"sql(
                SELECT m.provider_id, m.model_id, m.enabled, m.manual, m.overrides, m.defaults, d.descriptor, p.type
                FROM model_config AS m JOIN provider_config AS p ON p.id = m.provider_id
                LEFT JOIN model_discovery AS d USING (provider_id, model_id)
                WHERE m.enabled = 1 AND p.enabled = 1 AND (m.manual = 1 OR d.model_id IS NOT NULL)
                ORDER BY p.name COLLATE NOCASE, p.id, m.model_id
            )sql");
            std::vector<ModelDescriptor> values;
            while (rows.next()) {
#ifndef GLORIOSUS_LOCAL_LLAMA
                if (rows.text(7) == QLatin1String(embedded_llama_type))
                    continue;
#endif
                values.push_back(read_record(rows).effective);
            }
            return values;
        });
    }

    QCoro::Task<std::vector<ModelRecord>> modelRecords(ProviderId provider) override
    {
        co_return co_await database_task(database_path_, "list model configurations", Access::Read,
            [provider](Database &db) {
                auto rows = db.prepare(R"sql(
                    SELECT m.provider_id, m.model_id, m.enabled, m.manual, m.overrides, m.defaults, d.descriptor
                    FROM model_config AS m LEFT JOIN model_discovery AS d USING (provider_id, model_id)
                    WHERE m.provider_id = ? AND (m.manual = 1 OR d.model_id IS NOT NULL) ORDER BY m.model_id
                )sql", uuid(provider));
                std::vector<ModelRecord> values;
                while (rows.next())
                    values.push_back(read_record(rows));
                return values;
            });
    }

    QCoro::Task<void> addModel(ModelConfig config) override
    {
        return save_model(std::move(config), false);
    }

    QCoro::Task<void> configureModel(ModelConfig config) override
    {
        return save_model(std::move(config), true);
    }

    QCoro::Task<void> setModelEnabled(ModelId id, bool enabled) override
    {
        catalog::validate(id);
        const auto update = [id, enabled](Database &db) {
            db.write(R"sql(
                UPDATE model_config SET enabled = ?
                WHERE provider_id = ? AND model_id = ? AND (manual = 1 OR EXISTS (
                    SELECT 1 FROM model_discovery WHERE provider_id = ? AND model_id = ?
                ))
            )sql", enabled, uuid(id.provider), id.model, uuid(id.provider), id.model);
            if (!db.changes())
                throw std::invalid_argument{"The model is no longer available."};
        };
        co_await database_task(database_path_, "set model enabled", Access::Write, update);
        emit events_.eventReceived(BackendEvent{BackendEvent::ModelAvailabilityChanged{id, enabled}});
    }

    QCoro::Task<void> removeModelConfig(ModelId id) override
    {
        const auto remove = [id](Database &db) {
            catalog::validate(id);
            db.write(R"sql(
                UPDATE model_config SET enabled = 1, manual = 0, overrides = ?, defaults = ?
                WHERE provider_id = ? AND model_id = ? AND EXISTS (
                    SELECT 1 FROM model_discovery WHERE provider_id = ? AND model_id = ?
                )
            )sql", catalog::encode(ModelOverrides{}), catalog::encode(InferenceOptions{}),
                uuid(id.provider), id.model, uuid(id.provider), id.model);
            if (db.changes())
                return;
            db.write("DELETE FROM model_config WHERE provider_id = ? AND model_id = ?", uuid(id.provider), id.model);
        };
        co_await database_task(database_path_, "remove model", Access::Write, remove);
        model_changed(id.provider, id);
    }

    QCoro::Task<std::optional<ModelDescriptor>> refreshCapabilities(
        ModelId id, StoragePolicy storage, bool after_use, std::stop_token cancellation) override
    {
        const auto revision = configuration_revisions_.value(id.provider.value);
        const auto target = co_await load_inference_target(database_path_, id, false);
        if (revision != configuration_revisions_.value(id.provider.value))
            co_return std::nullopt;
        if (!target.provider.discovery_enabled || cancellation.stop_requested())
            co_return std::nullopt;
        const bool persistent = storage == StoragePolicy::Persistent;
        auto known = target.model.discovered;
        if (embedded(target.provider))
            co_return known;
        if (!persistent) {
            const auto rows = private_observations_.value(id.provider.value);
            const auto match = std::ranges::find_if(rows, [&](const auto &model) { return model.id == id; });
            if (match != rows.end() && (!known ||
                match->metadata.value("listed_at").toInteger() >= known->metadata.value("listed_at").toInteger()))
                known = *match;
        }

        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto timestamp = known ? known->metadata.value("listed_at").toInteger() : 0;
        const bool llama = known && known->metadata.value("llama_cpp").toBool();
        const bool inspected = known && known->metadata.value("props_observed_at").toInteger() > 0;
        const bool loaded = known && known->loadState == ModelDescriptor::LoadState::Loaded &&
            !known->metadata.value("props_provisional").toBool();
        const bool needs_properties = llama && (!inspected || !loaded);
        if (!after_use && timestamp > 0 && timestamp <= now &&
            now - timestamp < (needs_properties ? 10'000 : 60'000))
            co_return known;
        if (after_use && (!llama || (inspected && loaded)))
            co_return known;
        const auto key = refresh_key(id.provider, revision, persistent);
        if (!after_use && retry_after_.value(key) > now && !in_flight_.contains(key))
            co_return known;
        try {
            auto rows = co_await refresh_snapshot(id.provider, persistent, cancellation, true);
            const auto match = std::ranges::find_if(rows, [&](const auto &model) { return model.id == id; });
            if (match != rows.end())
                co_return *match;
            co_return std::nullopt;
        } catch (const std::exception &) {
            if (revision != configuration_revisions_.value(id.provider.value) || cancellation.stop_requested())
                co_return std::nullopt;
            retry_after_.insert(key, QDateTime::currentMSecsSinceEpoch() + 10'000);
            co_return known;
        }
    }

    QCoro::Task<ExecutionId> refreshModels(ProviderId id, std::stop_token cancellation) override
    {
        co_await database_task(database_path_, "check discovery settings", Access::Read, [id](Database &db) {
            read_connection(db, id);
        });
        const ExecutionId execution{QUuid::createUuid()};
        emit events_.eventReceived(BackendEvent{BackendEvent::ExecutionStarted{execution, std::nullopt}});
        try {
            co_await refresh_snapshot(id, true, cancellation);
        } catch (const std::exception &error) {
            const auto outcome = cancellation.stop_requested() ? Outcome::Cancelled : Outcome::Failed;
            emit events_.eventReceived(BackendEvent{BackendEvent::ExecutionFinished{
                execution, outcome, QString::fromUtf8(error.what())}});
            throw;
        }
        emit events_.eventReceived(BackendEvent{BackendEvent::ExecutionFinished{execution, Outcome::Completed, {}}});
        co_return execution;
    }

private:
    static QString refresh_key(ProviderId id, quint64 revision, bool persist)
    {
        return uuid(id) + (persist ? "/saved/" : "/session/") + QString::number(revision);
    }

    QCoro::Task<std::vector<ModelDescriptor>> refresh_snapshot(ProviderId id, bool persist, std::stop_token cancellation, bool automatic = false)
    {
        const auto revision = configuration_revisions_.value(id.value);
        const auto key = refresh_key(id, revision, persist);
        const auto superseded = [&] { return configuration_revisions_.value(id.value) != revision; };
        if (const auto running = in_flight_.value(key); running.isValid()) {
            auto result = co_await running;
            if (cancellation.stop_requested())
                throw std::runtime_error{"Model refresh cancelled."};
            if (superseded())
                throw std::runtime_error{"Provider settings changed during model refresh."};
            co_return result;
        }
        QPromise<std::vector<ModelDescriptor>> promise;
        promise.start();
        in_flight_.insert(key, promise.future());
        const auto complete = qScopeGuard([&] {
            in_flight_.remove(key);
            promise.finish();
        });
        try {
            const auto connection = co_await database_task(database_path_, "read discovery settings", Access::Read,
                [id](Database &db) { return read_connection(db, id); });
            const auto deadline = automatic ? std::optional{std::chrono::steady_clock::now() + std::chrono::seconds{4}}
                : std::nullopt;
            auto snapshot = co_await discover(connection.config, connection.secret, cancellation, deadline);
            for (auto &row : snapshot)
                row.id.provider = id;
            const auto prior_session = persist ? std::vector<ModelDescriptor>{} : private_observations_.value(id.value);
            snapshot = co_await database_task(database_path_, "apply discovered capabilities", persist ? Access::Write : Access::Read,
                [id, persist, connection, cancellation, prior_session, snapshot = std::move(snapshot)](Database &db) mutable {
                    if (cancellation.stop_requested())
                        throw std::runtime_error{"Model refresh cancelled."};
                    if (!same_discovery_settings(read_connection(db, id), connection))
                        throw std::runtime_error{"Provider connection settings changed during refresh."};
                    for (auto &model : snapshot) {
                        auto prior = db.prepare("SELECT descriptor FROM model_discovery WHERE provider_id = ? AND model_id = ?",
                            uuid(id), model.id.model);
                        const auto ram = std::ranges::find(prior_session, model.id, &ModelDescriptor::id);
                        if (ram != prior_session.end())
                            retain_provisional(model, *ram);
                        else if (prior.next())
                            retain_provisional(model, catalog::decode_descriptor(model.id, prior.text(0)));
                    }
                    if (persist)
                        replace_snapshot(db, id, snapshot);
                    if (cancellation.stop_requested())
                        throw std::runtime_error{"Model refresh cancelled."};
                    return std::move(snapshot);
                });
            if (cancellation.stop_requested())
                throw std::runtime_error{"Model refresh cancelled."};
            if (superseded())
                throw std::runtime_error{"Provider settings changed during model refresh."};
            if (persist) {
                LFLOG_DEBUG << "Saved refreshed model catalog for provider " << uuid(id).toStdString();
                model_changed(id, {}, false);
            } else {
                const auto old = private_observations_.value(id.value);
                const auto old_row = [&](const ModelDescriptor &row) {
                    const auto match = std::ranges::find(old, row.id, &ModelDescriptor::id);
                    return match != old.end() && catalog::encode(*match) == catalog::encode(row);
                };
                private_observations_.insert(id.value, snapshot);
                if (old.size() != snapshot.size() || !std::ranges::all_of(snapshot, old_row))
                    model_changed(id, {}, false);
            }
            promise.addResult(snapshot);
            co_return snapshot;
        } catch (...) {
            promise.setException(std::current_exception());
            throw;
        }
    }

    QCoro::Task<ProviderId> add_provider(ProviderConfig config, CredentialUpdate credential,
                                       std::optional<ModelConfig> model,
                                       std::optional<std::vector<ModelDescriptor>> snapshot = std::nullopt)
    {
        if (config.id.isValid() || (model && model->id.provider.isValid()))
            throw std::invalid_argument{"A new provider must use an assigned provider ID."};
        const ProviderId id{QUuid::createUuid()};
        config.id = id;
        catalog::validate(config);
        validate_provider_credential(config, credential);
        if (embedded(config)) {
            if (model)
                throw std::invalid_argument{"Select a GGUF file to add an embedded model."};
            snapshot = co_await discover(config, {}, {});
        }
        const bool has_models = model.has_value() || snapshot.has_value();
        const auto insert = [config = std::move(config), credential = std::move(credential),
                             model = std::move(model), snapshot = std::move(snapshot)](Database &db) mutable {
            insert_provider(db, config, credential);
            if (model) {
                model->id.provider = config.id;
                write_model(db, *model, false);
            }
            if (snapshot)
                replace_snapshot(db, config.id, *snapshot);
        };
        co_await database_task(database_path_, "add provider", Access::Write, insert);
        provider_changed(id);
        if (has_models)
            model_changed(id);
        co_return id;
    }

    QCoro::Task<void> save_model(ModelConfig config, bool replace)
    {
        const auto id = config.id;
        const auto save = [config = std::move(config), replace](Database &db) {
            write_model(db, config, replace);
        };
        co_await database_task(database_path_, "save model", Access::Write, save);
        model_changed(id.provider, id);
    }

    void provider_changed(ProviderId id)
    {
        emit events_.eventReceived(BackendEvent{BackendEvent::ProvidersChanged{id}});
    }

    void model_changed(ProviderId id, std::optional<ModelId> model = std::nullopt, bool configuration_changed = true)
    {
        emit events_.eventReceived(BackendEvent{BackendEvent::ModelsChanged{id, std::move(model), configuration_changed}});
    }

    QString database_path_;
    IEventSource &events_;
    QHash<QString, QFuture<std::vector<ModelDescriptor>>> in_flight_;
    QHash<QUuid, std::vector<ModelDescriptor>> private_observations_;
    QHash<QString, qint64> retry_after_;
    QHash<QUuid, quint64> configuration_revisions_;
};

} // namespace

QCoro::Task<InferenceTarget> load_inference_target(QString database_path, ModelId model, bool include_credentials)
{
    catalog::validate(model);
    const auto load = [model, include_credentials](Database &db) {
        db.execute("BEGIN", "begin inference target snapshot");
        auto provider = db.prepare(R"sql(
            SELECT p.id, p.type, p.name, p.enabled, p.deployment, p.endpoint, p.discovery_enabled,
                   p.options, p.defaults, CASE WHEN ?2 THEN c.secret END
            FROM provider_config AS p LEFT JOIN provider_credential AS c ON c.provider_id = p.id
            WHERE p.id = ?1 AND p.enabled = 1
        )sql", uuid(model.provider), int(include_credentials));
        if (!provider.next())
            throw std::invalid_argument{"The inference provider is unavailable."};
        auto selected = db.prepare(R"sql(
            SELECT m.provider_id, m.model_id, m.enabled, m.manual, m.overrides, m.defaults, d.descriptor
            FROM model_config AS m LEFT JOIN model_discovery AS d USING (provider_id, model_id)
            WHERE m.provider_id = ? AND m.model_id = ? AND m.enabled = 1
                AND (m.manual = 1 OR d.model_id IS NOT NULL)
        )sql", uuid(model.provider), model.model);
        if (!selected.next())
            throw std::invalid_argument{"The inference model is unavailable."};
        return InferenceTarget{read_provider(provider), read_record(selected), include_credentials ? read_secret(provider) : QString{}};
    };
    co_return co_await database_task(database_path, "resolve inference model", Access::Read, load);
}

std::unique_ptr<IModelService> make_model_service(QString database_path, IEventSource &events)
{
    return std::make_unique<ModelService>(std::move(database_path), events);
}

} // namespace gloriosus
