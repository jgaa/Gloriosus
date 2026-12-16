#include "modelhubmodel.h"

#include <gloriosus/ieventsource.h>

#include <QCoroTimer>
#include <QColor>
#include <QGuiApplication>
#include <QLocale>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QUrl>

#include <iostream>
#include <memory>
#include <stdexcept>

Q_IMPORT_QML_PLUGIN(GloriosusQmlPlugin)

namespace {

using namespace gloriosus;
using State = ModelDownloadStatus::State;

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

template<typename Predicate>
QCoro::Task<void> until(Predicate predicate, const char *description)
{
    for (int attempt = 0; attempt < 150 && !predicate(); ++attempt) {
        QTimer timer;
        timer.setSingleShot(true);
        timer.start(10);
        co_await qCoro(timer).waitForTimeout();
    }
    expect(predicate(), description);
}

QString key(const QUuid &id) { return id.toString(QUuid::WithoutBraces); }

ModelPackageLayout layout(quint64 size)
{
    return {"gguf", "example", "Q4", {{"weights.gguf", "weights", size}}};
}

class Fixture final : public IModelHub {
public:
    explicit Fixture(IEventSource &events, bool runtime = true) : events{events}, runtime{runtime} {}

    QCoro::Task<std::vector<ModelRepositoryInfo>> repositories() override
    {
        co_return std::vector<ModelRepositoryInfo>{{repo, "Fixture",
            {ModelSearchSort::Created, ModelSearchSort::Downloads}, {ModelSearchFilter::Name, ModelSearchFilter::Format},
            {ModelSearchFilter::Architecture, ModelSearchFilter::Alignment, ModelSearchFilter::Downloads,
             ModelSearchFilter::Operation, ModelSearchFilter::Modality}, {"gguf"}, {},
            {{ModelSearchSort::Downloads, "Weekly downloads"}}, "huggingface.co"}};
    }

    QCoro::Task<RepositoryModelPage> search(ModelRepositoryId repository, ModelSearchQuery query,
        std::stop_token stop) override
    {
        expect(repository == repo, "The selected repository was not passed to search");
        if (query.text == u"slow") {
            QTimer timer;
            timer.setSingleShot(true);
            timer.start(40);
            co_await qCoro(timer).waitForTimeout();
            search_cancelled = stop.stop_requested();
            co_return RepositoryModelPage{{model("stale")}};
        }
        last_query = query;
        if (query.text == u"paged") {
            if (query.cursor.isEmpty())
                co_return RepositoryModelPage{{model("one")}, "next"};
            if (query.cursor == u"next" && ++page_attempts == 1)
                throw std::runtime_error{"Offline"};
            if (query.cursor == u"next")
                co_return RepositoryModelPage{{}, "last"};
            co_return RepositoryModelPage{{model("one"), model("two")}};
        }
        if (query.text == u"size-batches") {
            co_return RepositoryModelPage{{model("large-a"), model("large-b"), model("large-c"),
                model("large-d"), model("large-e"), model("large-f"), model("one")}};
        }
        RepositoryModelPage result{{model("one"), model("two")}, {}, RepositoryModelPage::Coverage::RetrievedResults};
        co_return result;
    }

    QCoro::Task<RepositoryModelDetails> details(RepositoryModelId id, std::stop_token stop) override
    {
        ++detail_requests;
        if (id.entry == u"two" && slow_details) {
            QTimer timer;
            timer.setSingleShot(true);
            timer.start(40);
            co_await qCoro(timer).waitForTimeout();
            details_cancelled = stop.stop_requested();
        }
        const auto revision = QStringLiteral("immutable-revision");
        const auto item = model(id.entry);
        std::vector<ModelPackage> packages;
        if (id.entry == u"one") {
            packages = {{{id, revision, "unknown"}, "Unknown", layout(10)},
                        {{id, revision, "hybrid"}, "Hybrid", layout(20)},
                        {{id, revision, "gpu"}, "Full GPU", layout(30)},
                        {{id, revision, "too-large"}, "Too large", layout(40)}};
        } else {
            packages = {{{id, revision, "too-large"}, "Too large", layout(40)}};
        }
        co_return RepositoryModelDetails{item, std::move(packages), revision, {}};
    }

    QCoro::Task<std::vector<InstalledModelPackage>> installedPackages() override
    {
        co_return std::vector<InstalledModelPackage>{packages};
    }

    QCoro::Task<std::vector<ModelDownloadStatus>> downloads() override
    {
        co_return std::vector<ModelDownloadStatus>{jobs};
    }

