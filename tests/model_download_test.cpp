#include "models/package_store.h"
#include "models/package_transfer.h"
#include "storage/database.h"
#include "storage/database_task.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/pinnedmodels.h>

#include <QCoroTimer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QMap>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>
#include <utility>

namespace {

using namespace gloriosus;
using namespace std::chrono_literals;
using State = ModelDownloadStatus::State;
using Policy = IModelRepository::DownloadPolicy;

void require(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

template<class Predicate>
QCoro::Task<void> until(Predicate predicate)
{
    for (int attempts = 0; attempts < 400; ++attempts) {
        if (predicate())
            co_return;
        co_await QCoro::sleepFor(10ms);
    }
    throw std::runtime_error{"Timed out waiting for the download fixture."};
}

struct FileServer {
    enum class Mode { Complete, Hold, IgnoreRange, ChangeEtag };
    struct File {
        QByteArray contents;
        QByteArray etag = "\"v1\"";
        Mode mode = Mode::Complete;
    };
    struct Request {
        QString path;
        QByteArray range;
        QByteArray if_range;
        QByteArray authorization;
    };
    QTcpServer server;
    QMap<QString, File> files;
    std::vector<Request> requests;
    QUrl redirect;

    FileServer()
    {
        require(server.listen(QHostAddress::LocalHost), "Cannot start model artifact fixture.");
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (auto *socket = server.nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, request = QByteArray{}]() mutable {
                    request += socket->readAll();
                    if (request.contains("\r\n\r\n"))
                        respond(*socket, std::exchange(request, {}));
                });
            }
        });
    }

    QUrl address(const QString &path) const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()) + path);
    }

    void respond(QTcpSocket &socket, const QByteArray &request)
    {
        const auto first_line = request.left(request.indexOf("\r\n")).split(' ');
        if (first_line.size() < 3)
            return;
        Request entry;
        entry.path = QString::fromLatin1(first_line[1]);
        for (auto line : request.split('\n')) {
            const auto field = line.left(line.indexOf(':')).toLower();
            line = line.mid(line.indexOf(':') + 1).trimmed();
            if (field == "range")
                entry.range = line;
            else if (field == "if-range")
                entry.if_range = line;
            else if (field == "authorization")
                entry.authorization = line;
        }
        requests.push_back(entry);
        if (!redirect.isEmpty()) {
            socket.write("HTTP/1.1 302 Found\r\nLocation: " + redirect.toEncoded() +
                "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            socket.disconnectFromHost();
            return;
        }
        const auto file = files.value(entry.path);
        const auto range = entry.range.startsWith("bytes=") && file.mode != Mode::IgnoreRange;
        const auto offset = range ? entry.range.mid(6).chopped(1).toInt() : 0;
        const auto body = file.contents.mid(offset);
        auto headers = QByteArray(range ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n");
        headers += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        headers += "ETag: " + (file.mode == Mode::ChangeEtag ? QByteArray("\"v2\"") : file.etag) + "\r\n";
        if (range)
            headers += "Content-Range: bytes " + QByteArray::number(offset) + '-' +
                QByteArray::number(file.contents.size() - 1) + '/' + QByteArray::number(file.contents.size()) + "\r\n";
        socket.write(headers + "Connection: close\r\n\r\n" + (file.mode == Mode::Hold ? body.first(3) : body));
        if (file.mode != Mode::Hold)
            socket.disconnectFromHost();
    }
};

const ModelRepositoryId fixture_id{QUuid{"14dc1312-523b-43ea-a49d-a9aa849cc150"}};
const QByteArray weights{"model weights from an offline server"};
const QByteArray config{"fixture configuration"};

Policy allow_fixture()
{
    return [](const QUrl &initial, const QUrl &target) -> std::optional<QByteArray> {
        if (initial.host() == u"127.0.0.1" && initial == target)
            return QByteArray("Bearer fixture-token");
        return std::nullopt;
    };
}

struct Repository final : IModelRepository {
    FileServer &server;
    QByteArray expected = weights;
    std::optional<QString> alternate_member;
    bool resolve_allowed = true;
    int resolved = 0;

    explicit Repository(FileServer &fixture) : server{fixture} {}
    ModelRepositoryInfo info() const override { return {fixture_id, QStringLiteral("Local fixture"), {}, {}, {}}; }
    QCoro::Task<RepositoryModelPage> search(ModelSearchQuery, std::stop_token) override
    {
        co_return RepositoryModelPage{};
    }
    QCoro::Task<RepositoryModelDetails> details(RepositoryModelId, std::stop_token) override
    {
        co_return RepositoryModelDetails{};
    }
    DownloadPolicy downloadPolicy() const override { return allow_fixture(); }

    QCoro::Task<ModelDownloadManifest> resolveDownload(ModelPackageId id, std::stop_token) override
    {
        ++resolved;
        require(resolve_allowed, "Reconciliation contacted the repository.");
        ModelPackageLayout layout{QStringLiteral("fixture-format"), {}, {},
            {{alternate_member.value_or(QStringLiteral("shards/weights")), QStringLiteral("weights"),
                quint64(expected.size())}, {QStringLiteral("config"), QStringLiteral("config"), quint64(config.size())}}};
        ModelDownloadManifest manifest{{id, QStringLiteral("Fixture"), std::move(layout)}, {}};
        manifest.sources.push_back({server.address(QStringLiteral("/weights")),
            QCryptographicHash::hash(expected, QCryptographicHash::Sha256)});
        manifest.sources.push_back({server.address(QStringLiteral("/config")), {}});
        co_return manifest;
    }
};

struct Profile {
    QTemporaryDir directory;
    QString database = directory.filePath(QStringLiteral("profile.sqlite"));
    IEventSource events;

    std::unique_ptr<IModelHub> open(FileServer &server, Repository *&adapter)
    {
        std::vector<std::unique_ptr<IModelRepository>> sources;
        auto fixture = std::make_unique<Repository>(server);
        adapter = fixture.get();
        sources.push_back(std::move(fixture));
        return make_model_hub(database, std::move(sources), &events);
    }

    QString partial(ModelDownloadId job) const
    {
        return directory.filePath(QStringLiteral("model-packages/staging/") +
            job.value.toString(QUuid::WithoutBraces) + "/parts/0");
    }
};

const ModelPackageId variant{{fixture_id, QStringLiteral("fixture/model")}, QStringLiteral("pinned"),
    QStringLiteral("variant")};

QCoro::Task<ModelDownloadStatus> wait_state(IModelHub &hub, ModelDownloadId job, State expected)
{
    for (int i = 0; i < 400; ++i) {
        const auto jobs = co_await hub.downloads();
        const auto found = std::ranges::find(jobs, job, &ModelDownloadStatus::id);
        if (found != jobs.end() && found->state == expected)
            co_return *found;
        co_await QCoro::sleepFor(10ms);
    }
    throw std::runtime_error{"Model job did not reach its expected state."};
}

QCoro::Task<void> restart_case(FileServer::Mode mode, bool metadata_changed)
{
    Profile profile;
    require(co_await storage::initialize_database(profile.database), "Cannot initialize download fixture database.");
    int publications = 0;
    QObject observer;
    QObject::connect(&profile.events, &IEventSource::eventReceived, &observer, [&](const BackendEvent &event) {
        publications += std::holds_alternative<BackendEvent::InstalledPackagesChanged>(event.payload);
    });
    FileServer server;
    server.files.insert("/weights", {weights, "\"v1\"", FileServer::Mode::Hold});
    server.files.insert("/config", {config, "\"v1\"", FileServer::Mode::Hold});
    Repository *adapter = nullptr;
    auto hub = profile.open(server, adapter);
    auto first = hub->enqueueDownload(variant);
    auto second = hub->enqueueDownload(variant);
    const auto job = co_await first;
    require((co_await second) == job, "Concurrent acquisitions created two jobs.");
    co_await until([&] { return QFileInfo(profile.partial(job)).size() == 3; });
    require(adapter->resolved == 1, "The coalesced job resolved the package more than once.");
    co_await hub->shutdownDownloads();
    hub.reset();

    hub = profile.open(server, adapter);
    auto &file = server.files[QStringLiteral("/weights")];
    file.mode = mode;
    if (metadata_changed) {
        file.contents = QByteArray("new metadata and new artifact");
        adapter->expected = file.contents;
    }
    co_await hub->restoreDownloads();
    co_await until([&] { return !server.requests.empty() && server.requests.back().path == u"/config"; });
    require((co_await hub->installedPackages()).empty(), "An incomplete multi-file package became visible.");
    const auto expected_range = metadata_changed ? QByteArray{} : QByteArray("bytes=3-");
    require(server.requests.size() >= 3 && server.requests[1].range == expected_range,
        "Resume did not respect the checkpoint and resolved metadata.");
    if (!metadata_changed)
        require(server.requests[1].if_range == "\"v1\"", "Resume did not pin the original ETag.");
    if (mode == FileServer::Mode::IgnoreRange || mode == FileServer::Mode::ChangeEtag)
        require(server.requests[2].path == u"/weights" && server.requests[2].range.isEmpty(),
            "Invalid resume response did not trigger a full transfer.");
    require(server.requests.front().authorization == "Bearer fixture-token", "Authorized header was not used.");
    co_await hub->pauseDownload(job);
    co_await wait_state(*hub, job, State::Paused);
    server.files[QStringLiteral("/config")].mode = FileServer::Mode::Complete;
    co_await hub->resumeDownload(job);
    const auto done = co_await wait_state(*hub, job, State::Installed);
    const auto installed = co_await hub->installedPackages();
    require(publications == 1, "The profile did not publish exactly one inventory invalidation.");
    require(done.installed && done.missing_checksums && installed.size() == 1 &&
        installed[0].id == *done.installed && installed[0].available && installed[0].layout.files.size() == 2 &&
        installed[0].layout.files[0].relative_path == u"shards/weights" &&
        installed[0].layout.files[1].relative_path == u"config", "Publication lost a component or checksum status.");
    const auto folder = profile.directory.filePath("model-packages/installed/" + job.value.toString(QUuid::WithoutBraces));
    QFile unrelated(folder + "/keep.txt");
    require(unrelated.open(QIODevice::WriteOnly), "Could not create unrelated file.");
    unrelated.close();
    co_await hub->deleteDownload(*done.installed);
    require(!QFileInfo::exists(folder + "/shards/weights") && !QFileInfo::exists(folder + "/config") &&
        unrelated.exists(), "Deletion did not respect package ownership.");
    require((co_await hub->installedPackages()).empty() && (co_await hub->downloads()).empty(),
        "Deleted download remained in the inventory or journal.");
}

QCoro::Task<void> error_cases()
{
    Profile profile;
    require(co_await storage::initialize_database(profile.database), "Cannot initialize error fixture database.");
    FileServer server;
    server.files.insert("/weights", {QByteArray(weights.size(), 'x')});
    server.files.insert("/config", {config});
    Repository *adapter = nullptr;
    auto hub = profile.open(server, adapter);
    const auto job = co_await hub->enqueueDownload(variant);
    co_await wait_state(*hub, job, State::Failed);
    require(!QFileInfo::exists(profile.partial(job)) && (co_await hub->installedPackages()).empty(),
        "A checksum failure exposed or retained the damaged component.");
    adapter->alternate_member = QStringLiteral("../escape");
    const auto requests = server.requests.size();
    co_await hub->resumeDownload(job);
    co_await wait_state(*hub, job, State::Failed);
    require(server.requests.size() == requests, "An escaping member was sent to the transfer worker.");
    adapter->alternate_member = QStringLiteral("config");
    co_await hub->resumeDownload(job);
    co_await wait_state(*hub, job, State::Failed);
    require(server.requests.size() == requests, "Duplicate destinations were accepted.");
    adapter->alternate_member.reset();
    server.files[QStringLiteral("/weights")] = {weights, "\"v1\"", FileServer::Mode::Hold};
    co_await hub->resumeDownload(job);
    co_await until([&] { return QFileInfo(profile.partial(job)).size() == 3; });
    co_await hub->cancelDownload(job);
    co_await wait_state(*hub, job, State::Cancelled);
    co_await until([&] { return !QFileInfo::exists(profile.partial(job)); });
    require((co_await hub->installedPackages()).empty(), "Cancellation published an incomplete package.");
}

QCoro::Task<void> reconciliation()
{
    Profile profile;
    require(co_await storage::initialize_database(profile.database), "Cannot initialize recovery fixture database.");
    FileServer server;
    server.files.insert("/weights", {weights});
    server.files.insert("/config", {config});
    Repository source(server);
    const ModelDownloadId job{QUuid::createUuid()};
    const packages::Store store(profile.database);
    const packages::TransferPaths paths{store.root(), QFileInfo(profile.directory.path()).canonicalFilePath(), job, {}};
    auto manifest = co_await source.resolveDownload(variant, {});
    const auto verified = co_await packages::stagePackage(paths, std::move(manifest), allow_fixture(),
        [](State, quint64, std::optional<quint64>) {}, {});
    packages::promotePackage(paths, verified);
    require((co_await store.installedPackages()).empty(), "Promotion prematurely published the package.");
    co_await storage::database_task(profile.database, "seed interrupted installation", storage::Access::Write,
        [job](storage::Database &db) {
            db.write(R"sql(
                INSERT INTO model_download_job(id, repository, entry, revision, variant, state, commit_started)
                VALUES (?, ?, ?, ?, ?, 4, 1)
            )sql", job.value.toString(QUuid::WithoutBraces), fixture_id.value.toString(QUuid::WithoutBraces),
                variant.model.entry, variant.revision, variant.variant);
        });
    Repository *adapter = nullptr;
    auto hub = profile.open(server, adapter);
    adapter->resolve_allowed = false;
    const auto done = co_await wait_state(*hub, job, State::Installed);
    require(done.installed && adapter->resolved == 0, "Restart did not publish the already promoted package offline.");
}

