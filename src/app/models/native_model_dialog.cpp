#include "native_model_dialog.h"

#include <QCoreApplication>

#include <stdexcept>

#ifdef GLORIOSUS_PORTAL_DIALOG
#include <QCoroTimer>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <optional>
#include <QGuiApplication>
#include <QScopeGuard>
#include <QUrl>
#include <QUuid>
#include <QWindow>

namespace gloriosus {

struct FilterPattern {
    uint type;
    QString pattern;
};

struct FileFilter {
    QString name;
    QList<FilterPattern> patterns;
};

QDBusArgument &operator<<(QDBusArgument &argument, const FilterPattern &pattern)
{
    argument.beginStructure();
    argument << pattern.type << pattern.pattern;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, FilterPattern &pattern)
{
    argument.beginStructure();
    argument >> pattern.type >> pattern.pattern;
    argument.endStructure();
    return argument;
}

QDBusArgument &operator<<(QDBusArgument &argument, const FileFilter &filter)
{
    argument.beginStructure();
    argument << filter.name << filter.patterns;
    argument.endStructure();
    return argument;
}

const QDBusArgument &operator>>(const QDBusArgument &argument, FileFilter &filter)
{
    argument.beginStructure();
    argument >> filter.name >> filter.patterns;
    argument.endStructure();
    return argument;
}

} // namespace gloriosus

Q_DECLARE_METATYPE(gloriosus::FilterPattern)
Q_DECLARE_METATYPE(gloriosus::FileFilter)

namespace {

class PortalResponse final : public QObject {
    Q_OBJECT

public:
    std::optional<uint> code;
    QVariantMap results;

public slots:
    void response(uint response_code, const QVariantMap &values)
    {
        code = response_code;
        results = values;
    }
};

} // namespace
#endif

namespace gloriosus {

QCoro::Task<QStringList> select_model_files(bool directory, std::stop_token stop)
{
#ifdef GLORIOSUS_PORTAL_DIALOG
    using namespace std::chrono_literals;
    auto bus = QDBusConnection::sessionBus();
    const QString service = QStringLiteral("org.freedesktop.portal.Desktop");
    const QString request_interface = QStringLiteral("org.freedesktop.portal.Request");
    const QString object = QStringLiteral("/org/freedesktop/portal/desktop");
    const QString chooser = QStringLiteral("org.freedesktop.portal.FileChooser");
    const auto unavailable = [] {
        return std::runtime_error{QCoreApplication::translate("ModelCatalog",
            "The native file picker is unavailable. Check your desktop’s XDG File Chooser portal.").toStdString()};
    };
    if (!bus.isConnected())
        throw unavailable();

    QString sender = bus.baseService().mid(1).replace(u'.', u'_');
    const auto token = QStringLiteral("gloriosus_") + QUuid::createUuid().toString(QUuid::Id128);
    auto request_path = object + QStringLiteral("/request/") + sender + u'/' + token;
    PortalResponse response;
    const auto subscribe = [&] {
        return bus.connect(service, request_path, request_interface, QStringLiteral("Response"),
            &response, SLOT(response(uint,QVariantMap)));
    };
    const auto disconnect = [&] {
        bus.disconnect(service, request_path, request_interface, QStringLiteral("Response"),
            &response, SLOT(response(uint,QVariantMap)));
    };
    if (!subscribe())
        throw unavailable();
    const auto cleanup = qScopeGuard([&] {
        disconnect();
        if (!response.code)
            bus.asyncCall(QDBusMessage::createMethodCall(service, request_path, request_interface, QStringLiteral("Close")));
    });

    QVariantMap options{
        {QStringLiteral("handle_token"), token},
        {QStringLiteral("multiple"), !directory},
        {QStringLiteral("directory"), directory},
        {QStringLiteral("modal"), true}
    };
    if (!directory) {
        qDBusRegisterMetaType<FilterPattern>();
        qDBusRegisterMetaType<QList<FilterPattern>>();
        qDBusRegisterMetaType<FileFilter>();
        qDBusRegisterMetaType<QList<FileFilter>>();
        options.insert(QStringLiteral("filters"), QVariant::fromValue(QList<FileFilter>{{
            QCoreApplication::translate("ModelCatalog", "GGUF models"),
            {{0, QStringLiteral("*.[gG][gG][uU][fF]")}}
        }}));
    } else {
        auto version = QDBusMessage::createMethodCall(service, object,
            QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
        version << chooser << QStringLiteral("version");
        QDBusPendingReply<QDBusVariant> version_reply = bus.asyncCall(version, 5000);
        while (!version_reply.isFinished() && !stop.stop_requested())
            co_await QCoro::sleepFor(20ms);
        if (stop.stop_requested())
            co_return QStringList{};
        if (version_reply.isError() || version_reply.value().variant().toUInt() < 3)
            throw unavailable();
    }

    QString parent;
    if (QGuiApplication::platformName() == u"xcb") {
        if (auto *window = QGuiApplication::focusWindow())
            parent = QStringLiteral("x11:") + QString::number(window->winId(), 16);
    }
    auto message = QDBusMessage::createMethodCall(service, object, chooser, QStringLiteral("OpenFile"));
    message << parent << QCoreApplication::translate("ModelCatalog",
        directory ? "Choose a model directory" : "Choose GGUF model files") << options;
    QDBusPendingReply<QDBusObjectPath> reply = bus.asyncCall(message, 5000);
    // Obtain the handle before closing so cancellation also works with a different returned path.
    while (!reply.isFinished())
        co_await QCoro::sleepFor(20ms);
    if (reply.isError())
        throw unavailable();
    if (const auto actual_path = reply.value().path(); actual_path != request_path) {
        disconnect();
        request_path = actual_path;
        if (!subscribe())
            throw unavailable();
    }
    while (!response.code && !stop.stop_requested())
        co_await QCoro::sleepFor(40ms);
    if (!response.code || *response.code == 1 || stop.stop_requested())
        co_return QStringList{};
    if (*response.code != 0)
        throw unavailable();
    QStringList paths;
    for (const auto &uri : response.results.value(QStringLiteral("uris")).toStringList()) {
        const auto url = QUrl::fromEncoded(uri.toUtf8(), QUrl::StrictMode);
        if (!url.isValid() || !url.isLocalFile() || !url.host().isEmpty())
            throw std::runtime_error{"The native picker did not return a local file reference."};
        paths.append(url.toLocalFile());
    }
    co_return paths;
#else
    Q_UNUSED(directory);
    Q_UNUSED(stop);
    throw std::runtime_error{"A native model picker is unavailable on this platform."};
    co_return QStringList{};
#endif
}

} // namespace gloriosus

#ifdef GLORIOSUS_PORTAL_DIALOG
#include "native_model_dialog.moc"
#endif
