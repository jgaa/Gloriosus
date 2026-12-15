#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <filesystem>
#include <iostream>

#ifdef __linux__
#include <sys/resource.h>
#endif

int main()
{
#ifdef __linux__
    rlimit processes{};
    if (getrlimit(RLIMIT_NPROC, &processes) != 0 || processes.rlim_cur != 512 || processes.rlim_max != 512) {
        std::cerr << "Missing MCP process limit.\n";
        return 1;
    }
#endif
    std::string line;
    bool listed = false;
    while (std::getline(std::cin, line)) {
        const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const auto method = request.value("method").toString();
        QJsonObject response{{"jsonrpc", "2.0"}, {"id", request.value("id")}};
        if (method == "notifications/initialized")
            continue;
        if (method == "server/discover") {
            response.insert("error", QJsonObject{{"code", -32601}, {"message", "Fixture uses legacy stdio"}});
        } else if (method == "initialize") {
            response.insert("result", QJsonObject{{"protocolVersion", "2025-11-25"},
                {"capabilities", QJsonObject{{"tools", QJsonObject{}}}}});
        } else if (method == "tools/list") {
            listed = true;
            const QJsonObject schema{{"type", "object"}, {"properties", QJsonObject{
                {"value", QJsonObject{{"type", "string"}}}}}, {"required", QJsonArray{"value"}}};
            response.insert("result", QJsonObject{{"tools", QJsonArray{QJsonObject{
                {"name", "Echo"}, {"description", "An isolated fixture"}, {"inputSchema", schema}}}}});
        } else if (method == "tools/call" && listed) {
            const auto text = request.value("params").toObject().value("arguments").toObject().value("value").toString();
            const bool sandboxed = !std::filesystem::exists("/etc/passwd") && std::getenv("MCP_SHOULD_NOT_INHERIT") == nullptr;
            response.insert("result", QJsonObject{{"content", QJsonArray{QJsonObject{
                {"type", "text"}, {"text", sandboxed ? text : QStringLiteral("sandbox failure")}}}}});
        } else {
            response.insert("error", QJsonObject{{"code", -32601}, {"message", "Unexpected method"}});
        }
        std::cout << QJsonDocument(response).toJson(QJsonDocument::Compact).toStdString() << std::endl;
    }
}