QCoro::Task<void> redirect_policy()
{
    Profile profile;
    FileServer origin;
    FileServer destination;
    destination.files.insert("/artifact", {weights});
    origin.redirect = destination.address(QStringLiteral("/artifact"));
    const auto source = origin.address(QStringLiteral("/download"));
    ModelDownloadManifest manifest{{variant, QStringLiteral("Fixture"), {QStringLiteral("fixture-format"), {}, {},
        {{QStringLiteral("weights"), QStringLiteral("weights"), quint64(weights.size())}}}},
        {{source, QCryptographicHash::hash(weights, QCryptographicHash::Sha256)}}};
    const packages::Store store(profile.database);
    const packages::TransferPaths paths{store.root(), QFileInfo(profile.directory.path()).canonicalFilePath(),
        {QUuid::createUuid()}, {}};
    const auto progress = [](State, quint64, std::optional<quint64>) {};
    bool blocked = false;
    try {
        co_await packages::stagePackage(paths, manifest, allow_fixture(), progress, {});
    } catch (const packages::TransferError &) {
        blocked = true;
    }
    require(blocked && destination.requests.empty(), "The worker followed an unauthorized redirect.");
    const auto policy = [source, target = origin.redirect](const QUrl &, const QUrl &url)
        -> std::optional<QByteArray> {
        if (url == source || url == target)
            return QByteArray("Bearer fixture-token");
        return std::nullopt;
    };
    co_await packages::stagePackage(paths, std::move(manifest), policy, progress, {});
    require(destination.requests.size() == 1 && destination.requests[0].authorization.isEmpty(),
        "Origin credentials were forwarded to an artifact redirect.");
}

