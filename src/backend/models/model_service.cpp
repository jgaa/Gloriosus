#include "model_service.h"

#include "catalog_values.h"
#include "package_store.h"

#ifdef GLORIOSUS_LOCAL_LLAMA
#include "gguf_discovery.h"
#include "local_chat.h"
#include <QDirListing>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QtConcurrentRun>
#ifdef Q_OS_LINUX
#include <sys/stat.h>
#include <sys/xattr.h>
#endif
#endif
#include "../inference/openai_compatible/model_discovery.h"
#include "../storage/database_task.h"
#include "../inference/openai_compatible/openai_provider.h"

#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QFuture>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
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
    if (embedded(config))
        throw std::invalid_argument{"Register files through the local model library."};
    inference::openai::Provider provider{std::move(config), std::move(secret)};
    models = co_await provider.discover(context);
    if (!models)
        throw std::invalid_argument{"Discovery is disabled for this provider."};
    co_return std::move(*models);
}

#ifdef GLORIOSUS_LOCAL_LLAMA
QString encode_files(const QStringList &files)
{
    return QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(files)).toJson(QJsonDocument::Compact));
}

struct LocalFileKeys {
    QString fingerprint;
    QString identity;
};

LocalFileKeys local_file_keys(const QStringList &files)
{
    QStringList paths;
    QStringList identities;
    for (const auto &file : files) {
        auto path = QFileInfo(file).canonicalFilePath();
        if (path.isEmpty())
            return {};
#ifdef Q_OS_LINUX
        const auto runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
        const auto encoded = QFile::encodeName(path);
        if (path.startsWith(u"/run/flatpak/doc/") || (!runtime.isEmpty() && path.startsWith(runtime + u"/doc/"))) {
            // Different exports of the same host file have distinct FUSE inodes.
            // Use this attribute only for comparison and keep the granted path for access.
            char host_path[4096];
            const auto length = getxattr(encoded.constData(), "user.document-portal.host-path",
                host_path, sizeof(host_path));
            if (length > 0) {
                const auto host = QFile::decodeName(QByteArray(host_path, length));
                if (host.startsWith(u'/') && !host.contains(QChar::Null))
                    path = host;
            }
        } else {
            struct stat info{};
            if (stat(encoded.constData(), &info) == 0) {
                // A rename keeps the inode, length and modification time. Size and time
                // also help distinguish a reused inode after deleting the original file.
                identities.append(QStringLiteral("%1:%2:%3:%4:%5")
                    .arg(qulonglong(info.st_dev)).arg(qulonglong(info.st_ino)).arg(qlonglong(info.st_size))
                    .arg(qlonglong(info.st_mtim.tv_sec)).arg(qlonglong(info.st_mtim.tv_nsec)));
            }
        }
#endif
        paths.append(path);
    }
    const auto hash = [](const QStringList &values) {
        return QString::fromLatin1(QCryptographicHash::hash(encode_files(values).toUtf8(),
            QCryptographicHash::Sha256).toHex());
    };
    return {hash(paths), !identities.empty() && identities.size() == paths.size()
        ? QStringLiteral("inode:") + hash(identities) : QString{}};
}

InstalledPackageId bound_package(Database &db, const ModelId &id)
{
    auto row = db.prepare("SELECT package_id FROM local_model WHERE provider_id = ? AND model_id = ?",
        uuid(id.provider), id.model);
    if (!row.next())
        throw std::invalid_argument{"The local model is no longer registered."};
    return {QUuid::fromString(row.text(0))};
}

void read_gguf_references(const packages::Registration &entry, LocalModelConfig &config)
{
    if (entry.package.layout.format != u"gguf")
        throw std::invalid_argument{"The registered package is not GGUF."};
    config.origin = static_cast<LocalModelConfig::Origin>(entry.package.origin);
    config.directory = entry.directory;
    for (const auto &file : entry.references.files) {
        if (file.component.role == u"weights")
            config.files.append(file.path);
        else if (file.component.role == u"projector" && !config.projector)
            config.projector = file.path;
        else
            throw std::invalid_argument{"The GGUF package has an unsupported component layout."};
    }
    if (config.files.empty())
        throw std::invalid_argument{"The GGUF package has no weights."};
}

packages::References gguf_references(const LocalModelConfig &config)
{
    packages::References result;
    for (const auto &path : config.files)
        result.files.push_back({{QFileInfo(path).fileName(), QStringLiteral("weights"), {}}, path});
    if (config.projector)
        result.files.push_back({{QFileInfo(*config.projector).fileName(), QStringLiteral("projector"), {}},
            *config.projector});
    return result;
}

