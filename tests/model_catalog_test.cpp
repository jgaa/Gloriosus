#include "modelcatalog.h"
#include "models/model_service.h"
#include "storage/database.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>

#include <iostream>
#include <stdexcept>

namespace {

using namespace gloriosus;

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

QCoro::Task<void> check_discovery(QString path)
{
    QTcpServer server;
    expect(server.listen(QHostAddress::LocalHost), "Cannot start model listing fixture.");
    QByteArray response;
    bool correct_request = false;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        QObject::connect(socket, &QTcpSocket::readyRead, socket,
            [&, socket, request = QByteArray{}]() mutable {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n"))
                    return;
                correct_request = request.startsWith("GET /proxy/v1/models HTTP/1.1\r\n") &&
                    request.toLower().contains("\r\nauthorization: bearer fixture-key\r\n");
                if (response.isEmpty())
                    return;
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                              "Connection: close\r\nContent-Length: " + QByteArray::number(response.size()) +
                              "\r\n\r\n" + response);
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

    co_await service->removeProvider(id);
    expect((co_await service->modelRecords(id)).empty(), "Provider deletion left active catalog records.");
}

QCoro::Task<int> check_catalog(QString path)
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
        expect(types.size() == 1 && types.front().supports_discovery, "Unexpected provider types.");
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
        expect(rejected && notifications == 0 && (co_await service->providers()).empty(),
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
        expect(configs.size() == 1 && configs.front().defaults.streaming == false && records.size() == 2,
               "Provider settings or case-sensitive model IDs were not retained.");
        expect(records.front().effective.name == model.overrides.name &&
               records.front().effective.operations.size() == 1 &&
               records.front().config.defaults.seed == model.defaults.seed,
               "Model overrides or typed defaults were not retained.");

        configs.front().enabled = false;
        co_await service->updateProvider(configs.front(), {});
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
        co_await check_discovery(path);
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
    return QCoro::waitFor(check_catalog(directory.filePath(QStringLiteral("catalog.sqlite3"))));
}
