#include "proxymodel.h"

#include <gloriosus/logging.h>

#include <tools/controlled_http.h>

#include <stdexcept>

namespace gloriosus {

ProxyModel::ProxyModel(tools::ProxySettings &settings) : settings_{settings} {}

QVariantMap ProxyModel::form(int scope, const QString &instance) const
{
    try {
        return settings_.form(static_cast<tools::ProxyScope>(scope), instance);
    } catch (const std::exception &error) {
        return {{"error", QString::fromUtf8(error.what())}};
    }
}

QString ProxyModel::save(int scope, const QString &instance, const QVariantMap &form)
{
    try {
        bool ok = false;
        const auto mode = form.value("mode").toInt(&ok);
        if (!ok)
            return tr("Select a proxy mode.");
        settings_.save(static_cast<tools::ProxyScope>(scope), instance,
            {static_cast<tools::ProxyMode>(mode), form.value("host").toString(), form.value("port").toInt(),
                form.value("remoteDns").toBool(), form.value("username").toString(),
                form.value("password").toString(), {}}, form.value("clearCredentials").toBool());
        status_.clear();
        emit testStatusChanged();
        return {};
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
}

void ProxyModel::test(int scope, const QString &instance, const QString &address)
{
    if (testing_)
        return;
    try {
        const auto url = tools::publicUrl(address.trimmed());
        if (url.hasQuery())
            throw std::invalid_argument{"Use a test URL without a query string."};
        stop_ = std::stop_source{};
        probe_ = probe(static_cast<tools::ProxyScope>(scope), instance, url);
    } catch (const std::invalid_argument &error) {
        LFLOG_ERROR << "Proxy connection test failed during URL validation: " << error.what();
        status_ = QString::fromUtf8(error.what());
        emit testStatusChanged();
    }
}

QCoro::Task<void> ProxyModel::probe(tools::ProxyScope scope, QString instance, QUrl url)
{
    using namespace std::chrono_literals;
    testing_ = true;
    emit testingChanged();
    status_ = tr("Testing the saved route…");
    emit testStatusChanged();
    const ExecutionContext context{{}, stop_.get_token(), std::chrono::steady_clock::now() + 8s};
    auto *stage = "saved route resolution";
    LFLOG_TRACE << "Proxy connection test resolving saved route, scope=" << static_cast<int>(scope);
    try {
        const auto route = co_await settings_.resolve(scope, instance, url, context);
        stage = "fetch destination validation";
        if (scope == tools::ProxyScope::Fetch)
            tools::validateDestination(url, route, tools::HttpPurpose::PublicFetch);
        const auto revalidate = [&]() -> QCoro::Task<void> {
            if ((co_await settings_.resolve(scope, instance, url, context)).binding != route.binding)
                throw std::runtime_error{"The route changed during the test."};
        };
        // The transport logs its own failures once dispatch preparation begins.
        stage = nullptr;
        co_await tools::controlledHttps(url, route, tools::HttpPurpose::ConnectionTest, {}, context, revalidate);
        status_ = tr("Connection succeeded through %1.").arg(route.description);
    } catch (const std::exception &error) {
        if (context.cancellation.stop_requested()) {
            status_ = tr("Connection test cancelled.");
        } else {
            const bool expired = std::chrono::steady_clock::now() >= *context.deadline;
            if (stage)
                LFLOG_ERROR << "Proxy connection test failed during " << stage
                            << ", deadline expired=" << expired << ": " << error.what();
            status_ = expired ? tr("Connection test timed out.")
                              : tr("Connection test failed. %1").arg(QString::fromUtf8(error.what()));
        }
    }
    emit testStatusChanged();
    testing_ = false;
    emit testingChanged();
}

void ProxyModel::cancelTest()
{
    stop_.request_stop();
}

QCoro::Task<void> ProxyModel::shutdown()
{
    cancelTest();
    if (probe_)
        co_await *probe_;
}

} // namespace gloriosus