InstalledPackageId find_gguf_package(Database &db, ProviderId provider, const LocalModelConfig &config,
    const LocalFileKeys &keys)
{
    auto row = db.prepare(R"sql(
        SELECT p.id FROM installed_package p LEFT JOIN local_model l ON l.package_id = p.id
        WHERE p.format = 'gguf' AND (l.provider_id IS NULL OR l.provider_id = ?)
            AND (p.fingerprint = ? OR (SELECT json_extract(f.value, '$.path')
                FROM json_each(p.components) f WHERE json_extract(f.value, '$.role') = 'weights'
                ORDER BY f.key LIMIT 1) = ?
                OR p.file_identity = NULLIF(?, ''))
        ORDER BY l.model_id IS NULL, l.model_id, p.id LIMIT 1
    )sql", uuid(provider), keys.fingerprint, config.files.front(), keys.identity);
    return row.next() ? InstalledPackageId{QUuid::fromString(row.text(0))} : InstalledPackageId{};
}

void update_gguf_references(Database &db, packages::Registration &entry, const LocalModelConfig &config,
    const LocalFileKeys &keys)
{
    LocalModelConfig existing;
    read_gguf_references(entry, existing);
    const bool paths_changed = existing.files != config.files || existing.projector != config.projector;
    if (!paths_changed && entry.fingerprint == keys.fingerprint &&
        entry.file_identity == keys.identity)
        return;
    if (paths_changed) {
        if (existing.files.size() == config.files.size() &&
            existing.projector.has_value() == config.projector.has_value()) {
            auto weight = config.files.cbegin();
            for (auto &file : entry.references.files)
                file.path = file.component.role == u"weights" ? *weight++ : *config.projector;
        } else {
            entry.references = gguf_references(config);
        }
    }
    entry.fingerprint = keys.fingerprint;
    entry.file_identity = keys.identity;
    packages::replace_references(db, entry);
}

void ensure_local_provider(Database &db, ProviderId id)
{
    auto row = db.prepare("SELECT 1 FROM provider_config WHERE id = ? AND type = 'local-llama'", uuid(id));
    if (!row.next())
        throw std::invalid_argument{"Select the built-in local provider."};
}

void check_scan(std::stop_token stop)
{
    if (stop.stop_requested())
        throw std::runtime_error{"Local model scan cancelled."};
}

struct FileSelection {
    std::vector<LocalModelConfig> models;
    bool scanned = false;
};

FileSelection collect_files(QStringList paths, bool directory, std::stop_token stop)
{
    FileSelection result;
    QString root;
    if (directory) {
        root = paths.value(0);
        const QFileInfo info(root);
        if (!info.isAbsolute() || !info.isDir() || !info.isReadable())
            return result;
        paths.clear();
        qsizetype entries = 0;
        for (const auto &entry : QDirListing(root)) {
            check_scan(stop);
            if (++entries > 4096)
                throw std::runtime_error{"The registered directory exceeds the scan entry limit."};
            if (entry.isFile() && entry.suffix().compare(u"gguf", Qt::CaseInsensitive) == 0)
                paths.append(entry.filePath());
        }
    }
    paths.removeDuplicates();
    paths.sort(Qt::CaseSensitive);
    static const QRegularExpression shard{QStringLiteral(R"(^(.+)-(\d{5})-of-(\d{5})\.gguf$)"),
        QRegularExpression::CaseInsensitiveOption};
    QHash<QString, QStringList> splits;
    QStringList projectors;
    for (const auto &path : paths) {
        check_scan(stop);
        const QFileInfo file(path);
        if (!file.isAbsolute() || file.suffix().compare(u"gguf", Qt::CaseInsensitive) != 0)
            continue;
        const auto match = shard.match(file.fileName());
        if (match.hasMatch()) {
            const auto key = match.captured(1) + u'/' + match.captured(3);
            splits[key].append(path);
        } else {
            try {
                if (local_llama::is_projector_file(path, {{}, stop})) {
                    projectors.append(path);
                    continue;
                }
            } catch (const std::exception &) {
                check_scan(stop);
                continue;
            }
            LocalModelConfig model;
            model.files = {path};
            result.models.push_back(std::move(model));
        }
    }
    for (auto files : splits) {
        std::ranges::sort(files, {}, [](const QString &file) { return QFileInfo(file).fileName(); });
        if (shard.match(QFileInfo(files.front()).fileName()).captured(2) != u"00001")
            continue;
        LocalModelConfig model;
        model.files = std::move(files);
        result.models.push_back(std::move(model));
    }
    for (auto &model : result.models) {
        if (directory) {
            model.directory = root;
            model.origin = LocalModelConfig::Origin::RegisteredDirectory;
        }
        const auto stem = QFileInfo(model.files.front()).completeBaseName();
        const auto split = shard.match(QFileInfo(model.files.front()).fileName());
        const auto base = split.hasMatch() ? split.captured(1) : stem;
        const auto named = std::ranges::find_if(projectors, [&](const QString &file) {
            return QFileInfo(file).completeBaseName().compare(QStringLiteral("mmproj-") + base, Qt::CaseInsensitive) == 0;
        });
        if (named != projectors.end())
            model.projector = *named;
        else if (result.models.size() == 1 && projectors.size() == 1 &&
            (!directory || !QFileInfo(projectors.front()).fileName().startsWith(u"mmproj-", Qt::CaseInsensitive)))
            model.projector = projectors.front();
    }
    result.scanned = true;
    return result;
}

