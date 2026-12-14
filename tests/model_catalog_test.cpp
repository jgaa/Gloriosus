#include "modelcatalog.h"
#include "models/model_service.h"
#include "storage/database.h"
#include "storage/database_task.h"

#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QJsonArray>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>

#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {

using namespace gloriosus;

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

QCoro::Task<void> check_discovery(QString path, const std::ostringstream &logs)
{
    QTcpServer server;
    expect(server.listen(QHostAddress::LocalHost), "Cannot start model listing fixture.");
    QByteArray response;
    QHash<QByteArray, QByteArray> properties;
    QList<QByteArray> property_requests;
    bool correct_request = false;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        QObject::connect(socket, &QTcpSocket::readyRead, socket,
            [&, socket, request = QByteArray{}]() mutable {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n"))
                    return;
                const auto target = request.split(' ').value(1);
                const auto authorized = request.toLower().contains("\r\nauthorization: bearer fixture-key\r\n");
                QByteArray body = response;
                QByteArray status = "200 OK";
                if (target == "/proxy/v1/models")
                    correct_request = authorized;
                else {
                    property_requests.append(target);
                    body = authorized ? properties.value(target) : QByteArray{};
                    if (body.isEmpty()) {
                        status = "404 Not Found";
                        body = "{}";
                    }
                }
                if (body.isEmpty())
                    return;
                socket->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\n"
                              "Connection: close\r\nContent-Length: " + QByteArray::number(body.size()) +
                              "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
    });

    IEventSource source;
    std::optional<Outcome> outcome;
    QObject::connect(&source, &IEventSource::eventReceived, &source, [&](const BackendEvent &event) {
        if (const auto *finished = std::get_if<BackendEvent::ExecutionFinished>(&event.payload))
            outcome = finished->outcome;
    });
    auto service = make_model_service(path, source);
    ProviderConfig draft;
    draft.type = QStringLiteral("openai-compatible");
    draft.name = QStringLiteral("Discovery fixture");
    draft.endpoint = QUrl(QStringLiteral("http://127.0.0.1:%1/proxy/").arg(server.serverPort()));
    const CredentialUpdate credential{CredentialUpdate::Action::Replace, QStringLiteral("fixture-key")};

    response = R"json({"object":"list","data":[
        {"id":"Variant","name":"Small","family":"Family","context_length":4096,
         "default_parameters":{"temperature":0.5},
         "architecture":{"input_modalities":["text","image"],"output_modalities":["text"]}},
        {"id":"variant","name":"Large","family":"Family","status":{"value":"unloaded"}}
    ]})json";
    const auto preview = co_await service->previewModels(draft, credential);
    expect(correct_request && preview.size() == 2 && preview[0].contextTokens == 4096 &&
           preview[0].defaults.temperature == 0.5 && preview[0].operations.size() == 1 &&
           preview[1].loadState == ModelDescriptor::LoadState::Unloaded,
           "Model-list request or normalized metadata was incorrect.");
    const auto id = co_await service->addProviderWithCatalog(draft, credential, preview);
    service = make_model_service(path, source);
    auto records = co_await service->modelRecords(id);
    expect(records.size() == 2 && records.front().discovered && records.front().effective.group == QStringLiteral("Family"),
           "Preview and provider were not saved together.");

    auto config = records.front().config;
    config.overrides.name = QStringLiteral("My variant");
    config.overrides.group = QStringLiteral("My group");
    config.overrides.generation_features = std::vector<OperationDescriptor::FeatureSupport>{
        {OperationDescriptor::Feature::Reasoning, Support::Supported}};
    config.defaults.temperature = 0.25;
    co_await service->configureModel(config);
    co_await service->setModelEnabled(config.id, false);

    ModelConfig manual;
    manual.id = {id, QStringLiteral("Manual")};
    manual.manual = true;
    co_await service->addModel(manual);
    response = R"json({"data":[{"id":"variant"},{"id":"new"}]})json";
    co_await service->refreshModels(id);
    records = co_await service->modelRecords(id);
    expect(correct_request && outcome == Outcome::Completed && records.size() == 3 &&
           records[0].config.manual && records[1].config.id.model == QStringLiteral("new"),
           "Refresh did not remove the absent variant, add the new one and keep the manual model.");

    response = R"json({"data":[{"id":"Variant","context_length":16384,
        "capabilities":{"tool_calling":true},"default_parameters":{"temperature":0.9}}]})json";
    co_await service->refreshModels(id);
    records = co_await service->modelRecords(id);
    expect(records.size() == 2, "Returning discovery ID did not restore the variant.");
    const auto &returned = records.back();
    expect(returned.discovered && !returned.effective.operations.empty() &&
           returned.effective.name == config.overrides.name &&
           returned.effective.group == config.overrides.group && returned.effective.contextTokens == 16384 &&
           returned.effective.operations.front().features.size() == 2 &&
           returned.discovered->defaults.temperature == 0.9 &&
           returned.config.defaults.temperature == 0.25 && !returned.config.enabled,
           "A reappearing model lost overrides or failed to inherit updated metadata.");
    const auto selectable = co_await service->models();
    expect(std::ranges::none_of(selectable, [&](const auto &model) { return model.id == config.id; }),
           "The disabled variant was still selectable.");

    response = R"json({"data":[{"id":"duplicate"},{"id":"duplicate"}]})json";
    bool rejected = false;
    try {
        co_await service->refreshModels(id);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    expect(rejected && outcome == Outcome::Failed && (co_await service->modelRecords(id)).size() == 2,
           "An invalid response changed the saved catalog.");

    response.clear();
    std::stop_source cancellation;
    QTimer::singleShot(50, &server, [&] { cancellation.request_stop(); });
    rejected = false;
    try {
        co_await service->refreshModels(id, cancellation.get_token());
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    expect(rejected && outcome == Outcome::Cancelled && (co_await service->modelRecords(id)).size() == 2,
           "Cancellation did not leave the saved catalog intact.");
    response = R"json({"data":[]})json";
    co_await service->refreshModels(id);
    records = co_await service->modelRecords(id);
    expect(outcome == Outcome::Completed && records.size() == 1 && records.front().config.manual,
           "A successful empty listing did not remove the remaining discovered model.");

    response = R"json({"data":[
        {"id":"bartowski/Qwen3-8B-Instruct-Q4_K_M.gguf"},
        {"id":"qwen3.5:14b","name":"Qwen 3.5 14B"},
        {"id":"qwen4-32b"},
        {"id":"rvn-7b"},
        {"id":"rvn-q4","name":"RVN 1.5B Q4"},
        {"id":"meta-llama/Meta-Llama-3.1-8B"}
    ]})json";
    co_await service->refreshModels(id);
    records = co_await service->modelRecords(id);
    auto expect_group = [&](const char *native_id, const char *group) {
        const auto model = std::ranges::find_if(records, [&](const auto &record) {
            return record.config.id.model == QLatin1String(native_id);
        });
        expect(model != records.end() && model->defaultGroup == QLatin1String(group) &&
               model->effective.group == model->defaultGroup, "Unexpected inferred model group.");
    };
    expect_group("bartowski/Qwen3-8B-Instruct-Q4_K_M.gguf", "Qwen3");
    expect_group("qwen3.5:14b", "Qwen3");
    expect_group("qwen4-32b", "Qwen4");
    expect_group("rvn-7b", "RVN");
    expect_group("rvn-q4", "RVN");
    expect_group("meta-llama/Meta-Llama-3.1-8B", "Llama3");

    using Feature = OperationDescriptor::Feature;
    const auto tool_support = [](const ModelDescriptor &model) {
        if (!model.operations.empty()) {
            const auto &features = model.operations.front().features;
            const auto tool = std::ranges::find(features, Feature::ToolCalling, &OperationDescriptor::FeatureSupport::feature);
            if (tool != features.end())
                return tool->support;
        }
        return Support::Unknown;
    };

    response = R"json({"data":[
        {"id":"loaded/variant+A% &","owned_by":"llamacpp","context_length":131072,
         "meta":{"n_ctx":8192},"status":{"value":"loaded"}},
        {"id":"text-only","owned_by":"llamacpp","status":{"value":"loaded"}},
        {"id":"wrong-alias","owned_by":"llamacpp","meta":{"n_ctx":1024},"status":{"value":"loaded"}},
        {"id":"sleeping","owned_by":"llamacpp","context_length":131072,"status":{"value":"unloaded"}},
        {"id":"generic-tools","supported_parameters":["tools","structured_outputs"]},
        {"id":"generic-disabled","supported_parameters":["tools"],"capabilities":{"tool_calling":false}}
    ]})json";
    const auto router_target = QByteArray("/proxy/props?model=loaded%2Fvariant%2BA%25%20%26&autoload=false");
    properties.insert(router_target, R"json({
        "model_alias":"loaded/variant+A% &","default_generation_settings":{"n_ctx":4096,
            "params":{"temperature":0.25,"top_p":0.9}},
        "endpoint_props":false,"chat_template":"unlogged-template-canary","chat_template_caps":{"supports_tools":true,"supports_tool_calls":true,
            "reasoning_effort_levels":["quick","deliberate","none","rejected"],
            "reasoning_effort_rejected":["rejected"]},
        "modalities":{"vision":true,"audio":false,"video":"malformed"}
    })json");
    properties.insert("/proxy/props?model=text-only&autoload=false", R"json({
        "model_alias":"text-only","n_ctx":2048,
        "chat_template_caps":{"supports_tools":true,"supports_tool_calls":false}
    })json");
    properties.insert("/proxy/props?model=wrong-alias&autoload=false", R"json({
        "model_alias":"text-only","n_ctx":7777,
        "chat_template_caps":{"supports_tools":true,"supports_tool_calls":true}
    })json");
    const auto router = co_await service->previewModels(draft, credential);
    expect(router.size() == 6 && property_requests.size() == 3 && property_requests.front() == router_target,
        "Refresh ignored native alias encoding or queried props for an unloaded or non-llama model.");
    expect(router[0].contextTokens == 4096 && router[0].defaults.temperature == 0.25
        && router[0].defaults.top_p == 0.9 && tool_support(router[0]) == Support::Supported
        && router[0].metadata.contains("chat_template_sha256")
        && router[0].operations.front().combinations.front().optionalInput == std::vector{Modality::Image},
        "The loaded llama.cpp model lost its slot context, defaults, or capabilities.");
    const auto &parameters = router.front().operations.front().parameters;
    const auto effort = std::ranges::find_if(parameters, [](const auto &parameter) {
        return parameter.parameter == InferenceParameter::ReasoningEffort;
    });
    const auto media = router.front().metadata.value("native_inputs").toObject();
    expect(effort != parameters.end() && effort->schema.value("enum") == QJsonArray{"quick", "deliberate", "none"} &&
        effort->schema.value("rejected") == QJsonArray{"rejected"} &&
        media.value(QString::number(int(Modality::Audio))).toObject().value("supported") == false &&
        !media.contains(QString::number(int(Modality::Video))),
        "Discovery lost custom effort levels, explicit media support states, or rejection metadata.");
    expect(router[1].contextTokens == 2048 && tool_support(router[1]) == Support::Unsupported
        && router[2].contextTokens == 1024 && tool_support(router[2]) == Support::Unknown
        && !router[3].contextTokens && router[3].training_context_tokens == 131072
        && tool_support(router[3]) == Support::Unknown
        && tool_support(router[4]) == Support::Supported && tool_support(router[5]) == Support::Unsupported,
        "Optional properties overrode the wrong model, training context became a deployment limit, or explicit capabilities were lost.");

    co_await service->refreshModels(id);
    const auto loaded_id = ModelId{id, router[0].id.model};
    records = co_await service->modelRecords(id);
    const auto loaded = std::ranges::find_if(records, [&](const ModelRecord &record) {
        return record.config.id == loaded_id;
    });
    expect(loaded != records.end() && loaded->discovered && loaded->discovered->contextTokens == 4096,
        "Refresh did not save model-specific properties.");
    const auto unloaded = std::ranges::find_if(records, [](const ModelRecord &record) {
        return record.config.id.model == QStringLiteral("sleeping");
    });
    expect(unloaded != records.end() && unloaded->discovered && unloaded->discovered->training_context_tokens == 131072
        && !unloaded->effective.contextTokens && tool_support(unloaded->effective) == Support::Unknown,
        "Refresh did not preserve the training context separately from runtime metadata.");
    auto loaded_config = loaded->config;
    loaded_config.overrides.context_budget = 3072;
    loaded_config.overrides.generation_features =
        std::vector<OperationDescriptor::FeatureSupport>{{Feature::ToolCalling, Support::Unsupported}};
    co_await service->configureModel(loaded_config);
    co_await service->refreshModels(id);
    records = co_await service->modelRecords(id);
    const auto updated = std::ranges::find_if(records, [&](const ModelRecord &record) {
        return record.config.id == loaded_id;
    });
    expect(updated != records.end() && updated->discovered && tool_support(*updated->discovered) == Support::Supported
        && updated->effective.context_budget == 3072 && tool_support(updated->effective) == Support::Unsupported,
        "Refresh replaced the model's explicit context budget or tool capability override.");

    const auto sleeping_id = ModelId{id, "sleeping"};
    response.replace(R"("id":"sleeping","owned_by":"llamacpp","context_length":131072,"status":{"value":"unloaded"})",
        R"("id":"sleeping","owned_by":"llamacpp","context_length":131072,"status":{"value":"loaded"})");
    properties.insert("/proxy/props?model=sleeping&autoload=false", R"json({
        "model_alias":"sleeping","n_ctx":4096,"modalities":{"audio":true}
    })json");
    const auto awakened = co_await service->refreshCapabilities(sleeping_id, StoragePolicy::MemoryOnly, true);
    expect(awakened && awakened->loadState == ModelDescriptor::LoadState::Loaded && awakened->contextTokens == 4096 &&
        property_requests.contains("/proxy/props?model=sleeping&autoload=false"),
        "After-use discovery missed the model loaded for private inference.");
    records = co_await service->modelRecords(id);
    const auto still_unloaded = std::ranges::find_if(records, [&](const auto &record) { return record.config.id == sleeping_id; });
    expect(still_unloaded != records.end() && still_unloaded->discovered &&
        still_unloaded->discovered->loadState == ModelDescriptor::LoadState::Unloaded,
        "An observation made during private use entered persistent discovery storage.");
    const auto ordinary = co_await service->refreshCapabilities(sleeping_id, StoragePolicy::Persistent, true);
    expect(ordinary && ordinary->loadState == ModelDescriptor::LoadState::Loaded && ordinary->contextTokens == 4096,
        "Ordinary use failed to refresh the now-loaded model independently.");

    const auto already_fresh = property_requests.size();
    co_await service->refreshCapabilities(loaded_id, StoragePolicy::Persistent);
    expect(property_requests.size() == already_fresh, "A fresh deployment was needlessly re-inspected.");
    co_await storage::database_task(path, "age discovery fixture", storage::Access::Write,
        [id, loaded_id](storage::Database &db) {
            db.write(R"sql(
                UPDATE model_discovery SET descriptor = json_set(descriptor, '$.data.metadata.listed_at', 1)
                WHERE provider_id = ? AND model_id = ?
            )sql", id.value.toString(QUuid::WithoutBraces), loaded_id.model);
        });
    properties.insert(router_target, R"json({
        "model_alias":"loaded/variant+A% &", "chat_template":"updated template",
        "modalities":{"vision":false}
    })json");
    auto pending = service->refreshCapabilities(loaded_id, StoragePolicy::Persistent);
    auto concurrent = service->refreshCapabilities(loaded_id, StoragePolicy::Persistent);
    const auto changed = co_await pending;
    const auto coalesced = co_await concurrent;
    expect(changed && changed->metadata.value("native_inputs").toObject()
        .value(QString::number(int(Modality::Image))).toObject().value("supported") == false &&
        coalesced && coalesced->metadata == changed->metadata && property_requests.size() == already_fresh + 4,
        "Stale capability observations survived a template refresh or concurrent refreshes did not coalesce.");
    expect(!changed->metadata.value("native_inputs").toObject().contains(QString::number(int(Modality::Audio))),
        "Template invalidation retained a provisional capability from the superseded template.");

    co_await storage::database_task(path, "create legacy descriptor fixture", storage::Access::Write,
        [id, loaded_id](storage::Database &db) {
            db.write(R"sql(
                UPDATE model_discovery SET descriptor = json_remove(descriptor, '$.data.metadata')
                WHERE provider_id = ? AND model_id = ?
            )sql", id.value.toString(QUuid::WithoutBraces), loaded_id.model);
        });
    const auto legacy = co_await load_inference_target(path, loaded_id, false);
    expect(legacy.model.discovered && legacy.model.discovered->metadata.isEmpty(),
        "A deployment saved before capability observations could no longer be loaded.");

    response = R"json({"data":[{"id":"single","owned_by":"llamacpp","meta":{"n_ctx":4096}}]})json";
    properties.insert("/proxy/props", R"json({"model_alias":"single","default_generation_settings":{"n_ctx":8192}})json");
    const auto single = co_await service->previewModels(draft, credential);
    expect(single.size() == 1 && single[0].contextTokens == 8192 && property_requests.back() == "/proxy/props",
        "Single-model llama.cpp discovery did not use unqualified model properties.");
    properties.remove("/proxy/props");
    const auto fallback = co_await service->previewModels(draft, credential);
    expect(fallback.size() == 1 && fallback[0].contextTokens == 4096,
        "An unavailable optional endpoint prevented listing metadata from being used.");

    const auto diagnostics = QByteArray::fromStdString(logs.str());
    expect(diagnostics.contains("querying GET /props for loaded/variant+A% &") &&
           diagnostics.contains("applied GET /props for loaded/variant+A% &, reported endpoint_props=false") &&
           diagnostics.contains("skipped GET /props for sleeping (load state=unloaded)") &&
           diagnostics.contains("ignored /props for wrong-alias") &&
           diagnostics.contains("GET /props unavailable for single, HTTP 404") &&
           diagnostics.contains("Saved refreshed model catalog"),
           "Discovery logs did not explain how model properties were handled.");
    expect(diagnostics.contains("Model discovery capabilities for provider ") &&
           diagnostics.contains(R"("tool_calling":"supported")") &&
           diagnostics.contains(R"("tool_calling":"unsupported")") &&
           diagnostics.contains(R"("tool_calling":"unknown")") &&
           diagnostics.contains(R"("context_tokens":4096)") &&
           diagnostics.contains(R"("training_context_tokens":131072)") &&
           !diagnostics.contains("fixture-key") && !diagnostics.contains("unlogged-template-canary"),
           "Discovery capability logs omitted relevant states or leaked credentials or a template.");

    co_await service->removeProvider(id);
    expect((co_await service->modelRecords(id)).empty(), "Provider deletion left active catalog records.");
}

