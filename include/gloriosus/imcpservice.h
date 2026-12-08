#pragma once

#include <gloriosus/gloriosus.h>

#include <QCoroTask>
#include <QStringList>
#include <QUrl>

#include <stop_token>
#include <vector>

namespace gloriosus {

enum class McpTransport { Stdio, Network };
enum class McpAuth { None, ApiKey, Bearer, Basic };

struct McpTool {
    QString name;
    QString description;
    bool enabled = false;
    bool supported = false;
};

struct McpServer {
    QUuid id;
    QString name;
    McpTransport transport = McpTransport::Stdio;
    bool enabled = false;
    QString executable;
    QStringList arguments;
    QStringList environment_allowlist;
    QUrl endpoint;
    McpAuth auth = McpAuth::None;
    QString username;
    bool has_secret = false;
    bool stale = true;
    std::vector<McpTool> tools;
};

/** Local desktop configuration service. Credentials are write-only. */
class IMcpService {
public:
    virtual ~IMcpService() = default;
    virtual QCoro::Task<std::vector<McpServer>> servers() = 0;
    virtual QCoro::Task<QUuid> save(McpServer server, QString replacement_secret) = 0;
    virtual QCoro::Task<void> remove(QUuid server) = 0;
    virtual QCoro::Task<void> setServerEnabled(QUuid server, bool enabled) = 0;
    virtual QCoro::Task<void> setToolEnabled(QUuid server, QString name, bool enabled) = 0;
    virtual QCoro::Task<void> refresh(QUuid server, std::stop_token stop = {}) = 0;
};

} // namespace gloriosus