QCoro::Task<void> specialist_adoption()
{
    Profile profile;
    require(co_await storage::initialize_database(profile.database), "Cannot initialize specialist fixture database.");
    const auto whisper = whisperPackage(WhisperModel::Small);
    const auto cleanup = cleanupPackage(QStringLiteral("preset/s1-mini"));
    const packages::Store store(profile.database);
    for (const auto &id : {whisper, cleanup}) {
        auto pin = packages::pinnedTransfer(id);
        require(pin && pin->manifest.package.id == id && pin->manifest.sources[0].sha256.size() == 32 &&
            pin->manifest.sources[0].url.path().contains(id.revision), "Built-in package lost immutable provenance.");
        auto &file = pin->manifest.package.layout.files.front();
        require(file.bytes && *file.bytes > 0, "The built-in package lost its size pin.");
        // Exercise the same install path with a small local artifact in place
        // of the production weights. Adoption must never contact transport.
        file.bytes = quint64(weights.size());
        pin->manifest.sources[0].sha256 = QCryptographicHash::hash(weights, QCryptographicHash::Sha256);
        require(QDir(profile.directory.path()).mkdir(pin->folder), "Cannot create specialist files fixture.");
        QFile installed(profile.directory.filePath(pin->folder + u'/' + file.relative_path));
        require(installed.open(QIODevice::WriteOnly) && installed.write(weights) == weights.size(),
            "Cannot write specialist file fixture.");
        installed.close();
        const packages::TransferPaths paths{store.root(), QFileInfo(profile.directory.path()).canonicalFilePath(),
            {QUuid::createUuid()}, pin->folder};
        const auto verified = co_await packages::stagePackage(paths, std::move(pin->manifest), {},
            [](State, quint64, std::optional<quint64>) {}, {}, true);
        require(verified.promoted, "A verified Voice artifact was not adopted in place.");
        const auto published = co_await store.publishManaged(verified.package, pin->folder, true);
        const auto refs = co_await store.resolve(published);
        require(refs && refs->files.front().path == installed.fileName(), "Voice artifact moved from its resolver path.");
    }
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    try {
        QCoro::waitFor(restart_case(FileServer::Mode::Complete, false));
        QCoro::waitFor(restart_case(FileServer::Mode::IgnoreRange, false));
        QCoro::waitFor(restart_case(FileServer::Mode::ChangeEtag, false));
        QCoro::waitFor(restart_case(FileServer::Mode::Complete, true));
        QCoro::waitFor(error_cases());
        QCoro::waitFor(reconciliation());
        QCoro::waitFor(redirect_policy());
        QCoro::waitFor(specialist_adoption());
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
