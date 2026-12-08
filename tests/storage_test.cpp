#include "storage/database.h"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <sqlite3.h>

#include <iostream>
#include <memory>

namespace {

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

Database open_database(const QString &path, int flags)
{
    sqlite3 *raw = nullptr;
    const auto code = sqlite3_open_v2(path.toUtf8().constData(), &raw, flags, nullptr);
    Database database{raw, sqlite3_close};
    if (code != SQLITE_OK)
        database.reset();
    return database;
}

bool run_sql(sqlite3 *database, const char *sql)
{
    return database && sqlite3_exec(database, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool run_sql(const QString &path, const char *sql)
{
    const auto database = open_database(path, SQLITE_OPEN_READWRITE);
    return run_sql(database.get(), sql);
}

bool has_version(const QString &path, sqlite3_int64 expected)
{
    const auto database = open_database(path, SQLITE_OPEN_READONLY);
    if (!database)
        return false;
    sqlite3_stmt *query = nullptr;
    const auto prepared = sqlite3_prepare_v2(database.get(), "SELECT value FROM config WHERE key='schema_version'",
                                            -1, &query, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{query, sqlite3_finalize};
    return prepared == SQLITE_OK && sqlite3_step(query) == SQLITE_ROW &&
        sqlite3_column_type(query, 0) == SQLITE_INTEGER && sqlite3_column_int64(query, 0) == expected &&
        sqlite3_step(query) == SQLITE_DONE;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QTemporaryDir directory;
    if (!directory.isValid())
        return 1;
    const auto path = directory.filePath("test.sqlite3");
    using gloriosus::storage::initialize_database;
    constexpr int latest_version = 9;

    auto first = initialize_database(path);
    auto second = initialize_database(path);
    const auto first_ok = QCoro::waitFor(first);
    const auto second_ok = QCoro::waitFor(second);
    if (!first_ok || !second_ok || !has_version(path, latest_version)) {
        std::cerr << "Concurrent startup did not initialize exactly one version row\n";
        return 1;
    }
#ifdef Q_OS_UNIX
    const auto public_permissions = QFileDevice::ReadGroup | QFileDevice::WriteGroup |
                                    QFileDevice::ReadOther | QFileDevice::WriteOther;
    if (QFile::permissions(path) & public_permissions) {
        std::cerr << "The database is accessible to other users\n";
        return 1;
    }
#endif

    if (!run_sql(path, "UPDATE config SET value=2147483648 WHERE key='schema_version'") ||
        QCoro::waitFor(initialize_database(path)) || !has_version(path, 2147483648LL)) {
        std::cerr << "Startup accepted or modified a newer database\n";
        return 1;
    }
    if (!run_sql(path, "UPDATE config SET value='1' WHERE key='schema_version'") ||
        QCoro::waitFor(initialize_database(path))) {
        std::cerr << "Startup accepted a non-integer schema version\n";
        return 1;
    }
    if (!run_sql(path, "CREATE TABLE unrelated (id INTEGER); DROP TABLE config") ||
        QCoro::waitFor(initialize_database(path))) {
        std::cerr << "Startup adopted a nonempty unversioned database\n";
        return 1;
    }

    const auto retry_path = directory.filePath("retry.sqlite3");
    auto reader = open_database(retry_path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    if (!run_sql(reader.get(), R"sql(
        CREATE TABLE config (key TEXT PRIMARY KEY NOT NULL, value ANY NOT NULL) STRICT;
        INSERT INTO config VALUES ('schema_version', 1);
    )sql"))
        return 1;

    // Block a v1 upgrade at commit and verify that both the DDL and version roll back.
    if (!run_sql(reader.get(), "BEGIN; SELECT name FROM sqlite_schema") ||
        QCoro::waitFor(initialize_database(retry_path))) {
        std::cerr << "Migration should fail while a reader blocks the commit\n";
        return 1;
    }
    reader.reset();
    if (!has_version(retry_path, 1) ||
        !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version)) {
        std::cerr << "Migration did not roll back and retry cleanly\n";
        return 1;
    }
    if (!run_sql(retry_path, "DROP TABLE conversation_reply_parts; DROP TABLE conversation_turns; DROP TABLE conversations; DROP TABLE inference_statistics; DROP TABLE model_discovery; DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt'); UPDATE config SET value=2 WHERE key='schema_version'") ||
        !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, "SELECT descriptor FROM model_discovery")) {
        std::cerr << "Version 2 did not upgrade to the discovery schema\n";
        return 1;
    }
    if (!run_sql(retry_path, "DROP TABLE conversation_reply_parts; DROP TABLE conversation_turns; DROP TABLE conversations; DROP TABLE inference_statistics; DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt'); UPDATE config SET value=3 WHERE key='schema_version'") ||
        !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, "SELECT outcome, cost_amount FROM inference_statistics")) {
        std::cerr << "Version 3 did not upgrade to the inference statistics schema\n";
        return 1;
    }
    if (!run_sql(retry_path, R"sql(
        DROP TABLE conversation_reply_parts; DROP TABLE conversation_turns; DROP TABLE conversations;
        DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt');
        UPDATE config SET value=4 WHERE key='schema_version'
    )sql") || !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, "SELECT id, updated_at FROM conversations")) {
        std::cerr << "Version 4 did not upgrade to the conversation history schema\n";
        return 1;
    }
    if (!run_sql(retry_path, R"sql(
        ALTER TABLE conversations DROP COLUMN prompt_mode;
        ALTER TABLE conversation_turns DROP COLUMN tool_rounds;
        INSERT INTO conversations (id, title, updated_at, defaults, root_prompt)
            VALUES ('custom', 'Custom', 0, '{}', 'My prompt'), ('empty', 'Empty', 0, '{}', '');
        DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt');
        UPDATE config SET value=5 WHERE key='schema_version'
    )sql") || !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, R"sql(
            CREATE TEMP TABLE check_prompts (count INTEGER CHECK(count = 2));
            INSERT INTO check_prompts SELECT count(*) FROM conversations WHERE prompt_mode=2
                AND ((id='custom' AND root_prompt='My prompt') OR (id='empty' AND root_prompt=''))
        )sql")) {
        std::cerr << "Version 5 did not preserve custom and empty prompts as replacements\n";
        return 1;
    }
    return 0;
}
