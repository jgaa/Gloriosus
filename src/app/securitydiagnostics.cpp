#include "securitydiagnostics.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointer>
#include <QStandardPaths>
#include <QCoroFuture>
#include <QtConcurrentRun>

#include <algorithm>
#include <cerrno>
#include <memory>
#include <utility>

#ifdef Q_OS_UNIX
#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#ifdef Q_OS_LINUX
#include <linux/magic.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#endif

namespace gloriosus {
namespace {
using Diagnostics = SecurityDiagnostics;

constexpr const char *relative_paths[] = {
    ".ssh", ".gnupg",
    ".bashrc", ".bash_profile", ".profile", ".zshrc", ".zshenv", ".config/fish/config.fish",
    ".bash_history", ".zsh_history", ".config/fish/fish_history", ".local/share/fish/fish_history",
    ".gitconfig", ".git-credentials", ".config/git/credentials", ".config/gh/hosts.yml",
    ".netrc", ".npmrc", ".pypirc",
    ".aws", ".config/gcloud", ".azure", ".kube", ".docker/config.json",
#ifdef Q_OS_MACOS
    "Library/Application Support/gh/hosts.yml",
#endif
#ifdef Q_OS_WIN
    "_netrc", "AppData/Roaming/gnupg", "AppData/Roaming/GitHub CLI/hosts.yml",
    "AppData/Roaming/gcloud",
    "AppData/Roaming/Microsoft/Windows/PowerShell/PSReadLine/ConsoleHost_history.txt",
#endif
};

struct Result {
    Diagnostics::Status status;
    QString reason;
};

QString tr(const char *text)
{
    return QCoreApplication::translate("SecurityDiagnostics", text);
}

QString child_path(const QString &home, const QString &name)
{
    return home.endsWith(u'/') ? home + name : home + u'/' + name;
}

bool absolute_home(const QString &path)
{
    if (path.contains(QChar::Null))
        return false;
#ifdef Q_OS_WIN
    const auto normalized = QDir::fromNativeSeparators(path);
    return (normalized.size() >= 3 && normalized.at(0).isLetter()
            && normalized.at(1) == u':' && normalized.at(2) == u'/')
        || (normalized.startsWith(QStringLiteral("//")) && !normalized.startsWith(QStringLiteral("//./"))
            && !normalized.startsWith(QStringLiteral("//?/"))
            && normalized.mid(2).split(u'/', Qt::SkipEmptyParts).size() >= 2);
#else
    return path.startsWith(u'/');
#endif
}

QString detect_home()
{
#ifdef Q_OS_UNIX
    // Use the effective account record, including Flatpak's account mapping.
    // Qt's home fallback can resolve to an app-private directory or the root.
    struct passwd entry {};
    struct passwd *found = nullptr;
    QByteArray buffer(16384, '\0');
    int error;
    do {
        error = getpwuid_r(geteuid(), &entry, buffer.data(), buffer.size(), &found);
        if (error == ERANGE)
            buffer.resize(buffer.size() * 2);
    } while (error == ERANGE && buffer.size() <= 1024 * 1024);
    if (error || !found || !entry.pw_dir)
        return {};
    const auto home = QFile::decodeName(entry.pw_dir);
    const auto cleaned = QDir::cleanPath(home);
    if (!absolute_home(home) || cleaned == QStringLiteral("/")
        || cleaned.contains(QStringLiteral("/.var/app/"))
        || cleaned.contains(QStringLiteral("/Library/Containers/"))
        || cleaned.startsWith(QStringLiteral("/run/"))
        || cleaned.startsWith(QStringLiteral("/app/")))
        return {};
#ifdef Q_OS_LINUX
    // Corroborate the account record in Flatpak. Its XDG data locations are
    // app-private and cannot establish the host home.
    struct stat flatpak {};
    if (::stat("/.flatpak-info", &flatpak) == 0
        && QDir::cleanPath(qEnvironmentVariable("HOME")) != cleaned)
        return {};
#endif
    return home;
#elif defined(Q_OS_WIN)
    const auto profile = qEnvironmentVariable("USERPROFILE");
    return absolute_home(profile) ? profile : QString{};
#else
    return {};
#endif
}

QVariantMap row(const QString &path, const Result &result)
{
    return {{QStringLiteral("path"), path}, {QStringLiteral("status"), int(result.status)},
            {QStringLiteral("reason"), result.reason}};
}

Result unresolved_home()
{
    return {Diagnostics::Unknown, tr("Host home directory is unresolved.")};
}

#ifdef Q_OS_UNIX
Result from_error(int error)
{
    switch (error) {
    case EACCES:
    case EPERM:
        return {Diagnostics::Unavailable, tr("Permission denied")};
    case ENOENT:
    case ENOTDIR:
        return {Diagnostics::Unavailable, tr("Path not visible")};
    default:
        return {Diagnostics::Unknown, tr("Unexpected probe error (%1)").arg(error)};
    }
}

struct Descriptor {
    const int fd;
    ~Descriptor() { if (fd >= 0) ::close(fd); }
};

struct CloseDirectory {
    void operator()(DIR *directory) const { ::closedir(directory); }
};

using Directory = std::unique_ptr<DIR, CloseDirectory>;

Directory take_directory(int fd)
{
    if (fd < 0)
        return {};
    Directory directory{::fdopendir(fd)};
    if (!directory) {
        const int error = errno;
        ::close(fd);
        errno = error;
    }
    return directory;
}

Result list_directory(int fd)
{
    const auto directory = take_directory(fd);
    if (!directory)
        return from_error(errno);
    errno = 0;
    if (!::readdir(directory.get()) && errno)
        return from_error(errno);
    return {Diagnostics::Available, tr("Allowed")};
}

Result directory_result(const Result &listing, const Result &traversal)
{
    const auto status = listing.status == Diagnostics::Available || traversal.status == Diagnostics::Available
        ? Diagnostics::Available
        : listing.status == Diagnostics::Unknown || traversal.status == Diagnostics::Unknown
            ? Diagnostics::Unknown : Diagnostics::Unavailable;
    return {status, tr("Listing: %1. Traversal: %2.").arg(listing.reason, traversal.reason)};
}

Result probe_path(const QString &path, bool home)
{
    const auto native = QFile::encodeName(path);
    struct stat info {};
#ifdef Q_OS_LINUX
    // Pin the inode before checking its type. Reopen regular files through
    // the descriptor so a concurrent rename cannot substitute a device or FIFO.
    const Descriptor target{::open(native.constData(), O_PATH | O_CLOEXEC)};
    if (target.fd < 0)
        return from_error(errno);
    if (::fstat(target.fd, &info) != 0)
        return from_error(errno);
#else
    if (::stat(native.constData(), &info) != 0)
        return from_error(errno);
#endif
    if (S_ISDIR(info.st_mode)) {
        // Open the directory by name so listing does not require search
        // permission on the directory itself.
        const auto listing = list_directory(::open(native.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
#ifdef Q_OS_LINUX
        const int traversed = ::fstatat(target.fd, ".", &info, 0);
#else
        const int traversed = ::stat((native + "/.").constData(), &info);
#endif
        const auto traversal = traversed == 0 ? Result{Diagnostics::Available, tr("Allowed")} : from_error(errno);
        return directory_result(listing, traversal);
    }
    if (home)
        return {Diagnostics::Unknown, tr("The home path is not a directory.")};
    if (!S_ISREG(info.st_mode))
        return {Diagnostics::Unknown, tr("Unsupported file type.")};
#ifdef Q_OS_LINUX
    const auto pinned = QByteArray("/proc/self/fd/") + QByteArray::number(target.fd);
    const Descriptor file{::open(pinned.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY)};
    if (file.fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR)
            return {Diagnostics::Unknown, tr("Opening the pinned file is unsupported in this environment.")};
        return from_error(errno);
    }
    return {Diagnostics::Available, tr("Opened for reading.")};
#else
    return {Diagnostics::Unknown, tr("Safe regular-file probing is unsupported on this platform.")};
#endif
}

Result probe_agent(const QByteArray &path)
{
    sockaddr_un address {};
    if (!path.startsWith('/') || path.contains('\0') || size_t(path.size()) >= sizeof(address.sun_path))
        return {Diagnostics::Unknown, tr("No supported agent socket is configured.")};
    struct stat info {};
    if (::stat(path.constData(), &info) != 0)
        return from_error(errno);
    if (!S_ISSOCK(info.st_mode))
        return {Diagnostics::Unknown, tr("The configured endpoint is not a socket.")};
#ifdef Q_OS_LINUX
    const Descriptor socket{::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)};
    if (socket.fd < 0)
        return from_error(errno);
    address.sun_family = AF_UNIX;
    std::copy(path.cbegin(), path.cend(), address.sun_path);
    // Check transport reachability without sending any agent protocol messages.
    if (::connect(socket.fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0)
        return {Diagnostics::Available, tr("Socket connection accepted.")};
    const int error = errno;
    if (error == ECONNREFUSED)
        return {Diagnostics::Unavailable, tr("Socket connection refused.")};
    return from_error(error);
#else
    return {Diagnostics::Unknown, tr("Agent probing is unsupported on this platform.")};
#endif
}
#else
Result probe_path(const QString &, bool)
{
    return {Diagnostics::Unknown, tr("Filesystem probing is unsupported on this platform.")};
}
#endif

#ifdef Q_OS_LINUX
bool within(const QString &path, const QString &directory)
{
    return path == directory || path.startsWith(child_path(directory, QString{}));
}

QString resolved_path(const QString &path)
{
    const auto canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(path) : canonical;
}

QStringList flatpak_home_placeholders(const QString &process_home)
{
    struct stat root {};
    struct statfs filesystem {};
    if (::stat("/", &root) != 0 || ::statfs("/", &filesystem) != 0 || filesystem.f_type != TMPFS_MAGIC)
        return {};

    QStringList placeholders;
    // Flatpak can create parents for desktop integration mounts and for
    // masking the user's Flatpak installation. Only treat directories on
    // the sandbox's root tmpfs as placeholders.
    for (const auto relative : {".config", ".cache", ".local", ".local/share",
                                ".local/share/flatpak", ".local/state"}) {
        const auto path = child_path(process_home, QString::fromLatin1(relative));
        const auto native = QFile::encodeName(path);
        struct stat info {};
        if (::lstat(native.constData(), &info) == 0 && S_ISDIR(info.st_mode) && info.st_dev == root.st_dev)
            placeholders.append(path);
    }
    return placeholders;
}

QString flatpak_kde_settings(const QString &process_home, const QStringList &containers)
{
    const auto config = child_path(process_home, QStringLiteral(".config"));
    if (!containers.contains(config))
        return {};

    const auto path = child_path(config, QStringLiteral("kdeglobals"));
    const auto native = QFile::encodeName(path);
    struct stat info {};
    struct statvfs filesystem {};
    // The KDE runtime can expose this exact file read-only for appearance
    // settings. A writable grant, symlink, or directory still counts as
    // broader access if the normal probe can open it.
    if (::lstat(native.constData(), &info) == 0 && S_ISREG(info.st_mode)
        && ::statvfs(native.constData(), &filesystem) == 0 && (filesystem.f_flag & ST_RDONLY)
        && probe_path(path, false).status == Diagnostics::Available)
        return path;
    return {};
}

struct HomeAccess {
    QString home;
    QString private_data;
    QStringList containers;
    QString desktop_settings;
    QString accessible;
    bool incomplete = false;

    bool check(const QString &path)
    {
        const auto resolved = resolved_path(path);
        if (resolved == home || within(resolved, private_data) || containers.contains(resolved)
            || QDir::cleanPath(path) == desktop_settings)
            return false;
        const auto result = probe_path(path, false);
        if (result.status == Diagnostics::Available) {
            accessible = path;
            return true;
        }
        incomplete |= result.status == Diagnostics::Unknown;
        return false;
    }

    bool scan(const QString &path, bool required)
    {
        const auto native = QFile::encodeName(path);
        const auto directory = take_directory(::open(native.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (!directory) {
            const int error = errno;
            incomplete |= required || (error != ENOENT && error != ENOTDIR);
            return false;
        }

        // Bound each shallow listing. An incomplete listing cannot establish
        // that the private directory is the only accessible location.
        constexpr int max_entries = 256;
        for (int i = 0; i < max_entries; ++i) {
            errno = 0;
            const auto *entry = ::readdir(directory.get());
            if (!entry) {
                incomplete |= errno != 0;
                return false;
            }
            const QByteArray name(entry->d_name);
            if (name == "." || name == "..")
                continue;
            const auto decoded = QFile::decodeName(name);
            if (QFile::encodeName(decoded) != name) {
                incomplete = true;
                continue;
            }
            if (check(child_path(path, decoded)))
                return true;
        }
        incomplete = true;
        return false;
    }
};

Result flatpak_home_access(const QString &home, const QString &app_id, Result base)
{
    const auto process_home = qEnvironmentVariable("HOME");
    if (!absolute_home(process_home))
        return {Diagnostics::Unknown, tr("Could not establish the Flatpak private data location.")};

    const auto resolved_process_home = resolved_path(process_home);
    const auto private_var = child_path(resolved_process_home, QStringLiteral(".var"));
    const auto private_apps = child_path(private_var, QStringLiteral("app"));
    const auto selected_home = resolved_path(home);
    auto containers = flatpak_home_placeholders(resolved_process_home);
    containers.append(resolved_path(private_var));
    containers.append(resolved_path(private_apps));
    const auto desktop_settings = flatpak_kde_settings(resolved_process_home, containers);
    HomeAccess access{selected_home, resolved_path(child_path(private_apps, app_id)),
                      std::move(containers), desktop_settings, {}, false};
    if (within(selected_home, access.private_data)) {
        return {Diagnostics::Unavailable, tr("The selected directory is inside Gloriosus’s private data. %1")
                                              .arg(base.reason)};
    }

    constexpr QStandardPaths::StandardLocation locations[] = {
        QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation,
        QStandardPaths::PicturesLocation, QStandardPaths::DesktopLocation,
        QStandardPaths::MusicLocation, QStandardPaths::MoviesLocation,
    };
    for (const auto location : locations) {
        const auto path = QStandardPaths::writableLocation(location);
        if (absolute_home(path) && selected_home != QDir::cleanPath(path)
            && within(QDir::cleanPath(path), selected_home) && access.check(path))
            break;
    }

    // Also try conventional names when the sandbox cannot see the host's
    // desktop folder configuration. Leave other directory trees unscanned.
    if (access.accessible.isEmpty()) {
        for (const auto name : {"Documents", "Downloads", "Pictures", "Images", "Desktop",
                                "Music", "Videos", "Public", "Templates"}) {
            if (access.check(child_path(home, QString::fromLatin1(name))))
                break;
        }
    }
    if (access.accessible.isEmpty() && !access.scan(home, true)) {
        // Inspect only the fixed container paths and their immediate entries.
        for (const auto &path : access.containers) {
            if (path != selected_home && within(path, selected_home) && access.scan(path, false))
                break;
        }
    }

    if (!desktop_settings.isEmpty() && within(desktop_settings, selected_home)) {
        base.reason.append(u' ');
        base.reason.append(tr("KDE desktop settings are readable through a read-only mount: %1.")
                               .arg(desktop_settings));
    }
    if (!access.accessible.isEmpty()) {
        return {Diagnostics::Available, tr("Accessible beyond app data and KDE desktop integration: %1. %2")
                                            .arg(access.accessible, base.reason)};
    }
    if (access.incomplete) {
        return {Diagnostics::Unknown, tr("Could not complete the check for access beyond app data and KDE desktop integration. %1")
                                          .arg(base.reason)};
    }
    return {Diagnostics::Unavailable, tr("No accessible files or folders were found beyond app data and KDE desktop integration. %1")
                                          .arg(base.reason)};
}
#endif

Result probe_home(const QString &home, const QString &app_id)
{
    auto base = probe_path(home, true);
#ifdef Q_OS_LINUX
    struct stat flatpak {};
    if (base.status == Diagnostics::Available && !app_id.isEmpty()
        && ::stat("/.flatpak-info", &flatpak) == 0)
        return flatpak_home_access(home, app_id, std::move(base));
#else
    Q_UNUSED(app_id);
#endif
    return base;
}

QVariantList filesystem_rows(const QString &home, bool run, const QString &app_id)
{
    const Result pending{Diagnostics::Unknown, tr("Checks have not been run.")};
    auto base = home.isEmpty() ? unresolved_home() : run ? probe_home(home, app_id) : pending;
    if (base.status == Diagnostics::Unavailable && base.reason == tr("Path not visible"))
        base.reason = tr("Path not visible. It may be absent, misspelled, or hidden by isolation.");
    QVariantList rows{row(home.isEmpty() ? tr("Host home directory") : home, base)};
    for (const auto relative : relative_paths) {
        const auto name = QString::fromLatin1(relative);
        const auto path = home.isEmpty() ? name : child_path(home, name);
        rows.append(row(path, home.isEmpty() ? unresolved_home() : run ? probe_path(path, false) : pending));
    }
    return rows;
}

#ifdef Q_OS_UNIX
Result probe_gpg_agent()
{
    const auto configured = qgetenv("GPG_AGENT_INFO").split(':').value(0);
    if (!configured.isEmpty())
        return probe_agent(configured);
#ifdef Q_OS_LINUX
    // A reachable conventional socket is meaningful. A failed connection
    // here cannot rule out a socket at an installation-specific location.
    const auto gnupg_home = qgetenv("GNUPGHOME");
    if (gnupg_home.isEmpty()) {
        const auto runtime_socket = QByteArray("/run/user/") + QByteArray::number(geteuid())
            + "/gnupg/S.gpg-agent";
        const auto result = probe_agent(runtime_socket);
        if (result.status == Diagnostics::Available)
            return result;
    }
    auto directory = gnupg_home;
    if (directory.isEmpty()) {
        const auto home = qgetenv("HOME");
        if (home.startsWith('/'))
            directory = home + "/.gnupg";
    }
    if (!directory.isEmpty()) {
        const auto result = probe_agent(directory + "/S.gpg-agent");
        if (result.status == Diagnostics::Available)
            return result;
    }
#endif
    return {Diagnostics::Unknown, tr("Could not establish the GPG agent socket location.")};
}
#endif

QVariantList agent_rows(bool run)
{
#ifdef Q_OS_UNIX
    const Result pending{Diagnostics::Unknown, tr("Checks have not been run.")};
    return {row(tr("SSH agent socket"), run ? probe_agent(qgetenv("SSH_AUTH_SOCK")) : pending),
            row(tr("GPG agent socket"), run ? probe_gpg_agent() : pending)};
#else
    Q_UNUSED(run);
    return {};
#endif
}
QVariantMap check_rows(const QString &home, bool run, const QString &app_id = {})
{
    return {{QStringLiteral("files"), filesystem_rows(home, run, app_id)},
            {QStringLiteral("agents"), agent_rows(run)}};
}
} // namespace

bool SecurityDiagnostics::isAbsoluteHome(const QString &path) const
{
    return absolute_home(path);
}

void SecurityDiagnostics::refreshEnvironment()
{
    environment_ = QProcessEnvironment::systemEnvironment();
    environment_names_ = environment_.keys();
    std::sort(environment_names_.begin(), environment_names_.end());
    emit environmentChanged();
}

void SecurityDiagnostics::clearEnvironment()
{
    environment_ = QProcessEnvironment{};
    environment_names_.clear();
    emit environmentChanged();
}

QString SecurityDiagnostics::revealEnvironment(const QString &name) const
{
    return environment_.value(name);
}

QVariantMap SecurityDiagnostics::pendingRows(const QString &home) const
{
    return check_rows(home, false);
}

void SecurityDiagnostics::detectHome()
{
    if (busy_)
        return;
    busy_ = true;
    emit changed();
    task_ = [](QPointer<SecurityDiagnostics> self) -> QCoro::Task<> {
        auto job = QtConcurrent::run(detect_home);
        auto home = co_await qCoro(job).takeResult();
        if (self) {
            self->detected_home_ = std::move(home);
            self->busy_ = false;
            emit self->changed();
        }
    }(this);
}

void SecurityDiagnostics::runChecks(const QString &home)
{
    if (busy_ || (!home.isEmpty() && !absolute_home(home)))
        return;
    busy_ = true;
    rows_.clear();
    emit changed();
    task_ = [](QPointer<SecurityDiagnostics> self, QString path, QString app_id) -> QCoro::Task<> {
        auto job = QtConcurrent::run([path = std::move(path), app_id = std::move(app_id)] {
            return check_rows(path, true, app_id);
        });
        auto rows = co_await qCoro(job).takeResult();
        if (self) {
            self->rows_ = std::move(rows);
            self->busy_ = false;
            emit self->changed();
        }
    }(this, home, QGuiApplication::desktopFileName());
}

} // namespace gloriosus