    QCoro::Task<ModelDownloadId> enqueueDownload(ModelPackageId package) override
    {
        const auto id = ModelDownloadId{QUuid::createUuid()};
        jobs.insert(jobs.begin(), {id, std::move(package), State::Downloading, 10, 30});
        emit events.eventReceived(BackendEvent{BackendEvent::ModelDownloadChanged{id}});
        co_return id;
    }

    QCoro::Task<void> pauseDownload(ModelDownloadId job) override { change(job, State::Paused); co_return; }
    QCoro::Task<void> resumeDownload(ModelDownloadId job) override { change(job, State::Downloading); co_return; }
    QCoro::Task<void> deleteDownload(InstalledPackageId id) override
    {
        std::erase_if(packages, [id](const auto &row) { return row.id == id; });
        std::erase_if(jobs, [id](const auto &row) { return row.installed == id; });
        co_return;
    }
    QCoro::Task<void> cancelDownload(ModelDownloadId job) override { change(job, State::Cancelled); co_return; }

    QCoro::Task<std::vector<ModelFitRuntime>> fitRuntimes() override
    {
        std::vector<ModelFitRuntime> runtimes;
        if (runtime) {
            runtimes.push_back({"fixture", "Fixture fit", {{"gpu", "Fixture GPU", false}},
                {{"context", "Total context", {}, {{"type", "integer"}, {"minimum", 1}, {"maximum", 65536}},
                  {}, {}, Support::Supported}}});
            runtimes.back().discovery_purposes = {{"fixture-purpose", "Local generation", {QStringLiteral("gguf")}}};
            runtimes.back().ram_bytes = 92ULL * 1024 * 1024 * 1024;
            runtimes.back().default_ram_budget_bytes = 90ULL * 1024 * 1024 * 1024;
        }
        co_return runtimes;
    }

    QCoro::Task<ModelFitEstimate> estimateFit(std::variant<ModelPackageId, InstalledPackageId> target,
        ModelFitRequest request, std::stop_token) override
    {
        ++fit_requests;
        ModelFitEstimate fit;
        fit.compatibility = Support::Supported;
        fit.workload = request.workload;
        const auto *remote = std::get_if<ModelPackageId>(&target);
        if (remote && remote->variant == u"gpu") {
            const bool long_context = request.workload.value("context").toInt() > 4096;
            fit.vram = {long_context ? ModelFitStatus::Exceeds : ModelFitStatus::Fits, 200, 300};
            fit.gpu_host_ram = ModelMemoryFit{ModelFitStatus::Fits, 50, 300};
        }
        if (remote && remote->variant == u"hybrid") {
            fit.hybrid = ModelFitEstimate::Hybrid{{ModelFitStatus::Fits, 50, 300},
                {ModelFitStatus::Fits, 100, 200}, "mixed", {}, 4, false};
        }
        if (remote && remote->variant == u"too-large")
            fit.out_of_scope = true;
        co_return fit;
    }

    void change(ModelDownloadId id, State state)
    {
        const auto it = std::ranges::find(jobs, id, &ModelDownloadStatus::id);
        expect(it != jobs.end(), "Unknown fixture job");
        it->state = state;
        emit events.eventReceived(BackendEvent{BackendEvent::ModelDownloadChanged{id}});
    }

    RepositoryModel model(QString entry) const
    {
        RepositoryModel result{.id = {repo, entry}, .name = entry, .publisher = "Fixture publisher"};
        result.total_parameters = 9'000'000'000ULL;
        if (entry == "one")
            result.web_page = QUrl{"https://huggingface.co/one"};
        return result;
    }