void store_local_descriptor(Database &db, const ModelDescriptor &descriptor)
{
    db.write(R"sql(
        INSERT INTO model_discovery(provider_id, model_id, descriptor) VALUES (?, ?, ?)
        ON CONFLICT(provider_id, model_id) DO UPDATE SET descriptor = excluded.descriptor
    )sql", uuid(descriptor.id.provider), descriptor.id.model, catalog::encode(descriptor));
}
#endif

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
            while (rows.next()) {
#ifndef GLORIOSUS_LOCAL_LLAMA
                if (rows.text(1) == QLatin1String(embedded_llama_type))
                    continue;
#endif
                values.push_back(read_provider(rows));
            }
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
        const auto update = [config = std::move(config), credential = std::move(credential)](Database &db) {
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
            if (invalidate && !embedded(config)) {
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
            auto row = db.prepare("SELECT type FROM provider_config WHERE id = ?", uuid(id));
            if (row.next() && row.text(0) == QLatin1String(embedded_llama_type))
                throw std::invalid_argument{"The built-in provider can be disabled in its settings."};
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
                SELECT m.provider_id, m.model_id, m.enabled, m.manual, m.overrides, m.defaults, d.descriptor,
                    p.type, i.components
                FROM model_config AS m JOIN provider_config AS p ON p.id = m.provider_id
                LEFT JOIN model_discovery AS d USING (provider_id, model_id)
                LEFT JOIN local_model AS l USING (provider_id, model_id)
                LEFT JOIN installed_package AS i ON i.id = l.package_id
                WHERE m.enabled = 1 AND p.enabled = 1 AND (m.manual = 1 OR d.model_id IS NOT NULL)
                    AND (p.type != 'local-llama' OR l.runtime_ready = 1)
                ORDER BY p.name COLLATE NOCASE, p.id, m.model_id
            )sql");
            std::vector<ModelDescriptor> values;
            while (rows.next()) {
#ifndef GLORIOSUS_LOCAL_LLAMA
                if (rows.text(7) == QLatin1String(embedded_llama_type))
                    continue;
#else
                if (!rows.isNull(8) && !packages::decode_references(rows.text(8)).available())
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
                    SELECT m.provider_id, m.model_id, m.enabled, m.manual, m.overrides, m.defaults, d.descriptor,
                        l.runtime_ready, l.residency_group, l.options, i.components
                    FROM model_config AS m LEFT JOIN model_discovery AS d USING (provider_id, model_id)
                    LEFT JOIN local_model AS l USING (provider_id, model_id)
                    LEFT JOIN installed_package AS i ON i.id = l.package_id
                    WHERE m.provider_id = ? AND (m.manual = 1 OR d.model_id IS NOT NULL) ORDER BY m.model_id
                )sql", uuid(provider));
                std::vector<ModelRecord> values;
                while (rows.next()) {
                    auto record = read_record(rows);
                    if (!rows.isNull(7)) {
                        record.effective.metadata.insert("local_available", rows.integer(7) != 0 &&
                            packages::decode_references(rows.text(10)).available());
                        record.effective.metadata.insert("residency_group", rows.text(8));
                        record.effective.metadata.insert("local_load_options", catalog::decode_options(rows.text(9)));
                    }
                    values.push_back(std::move(record));
                }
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
#ifdef GLORIOSUS_LOCAL_LLAMA
        if (!co_await manager_.unload(id))
            throw std::runtime_error{"Wait for the embedded inference requests to finish before removing this model."};
#endif
        const auto remove = [id](Database &db) {
            catalog::validate(id);
            auto local = db.prepare(R"sql(
                SELECT p.fingerprint, p.file_identity, p.id FROM local_model l
                JOIN installed_package p ON p.id = l.package_id
                WHERE l.provider_id = ? AND l.model_id = ?
            )sql", uuid(id.provider), id.model);
            if (local.next()) {
                for (int column : {0, 1}) {
                    const auto key = local.text(column);
                    if (!key.isEmpty())
                        db.write("INSERT OR IGNORE INTO excluded_local_model VALUES (?)", key);
                }
                const auto package_id = local.text(2);
                db.write("DELETE FROM model_config WHERE provider_id = ? AND model_id = ?", uuid(id.provider), id.model);
                db.write("DELETE FROM installed_package WHERE id = ?", package_id);
                return;
            }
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

#ifdef GLORIOSUS_LOCAL_LLAMA
    local_llama::ResidencyManager &manager() { return manager_; }

    QCoro::Task<void> shutdownLocalModels() override { return manager_.shutdown(); }

    QString localModelState(const ModelId &id) const override { return manager_.state(id); }

    QCoro::Task<void> setLocalModelLoaded(ModelId id, bool load, std::stop_token stop) override
    {
        if (load) {
            auto target = co_await load_inference_target(database_path_, id, false, true);
            if (!target.local || !target.residency_group)
                throw std::invalid_argument{"Select a registered local model."};
            const auto options = local_llama::resolve_load_options(target.provider.options,
                target.residency_group->load_defaults, target.local->load_overrides);
            auto lease = co_await manager_.acquire(*target.local, *target.residency_group, options, {{}, stop});
        } else if (!co_await manager_.unload(id)) {
            throw std::runtime_error{"The model is currently in use."};
        }
        model_changed(id.provider, id, false);
    }

    QCoro::Task<std::vector<ResidencyGroup>> residencyGroups(ProviderId provider) override
    {
        co_return co_await database_task(database_path_, "list residency groups", Access::Read, [provider](Database &db) {
            std::vector<ResidencyGroup> result;
            auto rows = db.prepare(R"sql(
                SELECT id, name, capacity, idle_seconds, options FROM local_residency_group
                WHERE provider_id = ? ORDER BY id != provider_id, name COLLATE NOCASE, id
            )sql", uuid(provider));
            while (rows.next()) {
                ResidencyGroup group{{QUuid::fromString(rows.text(0))}, provider, rows.text(1), {},
                    static_cast<int>(rows.integer(2))};
                if (!rows.isNull(3))
                    group.idle_timeout = std::chrono::seconds{rows.integer(3)};
                group.load_defaults = catalog::decode_options(rows.text(4));
                result.push_back(std::move(group));
            }
            return result;
        });
    }

    QCoro::Task<void> configureLocalGroup(ResidencyGroup group) override
    {
        if (!group.id.isValid())
            group.id = {QUuid::createUuid()};
        auto profile = local_llama::default_profile(group.provider);
        profile.default_group = group.id;
        profile.groups = {group};
        local_llama::validate_profile(profile);
        co_await database_task(database_path_, "save residency group", Access::Write, [group](Database &db) {
            ensure_local_provider(db, group.provider);
            db.write(R"sql(
                INSERT INTO local_residency_group(id, provider_id, name, capacity, idle_seconds, options)
                VALUES (?, ?, ?, ?, ?, ?)
                ON CONFLICT(id) DO UPDATE SET name = excluded.name, capacity = excluded.capacity,
                    idle_seconds = excluded.idle_seconds, options = excluded.options
                WHERE provider_id = excluded.provider_id
            )sql", group.id.value.toString(QUuid::WithoutBraces), uuid(group.provider), group.name,
                group.max_loaded_models, group.idle_timeout ? std::optional<qint64>{group.idle_timeout->count()} : std::nullopt,
                catalog::encode(group.load_defaults));
            if (!db.changes())
                throw std::invalid_argument{"The residency group belongs to another provider."};
        });
        manager_.updateGroup(group);
        model_changed(group.provider);
    }

    QCoro::Task<void> configureLocalModel(ModelId id, ResidencyGroupId group, QJsonObject options) override
    {
        local_llama::resolve_load_options({}, {}, options);
        if (!co_await manager_.unload(id))
            throw std::runtime_error{"The model must finish its current requests before changing its loading configuration."};
        co_await database_task(database_path_, "save local model options", Access::Write,
            [id, group, options = std::move(options)](Database &db) {
                const auto group_id = group.value.toString(QUuid::WithoutBraces);
                db.write(R"sql(
                    UPDATE local_model SET residency_group = ?, options = ? WHERE provider_id = ? AND model_id = ?
                        AND EXISTS (SELECT 1 FROM local_residency_group WHERE id = ? AND provider_id = ?)
                )sql", group_id, catalog::encode(options), uuid(id.provider), id.model, group_id, uuid(id.provider));
                if (!db.changes())
                    throw std::invalid_argument{"Select a registered model and a residency group from its provider."};
            });
        model_changed(id.provider, id);
    }

    QCoro::Task<ModelId> registerLocalModel(ProviderId provider, LocalModelConfig config,
        std::optional<ModelId> locate, std::stop_token stop) override
    {
        return registerGGUF(provider, std::move(config), locate, {}, stop);
    }

    QCoro::Task<ModelId> bindInstalledPackage(ProviderId provider, InstalledPackageId id,
        std::stop_token stop) override
    {
        auto config = co_await database_task(database_path_, "read GGUF package for binding", Access::Read,
            [id](Database &db) {
                const auto entry = packages::read(db, id);
                if (!entry || !entry->references.available())
                    throw std::invalid_argument{"The installed GGUF package is unavailable."};
                LocalModelConfig config;
                read_gguf_references(*entry, config);
                return config;
            });
        co_return co_await registerGGUF(provider, std::move(config), {}, id, stop);
    }

    QCoro::Task<ModelId> registerGGUF(ProviderId provider, LocalModelConfig config,
        std::optional<ModelId> locate, InstalledPackageId installed, std::stop_token stop)
    {
        if (locate && locate->provider != provider)
            throw std::invalid_argument{"The model belongs to another provider."};
        const auto origin = config.origin;
        if ((origin == LocalModelConfig::Origin::RegisteredDirectory) != !config.directory.isEmpty())
            throw std::invalid_argument{"Invalid source for the local model registration."};
        std::optional<packages::Registration> previous;
        if (locate) {
            previous = co_await database_task(database_path_, "read package for relocation", Access::Read,
                [id = *locate](Database &db) { return packages::read(db, bound_package(db, id)); });
            if (!previous)
                throw std::invalid_argument{"The local model is no longer registered."};
            if (!config.projector) {
                LocalModelConfig registered;
                read_gguf_references(*previous, registered);
                config.projector = registered.projector;
            }
        }

        auto profile = local_llama::default_profile(provider);
        config.id = locate.value_or(ModelId{provider, QUuid::createUuid().toString(QUuid::WithoutBraces)});
        config.residency_group = profile.default_group;
        auto load_overrides = std::exchange(config.load_overrides, QJsonObject{});
        profile.models.push_back(std::move(config));
        auto inspected = co_await local_llama::inspect_models(std::move(profile), {{}, stop});
        auto model = std::move(inspected.front());

        // Commit a new package before creating any runtime binding. A failed
        // binding can be retried against the same installed package.
        auto package_id = previous ? previous->package.id : installed;
        if (!previous && !installed.isValid()) {
            package_id = co_await database_task(database_path_, "publish referenced GGUF package", Access::Write,
                [&model, stop](Database &db) {
                    check_scan(stop);
                    const auto &config = model.config;
                    auto references = gguf_references(config);
                    const auto keys = local_file_keys(config.files);
                    if (keys.fingerprint.isEmpty() || !references.available())
                        throw std::runtime_error{"A registered GGUF file became inaccessible."};
                    if (config.origin == LocalModelConfig::Origin::RegisteredDirectory) {
                        auto excluded = db.prepare("SELECT 1 FROM excluded_local_model WHERE fingerprint IN (?, ?)",
                            keys.fingerprint, keys.identity);
                        if (excluded.next())
                            return InstalledPackageId{};
                    }
                    const auto existing = find_gguf_package(db, config.id.provider, config, keys);
                    if (existing.isValid())
                        return existing;

                    packages::Registration entry;
                    entry.package.id = {QUuid::createUuid()};
                    entry.package.name = model.descriptor.name;
                    entry.package.layout.format = QStringLiteral("gguf");
                    entry.package.layout.architecture = model.descriptor.metadata.value("architecture").toString();
                    entry.package.origin = static_cast<InstalledModelPackage::Origin>(config.origin);
                    entry.references = std::move(references);
                    entry.directory = config.directory;
                    entry.fingerprint = keys.fingerprint;
                    entry.file_identity = keys.identity;
                    packages::insert(db, entry);
                    return entry.package.id;
                });
        }
        if (!package_id.isValid())
            co_return ModelId{};
        if (!previous && !installed.isValid())
            emit events_.eventReceived(BackendEvent{BackendEvent::InstalledPackagesChanged{package_id}});

        auto result = co_await database_task(database_path_, "bind installed GGUF package", Access::Write,
            [model = std::move(model), load_overrides = std::move(load_overrides), package_id, locate,
                previous = std::move(previous), stop](Database &db) mutable {
                check_scan(stop);
                auto &config = model.config;
                ensure_local_provider(db, config.id.provider);
                local_llama::resolve_load_options({}, {}, load_overrides);
                const auto provider = uuid(config.id.provider);
                auto entry = packages::read(db, package_id);
                if (!entry)
                    throw std::invalid_argument{"The installed GGUF package was removed."};
                const auto keys = local_file_keys(config.files);
                if (keys.fingerprint.isEmpty() || !gguf_references(config).available())
                    throw std::runtime_error{"A registered GGUF file became inaccessible."};

                LocalModelConfig registered;
                read_gguf_references(*entry, registered);
                auto binding = db.prepare(R"sql(
                    SELECT model_id, runtime_ready FROM local_model WHERE package_id = ? AND provider_id = ?
                )sql", packages::key(package_id), provider);
                const bool bound = binding.next();
                if (locate) {
                    const auto other = find_gguf_package(db, config.id.provider, config, keys);
                    if (other.isValid() && other != package_id)
                        throw std::invalid_argument{"Those files are registered under another model."};
                    if (!bound || binding.text(0) != locate->model ||
                        entry->reference_revision != previous->reference_revision)
                        throw std::invalid_argument{"The local model registration changed. Locate its files again."};
                } else {
                    if (config.origin == LocalModelConfig::Origin::RegisteredDirectory) {
                        auto excluded = db.prepare("SELECT 1 FROM excluded_local_model WHERE fingerprint IN (?, ?)",
                            keys.fingerprint, keys.identity);
                        if (excluded.next())
                            return ModelId{};
                    } else {
                        db.write("DELETE FROM excluded_local_model WHERE fingerprint IN (?, ?)", keys.fingerprint, keys.identity);
                    }
                    if (bound) {
                        config.id.model = binding.text(0);
                        // Overlapping discoveries keep existing usable references and projectors.
                        if ((binding.integer(1) && entry->references.available()) ||
                            (registered.projector && config.projector != registered.projector))
                            return config.id;
                    } else if (registered.files != config.files || registered.projector != config.projector) {
                        throw std::invalid_argument{"The inspected files differ from the installed GGUF package."};
                    }
                    if (!registered.projector && config.projector) {
                        config.projector.reset();
                        model.descriptor.metadata.remove("clip.has_vision_encoder");
                        model.descriptor.metadata.remove("clip.has_audio_encoder");
                    }
                }

                update_gguf_references(db, *entry, config, keys);
                if (bound) {
                    db.write("UPDATE local_model SET runtime_ready = 1 WHERE package_id = ?", packages::key(package_id));
                } else {
                    ModelConfig record;
                    record.id = config.id;
                    record.manual = true;
                    write_model(db, record, false);
                    db.write(R"sql(
                        INSERT INTO local_model(provider_id, model_id, package_id, runtime_ready, residency_group, options)
                        VALUES (?, ?, ?, 1, ?, ?)
                    )sql", provider, config.id.model, packages::key(package_id), provider,
                        catalog::encode(load_overrides));
                }
                model.descriptor.id = config.id;
                store_local_descriptor(db, model.descriptor);
                return config.id;
            });
        if (result.provider.isValid()) {
            if (locate)
                emit events_.eventReceived(BackendEvent{BackendEvent::InstalledPackagesChanged{package_id}});
            model_changed(provider, result);
        }
        co_return result;
    }

    QCoro::Task<void> importLocalModels(ProviderId provider, QStringList paths, bool directory,
        std::optional<ModelId> locate, std::stop_token stop) override
    {
        if (paths.empty())
            co_return;
        if (paths.size() > 4096 || (directory && (paths.size() != 1 || locate)))
            throw std::invalid_argument{"Invalid selection for the local model library."};
        if (directory) {
            co_await database_task(database_path_, "register model directory", Access::Write,
                [provider, root = paths.front()](Database &db) {
                    ensure_local_provider(db, provider);
                    if (!QFileInfo(root).isAbsolute())
                        throw std::invalid_argument{"Select an absolute directory path."};
                    db.write("INSERT OR IGNORE INTO local_model_directory(path) VALUES (?)", root);
                });
        }
        co_await import_selection(provider, std::move(paths), directory, locate, stop);
    }
