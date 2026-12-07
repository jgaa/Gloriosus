#include "model_service.h"

#include "catalog_values.h"
#include "../inference/openai_compatible/model_discovery.h"
#include "../storage/database_task.h"
#include "../inference/openai_compatible/openai_provider.h"

#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QScopeGuard>
#include <QSet>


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

QCoro::Task<std::vector<ModelDescriptor>> discover(ProviderConfig config, QString secret,
                                                       std::stop_token cancellation)
{
    inference::openai::Provider provider{std::move(config), std::move(secret)};
    auto models = co_await provider.discover(ExecutionContext{{}, cancellation, {}});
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
        co_return std::vector<ProviderType>{{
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
        catalog::validate(credential);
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
        const auto update = [config = std::move(config), credential = std::move(credential)](Database &db) {
            catalog::validate(config);
            catalog::validate(credential);
            db.write(R"sql(
                UPDATE provider_config SET name = ?, enabled = ?, deployment = ?, endpoint = ?,
                    discovery_enabled = ?, options = ?, defaults = ? WHERE id = ? AND type = ?
            )sql", config.name, config.enabled, static_cast<int>(config.deployment),
                QString::fromLatin1(config.endpoint.toEncoded()), config.discovery_enabled,
                catalog::encode(config.options), catalog::encode(config.defaults), uuid(config.id), config.type);
            if (!db.changes())
                throw std::invalid_argument{"The provider no longer exists or its type changed."};
            write_credential(db, config.id, credential);
        };
        co_await database_task(database_path_, "update provider", Access::Write, update);
        provider_changed(id);
        model_changed(id);
    }

    QCoro::Task<void> removeProvider(ProviderId id) override
    {
        co_await database_task(database_path_, "remove provider", Access::Write, [id](Database &db) {
            db.write("DELETE FROM provider_config WHERE id = ?", uuid(id));
        });
        provider_changed(id);
        model_changed(id);
    }

    QCoro::Task<std::vector<ModelDescriptor>> models() override
    {
        co_return co_await database_task(database_path_, "list selectable models", Access::Read, [](Database &db) {
            auto rows = db.prepare(R"sql(
                SELECT m.provider_id, m.model_id, m.enabled, m.manual, m.overrides, m.defaults, d.descriptor
                FROM model_config AS m JOIN provider_config AS p ON p.id = m.provider_id
                LEFT JOIN model_discovery AS d USING (provider_id, model_id)
                WHERE m.enabled = 1 AND p.enabled = 1 AND (m.manual = 1 OR d.model_id IS NOT NULL)
                ORDER BY p.name COLLATE NOCASE, p.id, m.model_id
            )sql");
            std::vector<ModelDescriptor> values;
            while (rows.next())
                values.push_back(read_record(rows).effective);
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

    QCoro::Task<ExecutionId> refreshModels(ProviderId id, std::stop_token cancellation) override
    {
        if (refreshing_.contains(id.value))
            throw std::invalid_argument{"A refresh is already running for this provider."};
        refreshing_.insert(id.value);
        const auto release = qScopeGuard([&] { refreshing_.remove(id.value); });
        const auto read = [id](Database &db) { return read_connection(db, id); };
        auto connection = co_await database_task(database_path_, "read discovery settings", Access::Read, read);
        const ExecutionId execution{QUuid::createUuid()};
        emit events_.eventReceived(BackendEvent{BackendEvent::ExecutionStarted{execution, std::nullopt}});
        try {
            auto snapshot = co_await discover(connection.config, connection.secret, cancellation);
            const auto replace = [id, cancellation, connection = std::move(connection),
                                  snapshot = std::move(snapshot)](Database &db) {
                if (cancellation.stop_requested())
                    throw std::runtime_error{"Model refresh cancelled."};
                const auto current = read_connection(db, id);
                if (inference::openai::model_list_url(current.config) != inference::openai::model_list_url(connection.config) ||
                    current.secret != connection.secret)
                    throw std::runtime_error{"Provider connection settings changed during refresh."};
                replace_snapshot(db, id, snapshot);
                if (cancellation.stop_requested())
                    throw std::runtime_error{"Model refresh cancelled."};
            };
            co_await database_task(database_path_, "merge discovered models", Access::Write, replace);
        } catch (const std::exception &error) {
            const auto outcome = cancellation.stop_requested() ? Outcome::Cancelled : Outcome::Failed;
            emit events_.eventReceived(BackendEvent{BackendEvent::ExecutionFinished{
                execution, outcome, QString::fromUtf8(error.what())}});
            throw;
        }
        model_changed(id);
        emit events_.eventReceived(BackendEvent{BackendEvent::ExecutionFinished{execution, Outcome::Completed, {}}});
        co_return execution;
    }

private:
    QCoro::Task<ProviderId> add_provider(ProviderConfig config, CredentialUpdate credential,
                                       std::optional<ModelConfig> model,
                                       std::optional<std::vector<ModelDescriptor>> snapshot = std::nullopt)
    {
        if (config.id.isValid() || (model && model->id.provider.isValid()))
            throw std::invalid_argument{"A new provider must use an assigned provider ID."};
        const ProviderId id{QUuid::createUuid()};
        const bool has_models = model.has_value() || snapshot.has_value();
        config.id = id;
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

    void model_changed(ProviderId id, std::optional<ModelId> model = std::nullopt)
    {
        emit events_.eventReceived(BackendEvent{BackendEvent::ModelsChanged{id, std::move(model)}});
    }

    QString database_path_;
    IEventSource &events_;
    QSet<QUuid> refreshing_;
};

} // namespace

QCoro::Task<InferenceTarget> load_inference_target(QString database_path, ModelId model)
{
    catalog::validate(model);
    const auto load = [model](Database &db) {
        auto provider = db.prepare(R"sql(
            SELECT p.id, p.type, p.name, p.enabled, p.deployment, p.endpoint, p.discovery_enabled,
                   p.options, p.defaults, c.secret
            FROM provider_config AS p LEFT JOIN provider_credential AS c ON c.provider_id = p.id
            WHERE p.id = ? AND p.enabled = 1
        )sql", uuid(model.provider));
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
        return InferenceTarget{read_provider(provider), read_record(selected), read_secret(provider)};
    };
    co_return co_await database_task(database_path, "resolve inference model", Access::Read, load);
}

std::unique_ptr<IModelService> make_model_service(QString database_path, IEventSource &events)
{
    return std::make_unique<ModelService>(std::move(database_path), events);
}

} // namespace gloriosus