    const ModelRepositoryId repo{QUuid::createUuid()};
    const InstalledPackageId installed{QUuid::createUuid()};
    IEventSource &events;
    bool runtime;
    bool slow_details = true, search_cancelled = false, details_cancelled = false;
    int fit_requests = 0;
    int detail_requests = 0;
    int page_attempts = 0;
    ModelSearchQuery last_query;
    std::vector<InstalledModelPackage> packages{{installed, "Verified external package",
        InstalledModelPackage::Origin::ExternalFile, {}, layout(30), true}};
    std::vector<ModelDownloadStatus> jobs;
};

QCoro::Task<void> desktop()
{
    IEventSource events;
    Fixture service{events};
    QList<QUrl> launches;
    ModelHubModel model{service, events, [&](const QUrl &url) {
        launches.append(url);
        return false;
    }};
    QTemporaryDir profile;
    expect(profile.isValid(), "Could not create a temporary settings profile");
    QQmlEngine engine;
    QQmlComponent component{&engine};
    component.loadFromModule("Gloriosus", "SettingsPane");
    co_await until([&] { return !component.isLoading(); }, "Hub QML module did not load");
    if (component.isError())
        throw std::runtime_error(component.errorString().toStdString());

    QQuickWindow window;
    window.resize(950, 720);
    auto settings = std::unique_ptr<QQuickItem>{qobject_cast<QQuickItem *>(component.createWithInitialProperties({
        {"preferencesUrl", QUrl::fromLocalFile(profile.filePath("preferences.ini"))},
        {"modelHub", QVariant::fromValue(&model)}, {"section", QStringLiteral("models")},
        {"uiScale", 1.0}, {"defaultInternalLevel", QStringLiteral("info")}, {"scales", QVariantList{100, 150}},
        {"scaleIndex", 0}, {"sidebarCollapsed", false}, {"themeId", QStringLiteral("Coffee")},
        {"colorMode", 1}, {"width", 950}, {"height", 720}
    }))};
    expect(bool(settings), "The Settings pane could not be created");
    settings->setParentItem(window.contentItem());
    window.show();
    auto *models = settings->findChild<QQuickItem *>("settings-models");
    auto *hub = settings->findChild<QQuickItem *>("settings-hub");
    auto *assistants = settings->findChild<QQuickItem *>("settings-assistants");
    auto *item = settings->findChild<QQuickItem *>("pane-hub");
    expect(models && hub && assistants && hub->property("label").toString() == "Models Hub",
        "Models Hub is missing from the Settings navigator");
    co_await until([&] { return models->y() < hub->y() && hub->y() < assistants->y(); },
        "Models Hub must follow Models in the Settings navigator");
    expect(item && !item->isVisible(), "Models Hub must have its own Settings page");
    expect(QMetaObject::invokeMethod(hub, "clicked"), "Could not select Models Hub");
    expect(item->isVisible() && settings->property("section").toString() == "hub",
        "Selecting Models Hub did not show the Hub pane");
    co_await until([&] { return model.rowCount() == 2; }, "Listing candidates should appear before any fit verification");
    expect(service.detail_requests == 0 && service.fit_requests == 0,
        "Browsing fetched per-model metadata or requested detailed fit");
    expect(model.data(model.index(0), model.roleNames().key("rowCard")).toMap().value("quickFit").toString().contains("likely fits"),
        "The 9B listing should show a likely RAM fit with a 90 GiB budget");

    expect(service.last_query.purpose == "fixture-purpose" && service.last_query.format.isEmpty(),
        "Initial search did not use the integration scope.");
    const auto defaults = service.last_query.capabilities;
    expect(defaults.size() == 2 && defaults.front().input == Modality::Text && !defaults.front().output &&
        defaults.back().output == Modality::Text && !defaults.back().input &&
        std::ranges::all_of(defaults, [](const auto &rule) {
            return rule.any_operation && !rule.input_alone && rule.match == ModelFilterMatch::Require;
        }), "Initial search must require text input and text output independently");
    model.select("one");
    model.openBrowser("two");
    expect(launches.isEmpty(), "Selection or a missing page launched the browser");
    model.openBrowser("one");
    expect(launches == QList<QUrl>{QUrl{"https://huggingface.co/one"}} && !model.error().isEmpty() &&
        model.selectedKey() == "one", "Browser failure lost the selection or was not reported");
    model.select("");
    model.search({{"rules", QVariantMap{}}});
    expect(service.last_query.capabilities.empty() && service.last_query.format.isEmpty() &&
        service.last_query.purpose == "fixture-purpose",
        "Clearing the filters restored a default rule");
    const auto sorts = model.searchOptions().value("sorts").toList();
    expect(sorts.size() == 2 && sorts.back().toMap().value("label") == "Weekly downloads",
        "Unsupported sort leaked into the UI or the sort lost its provider meaning");
    model.search({{"text", "slow"}});
    model.search({{"sort", int(ModelSearchSort::Likes)}, {"downloads", "100"}, {"architecture", 1},
        {"uncensored", 1}, {"abliterated", 2}, {"operation", int(Operation::Generate)}, {"output", int(Modality::Image)}});
    co_await until([&] { return service.search_cancelled; }, "Superseded search was not cancelled");
    co_await until([&] { return model.rowCount() == 2; }, "Listing results were not restored after filtering");
    expect(!service.last_query.capabilities.empty() && service.last_query.sort == ModelSearchSort::Created &&
        service.last_query.minimum_downloads == 100 && service.last_query.architecture == ModelArchitecture::MixtureOfExperts &&
        service.last_query.uncensored == ModelFilterMatch::Require && service.last_query.abliterated == ModelFilterMatch::Exclude &&
        service.last_query.capabilities.front().output == Modality::Image &&
        model.searchStatus().value("partial").toBool(), "Filters, coverage or sort fallback were lost");

    model.setShowUnsuitable(true);
    model.select("two");
    model.select("one");
    model.setShowUnsuitable(false);
    co_await until([&] { return service.details_cancelled; }, "Superseded detail was not cancelled");
    expect(model.detail().value("title") == "one" && model.variants().size() == 4 &&
        !model.detail().value("possible").toBool() && service.fit_requests == 0,
        "Opening a manifest should show unverified variants without detailed fit requests");
    model.selectVariant("gpu");
    model.verifyFit();
    co_await until([&] { return model.recommendedVariant() == "gpu"; }, "Verification did not confirm the selected GPU variant");
    expect(service.fit_requests == 1 && model.detail().value("possible").toBool(),
        "Verification should inspect only the selected variant and enable its download");
    model.selectVariant("too-large");
    model.verifyFit();
    co_await until([&] { return model.detail().value("checkedFit").toBool(); }, "Oversized variant verification did not finish");
    model.selectVariant("gpu");
    expect(model.variants().size() == 3, "The confirmed oversized variant was not hidden");
    model.setShowUnsuitable(true);
    expect(model.variants().size() == 4, "Unsuitable override failed");
    model.setShowUnsuitable(false);
    model.setDevice("gpu");
    model.setWorkload("context", "8192");
    expect(model.recommendedVariant().isEmpty() && service.fit_requests == 2,
        "Changing workload should invalidate verification without reading GGUF data");
    model.selectVariant("gpu");
    model.verifyFit();
    co_await until([&] { return model.detail().value("checkedFit").toBool(); }, "GPU recheck did not finish");
    model.selectVariant("hybrid");
    model.verifyFit();
    co_await until([&] { return model.recommendedVariant() == "hybrid"; }, "Hybrid fit was not verified");
    model.setShowUnsuitable(true);
    model.selectVariant("unknown");
    model.verifyFit();
    co_await until([&] { return model.detail().value("checkedFit").toBool(); }, "Unknown fit check did not finish");
    expect(model.selectedVariant() == "unknown" &&
        model.detail().value("fit").toMap().value("plan") == "Fit unknown", "Unknown fit should remain selectable");

    const auto before = model.detail().value("fit");
    const auto requests = service.fit_requests;
    emit events.eventReceived(BackendEvent{BackendEvent::ModelsChanged{}});
    emit events.eventReceived(BackendEvent{BackendEvent::ModelAvailabilityChanged{{}, true}});
    settings->setWidth(550);
    settings->setProperty("uiScale", 1.5);
    expect(QQmlProperty::write(item, "palette.window", QColor(Qt::black), &engine) &&
        QQmlProperty::write(item, "palette.windowText", QColor(Qt::white), &engine), "Could not apply the dark palette");
    QCoreApplication::processEvents();
    expect(item->property("compact").toBool() && model.selectedKey() == "one" && model.selectedVariant() == "unknown" &&
        model.detail().value("fit") == before && service.fit_requests == requests,
        "Theme, scale or model events changed the selection or fit");
    model.selectVariant("hybrid");
    model.install("one", "immutable-revision", "hybrid");
    co_await until([&] { return model.detail().value("state") == "Downloading"; }, "Install did not create a visible job");
    expect(service.jobs.front().package.variant == "hybrid" && model.detail().value("remaining").isValid(),
        "Install did not preserve the explicitly chosen variant or show remaining bytes");
    expect(QMetaObject::invokeMethod(models, "clicked") && !item->isVisible() &&
        service.jobs.front().state == State::Downloading, "Leaving Models Hub interrupted the transfer");
    expect(QMetaObject::invokeMethod(hub, "clicked") && item->isVisible(), "Could not return to Models Hub");
    model.controlDownload("pause");
    co_await until([&] { return model.detail().value("state") == "Paused"; }, "Pause was not reflected in the snapshot");
    settings->setVisible(false);
    Fixture restarted{events, false};
    restarted.jobs = service.jobs;
    ModelHubModel after_restart{restarted, events};
    after_restart.setActive(true);
    expect(after_restart.rowCount() == 0 && after_restart.runtimes().isEmpty() &&
        after_restart.purpose().isEmpty(), "Discover must explain an empty integration scope.");
    expect(!after_restart.sizeRangeError("2", "1").isEmpty() && after_restart.sizeRangeError("", "1").isEmpty(),
        "Size filter accepted reversed bounds or rejected an optional limit.");

    Fixture paged_service{events};
    ModelHubModel paged{paged_service, events};
    paged.setActive(true);
    paged.setShowUnsuitable(true);
    paged.search({{"text", "paged"}});
    expect(paged.canFetchMore() && !paged.canFetchMore(paged.index(0)),
        "Only the root of a paged result should offer more rows");
    paged.preview("one", true);
    co_await until([&] { return !paged.searchStatus().value("error").toString().isEmpty(); },
        "Reaching the last card did not request another page");
    expect(!paged.canFetchMore() && paged.rowCount() == 1 && paged_service.page_attempts == 1,
        "An offline continuation should keep existing results and wait for Retry");
    paged.retrySearch();
    co_await until([&] { return paged.rowCount() == 2; }, "An empty page stopped automatic pagination");
    expect(!paged.canFetchMore() && paged_service.last_query.cursor == "last" && paged_service.page_attempts == 2,
        "Retry lost the continuation or pagination did not stop at the last page");
    co_await paged.shutdown();

    Fixture batch_service{events};
    ModelHubModel batch{batch_service, events};
    batch.setActive(true);
    batch.search({{"text", "size-batches"}, {"maxSize", QLocale().toString(3e-8, 'f', 8)}});
    co_await until([&] {
        const auto status = batch.searchStatus();
        return !status.value("busy").toBool() && status.value("checked").toInt() == 4;
    }, "The size filter did not stop after its first batch");
    expect(batch.rowCount() == 0 && batch.searchStatus().value("more").toBool(),
        "Unchecked candidates should be available even without a repository continuation");
    batch.loadMore();
    co_await until([&] { return batch.rowCount() == 1 && !batch.searchStatus().value("busy").toBool(); },
        "Load more did not find the suitable candidate in the retrieved results");
    expect(!batch.searchStatus().value("more").toBool() && batch_service.fit_requests == 0,
        "Size filtering should use only manifests and stop once results are exhausted");
    co_await batch.shutdown();

    after_restart.setTab(ModelHubModel::Installed);
    co_await until([&] { return after_restart.rowCount() == 1; }, "No installed inventory without a fit runtime");
    after_restart.select(key(restarted.installed.value));
    expect(after_restart.detail().value("title") == "Verified external package", "Installed detail is missing");
    after_restart.setTab(ModelHubModel::Downloads);
    after_restart.select(key(restarted.jobs.front().id.value));
    expect(after_restart.detail().value("state") == "Paused", "Restart did not display the persisted paused state");
    restarted.change(restarted.jobs.front().id, State::Failed);
    co_await until([&] { return after_restart.detail().value("retry").toBool(); }, "Failed download has no retry action");
    after_restart.controlDownload("resume");
    co_await until([&] { return after_restart.detail().value("transferring").toBool(); }, "Retry did not resume the job");
    after_restart.controlDownload("cancel");
    co_await until([&] { return after_restart.detail().value("state") == "Cancelled"; }, "Abort did not cancel the job");
    const auto deleteKey = [&](int row) {
        const auto role = after_restart.roleNames().key("rowCard");
        return after_restart.data(after_restart.index(row), role).toMap().value("deleteKey").toString();
    };
    expect(deleteKey(0).isEmpty(), "Cancelled download offered file deletion");
    const InstalledPackageId managed{QUuid::createUuid()};
    restarted.jobs.front().installed = managed;
    restarted.packages.push_back({managed, "Managed package", InstalledModelPackage::Origin::ManagedDownload,
        restarted.jobs.front().package, layout(30), true});
    restarted.change(restarted.jobs.front().id, State::Installed);
    emit restarted.events.eventReceived(BackendEvent{BackendEvent::InstalledPackagesChanged{managed}});
    co_await until([&] { return deleteKey(0) == key(managed.value); }, "Completed download has no delete action");
    after_restart.setTab(ModelHubModel::Installed);
    co_await until([&] { return after_restart.rowCount() == 2; }, "Missing managed installation");
    expect(deleteKey(0).isEmpty() && deleteKey(1) == key(managed.value), "Wrong installed delete target");
    after_restart.deleteDownload(deleteKey(1));
    co_await until([&] { return after_restart.rowCount() == 1; }, "Deleted package remained installed");
    after_restart.setTab(ModelHubModel::Downloads);
    co_await until([&] { return after_restart.rowCount() == 0; }, "Deleted package remained in downloads");
    co_await after_restart.shutdown();
    co_await model.shutdown();
}

} // namespace

int main(int argc, char **argv)
{
    QQuickStyle::setStyle("Fusion");
    QGuiApplication app(argc, argv);
    try {
        QCoro::waitFor(desktop());
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