#endif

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
        const auto config = co_await database_task(database_path_, "check discovery settings", Access::Read, [id](Database &db) {
            auto row = db.prepare(R"sql(
                SELECT id, type, name, enabled, deployment, endpoint, discovery_enabled, options, defaults
                FROM provider_config WHERE id = ?
            )sql", uuid(id));
            if (!row.next())
                throw std::invalid_argument{"The provider is unavailable."};
            auto provider = read_provider(row);
            if (!embedded(provider))
                read_connection(db, id);
            return provider;
        });
        const ExecutionId execution{QUuid::createUuid()};
        emit events_.eventReceived(BackendEvent{BackendEvent::ExecutionStarted{execution, std::nullopt}});
        try {
#ifdef GLORIOSUS_LOCAL_LLAMA
            if (embedded(config))
                co_await rescan_local(id, cancellation);
            else
#endif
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
#ifdef GLORIOSUS_LOCAL_LLAMA
    QCoro::Task<void> import_selection(ProviderId provider, QStringList paths, bool directory,
        std::optional<ModelId> locate, std::stop_token stop)
    {
        auto selection = co_await QtConcurrent::run([paths = std::move(paths), directory, stop] {
            return collect_files(paths, directory, stop);
        });
        if (!selection.scanned)
            throw std::runtime_error{"The registered directory is unavailable."};
        if (locate && selection.models.size() != 1)
            throw std::invalid_argument{"Select the files for one model to restore its registration."};
        bool registered = false;
        for (auto &config : selection.models) {
            check_scan(stop);
            try {
                auto id = co_await registerLocalModel(provider, std::move(config), locate, stop);
                registered |= id.provider.isValid();
            } catch (const std::exception &) {
                if (locate)
                    throw;
                check_scan(stop);
                LFLOG_DEBUG << "Skipping local GGUF candidate that could not be registered";
            }
        }
        if (!directory && !registered)
            throw std::runtime_error{"No compatible GGUF model was found. For split models, select all parts or their directory."};
    }

    QCoro::Task<void> rescan_local(ProviderId provider, std::stop_token stop)
    {
        const auto entries = co_await database_task(database_path_, "read local model references", Access::Read,
            [provider](Database &db) {
                using BoundPackage = std::pair<ModelId, packages::Registration>;
                std::pair<std::vector<BoundPackage>, QStringList> result;
                auto models = db.prepare("SELECT model_id, package_id FROM local_model WHERE provider_id = ?", uuid(provider));
                while (models.next()) {
                    auto entry = packages::read(db, {QUuid::fromString(models.text(1))});
                    if (entry)
                        result.first.emplace_back(ModelId{provider, models.text(0)}, std::move(*entry));
                }
                auto directories = db.prepare("SELECT path FROM local_model_directory ORDER BY path");
                while (directories.next())
                    result.second.append(directories.text(0));
                return result;
            });
        for (const auto &[id, entry] : entries.first) {
            check_scan(stop);
            std::optional<local_llama::GgufModel> available;
            try {
                auto profile = local_llama::default_profile(provider);
                LocalModelConfig model;
                read_gguf_references(entry, model);
                model.id = id;
                model.residency_group = profile.default_group;
                profile.models.push_back(std::move(model));
                auto results = co_await local_llama::inspect_models(std::move(profile), {{}, stop});
                available = std::move(results.front());
            } catch (const std::exception &) {
                check_scan(stop);
            }
            co_await database_task(database_path_, "update local model availability", Access::Write,
                [id, package_id = entry.package.id, revision = entry.reference_revision,
                    available = std::move(available), stop](Database &db) {
                    check_scan(stop);
                    auto current = packages::read(db, package_id);
                    if (!current || current->reference_revision != revision)
                        return;
                    const auto keys = available ? local_file_keys(available->config.files) : LocalFileKeys{};
                    const bool accessible = !keys.fingerprint.isEmpty() && gguf_references(available->config).available();
                    db.write(R"sql(
                        UPDATE local_model SET runtime_ready = ?
                        WHERE provider_id = ? AND model_id = ? AND package_id = ?
                    )sql", accessible, uuid(id.provider), id.model, packages::key(package_id));
                    if (db.changes() && accessible) {
                        update_gguf_references(db, *current, available->config, keys);
                        store_local_descriptor(db, available->descriptor);
                    }
                });
            emit events_.eventReceived(BackendEvent{BackendEvent::InstalledPackagesChanged{entry.package.id}});
        }
        for (const auto &directory : entries.second) {
            check_scan(stop);
            try {
                co_await import_selection(provider, QStringList{directory}, true, {}, stop);
            } catch (const std::exception &) {
                check_scan(stop);
                LFLOG_DEBUG << "A registered model directory could not be scanned";
            }
        }
        model_changed(provider, {}, false);
    }
#endif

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
        if (embedded(config))
            throw std::invalid_argument{"The embedded provider is provisioned automatically."};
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
            auto provider = db.prepare("SELECT type FROM provider_config WHERE id = ?", uuid(config.id.provider));
            if (provider.next() && provider.text(0) == QLatin1String(embedded_llama_type)) {
                auto local = db.prepare("SELECT 1 FROM local_model WHERE provider_id = ? AND model_id = ?",
                    uuid(config.id.provider), config.id.model);
                if (!replace || !local.next())
                    throw std::invalid_argument{"Register the GGUF files through the local model library."};
            }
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

#ifdef GLORIOSUS_LOCAL_LLAMA
    local_llama::ResidencyManager manager_;
#endif
    QString database_path_;
    IEventSource &events_;
    QHash<QString, QFuture<std::vector<ModelDescriptor>>> in_flight_;
    QHash<QUuid, std::vector<ModelDescriptor>> private_observations_;
    QHash<QString, qint64> retry_after_;
    QHash<QUuid, quint64> configuration_revisions_;
};

} // namespace

