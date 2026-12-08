#pragma once

#include <gloriosus/executioncontext.h>
#include <gloriosus/imcpservice.h>

#include <QJsonObject>

#include <functional>
#include <optional>

namespace gloriosus::mcp {

inline constexpr auto version = "2026-07-28";
inline constexpr qsizetype max_tools = 32;

struct Connection {
    McpServer server;
    QString secret;
};

void validate(const Connection &connection);
QString destination(const McpServer &server);
QJsonObject callParams(const QString &tool, const QJsonObject &arguments);

QCoro::Task<std::vector<QJsonObject>> list(const Connection &connection, ExecutionContext context);

/** Send arguments only if the current catalog matches in the same stdio process,
 *  or immediately after a stateless HTTP list on the configured endpoint.
 */
QCoro::Task<std::optional<QJsonObject>> call_verified(const Connection &connection, QString tool, QJsonObject arguments,
    ExecutionContext context, std::function<bool(const std::vector<QJsonObject> &)> verify);

} // namespace gloriosus::mcp
