#include "searchmodel.h"

#include "tools/search_sources.h"

#include <gloriosus/logging.h>

namespace gloriosus {

QVariantList SearchModel::sources() const
{
    QVariantList rows;
    for (const auto &source : sources_.sources()) {
        const auto configured = source.configured();
        rows.append(QVariantMap{{"id", source.id}, {"name", source.name}, {"typeName", QString::fromUtf8(source.type->name)},
            {"type", QString::fromLatin1(source.type->key)},
            {"configured", configured}, {"enabled", source.enabled && configured}});
    }
    return rows;
}

QVariantList SearchModel::types() const
{
    QVariantList rows;
    for (const auto &type : tools::SearchSources::types())
        rows.append(QVariantMap{{"id", QString::fromLatin1(type.key)}, {"name", QString::fromUtf8(type.name)}});
    return rows;
}

QString SearchModel::defaultId() const { return sources_.defaultId(); }
QStringList SearchModel::fallbackIds() const { return sources_.fallbackIds(); }

QString SearchModel::plainHttpHost() const { return sources_.plainHttpHost(); }

QString SearchModel::setPlainHttpHost(const QString &host)
{
    try {
        sources_.setPlainHttpHost(host);
        emit changed();
        return {};
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
}

QVariantMap SearchModel::form(const QString &id) const
{
    const auto source = sources_.get(id);
    if (!source.type)
        return {};
    const auto configured = source.configured();
    return {{"type", QString::fromLatin1(source.type->key)}, {"name", source.name},
        {"description", QString::fromUtf8(source.type->description)}, {"enabled", source.enabled && configured}, {"metered", source.metered},
        {"endpoint", source.endpoint}, {"account", source.account}, {"upstream", source.upstream}, {"gateway", source.gateway},
        {"edition", source.edition}, {"local", source.local}, {"hasCredentials", !source.credential.isEmpty()},
        {"configured", configured}};
}

QVariantMap SearchModel::save(const QString &id, const QVariantMap &form, const QString &credential, bool clear)
{
    try {
        const auto saved = sources_.save(id, form, credential.toUtf8(), clear);
        emit changed();
        return {{"id", saved}};
    } catch (const std::exception &error) {
        return {{"error", QString::fromUtf8(error.what())}};
    }
}

QString SearchModel::select(const QString &id, const QStringList &fallback)
{
    try {
        sources_.setSelection(id, fallback);
        emit changed();
        return {};
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
}

QString SearchModel::setEnabled(const QString &id, bool enabled)
{
    try {
        sources_.setEnabled(id, enabled);
        emit changed();
        return {};
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
}

QString SearchModel::remove(const QString &id)
{
    try {
        sources_.remove(id);
        emit changed();
        return {};
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
}

void SearchModel::test(const QString &id)
{
    if (!testing_) {
        stop_ = std::stop_source{};
        task_ = probe(id);
    }
}

QCoro::Task<void> SearchModel::probe(QString id)
{
    testing_ = true;
    status_ = tr("Testing…");
    emit testChanged();
    using namespace std::chrono_literals;
    const ExecutionContext context{{}, stop_.get_token(), std::chrono::steady_clock::now() + 10s};
    try {
        auto source = sources_.get(id);
        // Explicit tests may use a complete configuration before it is enabled for chats.
        source.enabled = true;
        const auto revision = sources_.revision();
        const auto request = tools::searchRequest(source, QStringLiteral("Gloriosus connection test"), 1);
        LFLOG_TRACE << "Search connection test resolving saved route";
        const auto route = co_await proxies_.resolve(tools::ProxyScope::SearchInstance, id, request.url, context);
        const auto check = [&]() -> QCoro::Task<void> {
            const auto current = co_await proxies_.resolve(tools::ProxyScope::SearchInstance, id, request.url, context);
            if (sources_.revision() != revision || current.binding != route.binding)
                throw std::runtime_error{"The saved search configuration changed."};
        };
        const auto response = co_await tools::controlledHttps(request.url, route, request.purpose,
            source.credential, context, check, request.http);
        tools::searchContent(source, response, 1);
        status_ = tr("Connection succeeded.");
    } catch (const std::exception &error) {
        if (context.cancellation.stop_requested()) {
            status_ = tr("Connection test cancelled.");
        } else {
            LFLOG_ERROR << "Search connection test failed: " << error.what();
            status_ = tr("Connection failed. %1").arg(QString::fromUtf8(error.what()));
        }
    }
    testing_ = false;
    emit testChanged();
}

QCoro::Task<void> SearchModel::shutdown()
{
    stop_.request_stop();
    if (task_)
        co_await *task_;
}

} // namespace gloriosus
