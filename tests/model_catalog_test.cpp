#include "modelcatalog.h"
#include "models/model_service.h"
#include "storage/database.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>

namespace {

using namespace gloriosus;

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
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
        expect(types.size() == 1 && !types.front().supports_discovery, "Unexpected provider types.");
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