QCoro::Task<InferenceTarget> load_inference_target(QString database_path, ModelId model,
    bool include_credentials, bool verify_local_references)
{
    catalog::validate(model);
    const auto load = [model, include_credentials, verify_local_references](Database &db) {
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
        InferenceTarget target{read_provider(provider), read_record(selected),
            include_credentials ? read_secret(provider) : QString{}};
        if (embedded(target.provider)) {
#ifdef GLORIOSUS_LOCAL_LLAMA
            auto row = db.prepare(R"sql(
                SELECT l.package_id, l.options, g.id, g.name, g.capacity, g.idle_seconds, g.options
                FROM local_model l JOIN local_residency_group g ON g.id = l.residency_group
                WHERE l.provider_id = ? AND l.model_id = ? AND l.runtime_ready = 1
            )sql", uuid(model.provider), model.model);
            if (!row.next())
                throw std::invalid_argument{"The registered GGUF model is unavailable. Rescan or locate its files."};
            const auto entry = packages::read(db, {QUuid::fromString(row.text(0))});
            if (!entry || (verify_local_references && !entry->references.available()))
                throw std::invalid_argument{"A registered GGUF file is inaccessible. Rescan or locate its files."};
            LocalModelConfig local;
            local.id = model;
            read_gguf_references(*entry, local);
            local.load_overrides = catalog::decode_options(row.text(1));
            local.residency_group = {QUuid::fromString(row.text(2))};
            local.available = true;
            ResidencyGroup group{local.residency_group, model.provider, row.text(3), {}, static_cast<int>(row.integer(4))};
            if (!row.isNull(5))
                group.idle_timeout = std::chrono::seconds{row.integer(5)};
            group.load_defaults = catalog::decode_options(row.text(6));
            target.local = std::move(local);
            target.residency_group = std::move(group);
#else
            throw std::invalid_argument{"Embedded inference is unavailable in this build."};
#endif
        }
        return target;
    };
    co_return co_await database_task(database_path, "resolve inference model", Access::Read, load);
}

local_llama::ResidencyManager *local_residency_manager(IModelService *service)
{
#ifdef GLORIOSUS_LOCAL_LLAMA
    if (auto *catalog = dynamic_cast<ModelService *>(service))
        return &catalog->manager();
#else
    Q_UNUSED(service);
#endif
    return nullptr;
}

std::unique_ptr<IModelService> make_model_service(QString database_path, IEventSource &events)
{
    return std::make_unique<ModelService>(std::move(database_path), events);
}

} // namespace gloriosus