QCoro::Task<int> check_catalog(QString path, const std::ostringstream &logs)
{
    try {
        expect(co_await storage::initialize_database(path), "Cannot initialize model catalog database.");
        IEventSource source;
        auto service = make_model_service(path, source);
        int notifications = 0;
        ProviderId changed;

        QObject::connect(&source, &IEventSource::eventReceived, &source, [&](const BackendEvent &event) {
            if (const auto *update = std::get_if<BackendEvent::ProvidersChanged>(&event.payload)) {
                ++notifications;
                changed = update->provider;
            }
        });

        const auto types = co_await service->providerTypes();
        expect(types.size() == 1 && types.front().key == QStringLiteral("openai-compatible") &&
                   types.front().supports_discovery, "Unexpected provider types.");
        const auto initial = co_await service->providers();
        expect(initial.size() == GLORIOSUS_TEST_EMBEDDED, "Unexpected built-in providers.");
        if (GLORIOSUS_TEST_EMBEDDED)
            expect(initial.front().type == QLatin1String(embedded_llama_type) &&
                (co_await service->modelRecords(initial.front().id)).empty(), "Expected an empty embedded provider.");
        expect((co_await service->models()).empty(), "An unconfigured provider populated the model picker.");

        ProviderConfig provider;
        provider.type = types.front().key;
        provider.name = QStringLiteral("LAN server");
        provider.endpoint = QUrl(QStringLiteral("http://192.168.10.2:8080"));
        provider.options.insert(QStringLiteral("chat_path"), QStringLiteral("/v1/chat/completions"));
        provider.defaults.streaming = false;

        ModelConfig model;
        model.manual = true;
        bool rejected = false;
        try {
            co_await service->addProviderWithModel(provider, {}, model);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        expect(rejected && notifications == 0 && (co_await service->providers()).size() == initial.size(),
               "An invalid first model did not roll back its provider.");

        model.id.model = QStringLiteral("Qwen/Example");
        model.overrides.name = QStringLiteral("Example");
        model.overrides.context_tokens = 32768;
        model.overrides.operations = std::vector<OperationDescriptor>{OperationDescriptor{}};
        model.defaults.seed = 18446744073709551615ULL;
        const auto id = co_await service->addProviderWithModel(provider, {}, model);
        expect(id.isValid() && notifications == 1 && changed == id, "Missing typed provider notification.");

        model.id = {id, QStringLiteral("qwen/example")};
        co_await service->addModel(model);
        service = make_model_service(path, source);
        auto configs = co_await service->providers();
        auto records = co_await service->modelRecords(id);
        const auto external = std::ranges::find(configs, id, &ProviderConfig::id);
        expect(configs.size() == initial.size() + 1 && external != configs.end() &&
                   external->defaults.streaming == false && records.size() == 2,
               "Provider settings or case-sensitive model IDs were not retained.");
        expect(records.front().effective.name == model.overrides.name &&
               records.front().effective.operations.size() == 1 &&
               records.front().config.defaults.seed == model.defaults.seed,
               "Model overrides or typed defaults were not retained.");

        external->enabled = false;
        co_await service->updateProvider(*external, {});
        expect((co_await service->models()).empty(), "Disabled provider populated the model picker.");

        ModelCatalog view{*service, source};
        QEventLoop snapshot;
        QObject::connect(&view, &ModelCatalog::busyChanged, &snapshot, [&] {
            if (!view.busy())
                snapshot.quit();
        });
        if (view.busy())
            snapshot.exec();
        expect(view.rowCount() == 2 && view.error().isEmpty(),
               "The Models page did not load the configured models.");
        expect(view.providers().size() == initial.size() + 1 &&
            !view.providerSettings(id.value.toString(QUuid::WithoutBraces)).value("enabled").toBool(),
               "The provider row did not report that the provider was disabled.");

        QObject toggle_observer;
        int resets = 0;
        int catalog_changes = 0;
        int changed_rows = 0;
        int changed_row = -1;
        int changed_switches = 0;
        const auto provider_id = id.value.toString(QUuid::WithoutBraces);
        QObject::connect(&view, &ModelCatalog::modelReset, &toggle_observer, [&] { ++resets; });
        QObject::connect(&view, &ModelCatalog::catalogChanged, &toggle_observer, [&] { ++catalog_changes; });
        QObject::connect(&view, &ModelCatalog::dataChanged, &toggle_observer,
            [&](const QModelIndex &first, const QModelIndex &last) {
                changed_rows += last.row() - first.row() + 1;
                changed_row = first.row();
            });
        QObject::connect(&view, &ModelCatalog::modelAvailabilityChanged, &toggle_observer,
            [&](const QString &provider, const QString &native_id) {
                if (provider == provider_id && native_id == model.id.model)
                    ++changed_switches;
            });
        view.setModelEnabled(provider_id, model.id.model, false);
        if (view.busy())
            snapshot.exec();
        expect(resets == 0 && catalog_changes == 0 && changed_rows == 1 && changed_row == 1 && changed_switches == 1 &&
               !view.modelEnabled(provider_id, model.id.model) &&
               view.modelEnabled(provider_id, QStringLiteral("Qwen/Example")) && view.error().isEmpty(),
               "Switching availability did not update only the targeted model row.");

        using Deployment = ProviderConfig::Deployment;
        const auto check_deployment = [&](const char *url, int selection, Deployment expected) {
            QString added;
            const auto connection = QObject::connect(&view, &ModelCatalog::providerAdded, &snapshot,
                [&](const QString &id) { added = id; });
            view.saveProvider({{"type", "openai-compatible"}, {"name", "Deployment fixture"},
                {"endpoint", QString::fromLatin1(url)}, {"enabled", true}, {"deployment", selection}});
            if (view.busy())
                snapshot.exec();
            QObject::disconnect(connection);
            expect(!added.isEmpty() && view.error().isEmpty() &&
                view.providerSettings(added).value("deployment").toInt() == int(expected),
                "The provider form saved an unexpected deployment.");
            const auto providers = view.providers();
            const auto row = std::ranges::find_if(providers, [&](const auto &entry) {
                return entry.toMap().value("id").toString() == added;
            });
            expect(row != providers.end() && row->toMap().value("enabled").toBool() &&
                row->toMap().value("deployment").toInt() == int(expected),
                "The provider row did not expose the saved deployment and availability.");
            if (selection != 0) {
                auto settings = view.providerSettings(added);
                settings.insert("endpoint", "https://8.8.8.8");
                view.saveProvider(std::move(settings));
                if (view.busy())
                    snapshot.exec();
                expect(view.error().isEmpty() && view.providerSettings(added).value("deployment").toInt() == selection,
                    "Editing the endpoint overwrote the saved deployment.");
            }
            view.removeProvider(added);
            if (view.busy())
                snapshot.exec();
        };
        check_deployment("http://127.0.0.1:8080", 0, Deployment::LocalServer);
        check_deployment("http://172.17.0.2:8080", 0, Deployment::LocalServer);
        check_deployment("http://192.168.122.5:8080", 0, Deployment::LocalServer);
        check_deployment("http://[fd00::2]:8080", 0, Deployment::LocalServer);
        check_deployment("http://[::ffff:192.168.1.5]:8080", 0, Deployment::LocalServer);
        check_deployment("http://localhost:8080", 0, Deployment::LocalServer);
        check_deployment("https://8.8.8.8", 0, Deployment::Cloud);
        check_deployment("https://192.0.2.1", 0, Deployment::RemoteServer);
        check_deployment("http://127.0.0.1:8080", int(Deployment::RemoteServer), Deployment::RemoteServer);
        co_await check_discovery(path, logs);
        co_return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        co_return 1;
    }
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QTemporaryDir directory;
    if (!directory.isValid())
        return 1;
    static std::ostringstream logs;
    logfault::LogManager::Instance().AddHandler(
        std::make_unique<logfault::StreamHandler>(logs, logfault::LogLevel::TRACE));
    return QCoro::waitFor(check_catalog(directory.filePath(QStringLiteral("catalog.sqlite3")), logs));
}
