#pragma once

#include <gloriosus/itoolprovider.h>

#include <QHostAddress>
#include <QUrl>

#include <functional>
#include <memory>

namespace gloriosus::tools {

struct WebSearch {
    QUrl endpoint;
    QByteArray query_parameter;
    QByteArray bearer; ///< Scoped to this endpoint. Never included in approval or model-visible schemas.
};

/** Backend configuration only. Omit search unless a provider is explicitly configured. */
std::shared_ptr<IToolProvider> controlledWeb(std::optional<WebSearch> search = {}, std::function<bool()> enabled = {});

bool publicAddress(const QHostAddress &address);
QUrl publicUrl(const QString &input);

} // namespace gloriosus::tools
