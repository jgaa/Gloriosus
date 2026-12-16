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
    constexpr int latest_version = 22;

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

    if (!run_sql(path, R"sql(
        DROP TABLE model_download_job;
        UPDATE config SET value=21 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(path)) || !has_version(path, latest_version) ||
        !run_sql(path, "SELECT id, state, sequence, commit_started, existing_only FROM model_download_job")) {
        std::cerr << "Version 21 did not upgrade to the model download journal\n";
        return 1;
    }

    // The following fixtures rewind a database initialized by the current binary.
    const auto restore_legacy_local_schema = R"sql(
        DROP TABLE local_model;
        DROP TABLE installed_package;
        CREATE TABLE local_model (
            provider_id TEXT NOT NULL,
            model_id TEXT NOT NULL,
            files TEXT NOT NULL,
            projector TEXT,
            origin INTEGER NOT NULL,
            directory TEXT REFERENCES local_model_directory(path),
            fingerprint TEXT NOT NULL DEFAULT '',
            file_identity TEXT NOT NULL DEFAULT '',
            available INTEGER NOT NULL DEFAULT 0,
            residency_group TEXT NOT NULL REFERENCES local_residency_group(id),
            options TEXT NOT NULL,
            PRIMARY KEY(provider_id, model_id),
            FOREIGN KEY(provider_id, model_id) REFERENCES model_config(provider_id, model_id) ON DELETE CASCADE
        ) STRICT;
    )sql";
    const auto remove_transcript_schema = R"sql(
        DROP TABLE transcript_import;
        DROP TABLE transcript_format;
        DROP TABLE transcript_range;
        DROP TABLE transcript_boundary;
        DROP TABLE transcript_pcm;
        DROP TABLE transcript_session;
    )sql";
    if (!run_sql(path, restore_legacy_local_schema) || !run_sql(path, R"sql(
        DROP TABLE transcript_import;
        UPDATE config SET value=19 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(path)) || !has_version(path, latest_version) ||
        !run_sql(path, "SELECT session, samples, revision, created FROM transcript_import")) {
        std::cerr << "Version 19 did not upgrade to the audio import journal\n";
        return 1;
    }
    if (!run_sql(path, restore_legacy_local_schema) || !run_sql(path, remove_transcript_schema) || !run_sql(path, R"sql(
        UPDATE config SET value=18 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(path)) || !has_version(path, latest_version) ||
        !run_sql(path, "SELECT id, samples, revision FROM transcript_session")) {
        std::cerr << "Version 18 did not upgrade to the Transcript schema\n";
        return 1;
    }

    const auto remove_local_schema = R"sql(
        DROP INDEX builtin_local_provider;
        DROP TABLE local_model;
        DROP TABLE installed_package;
        DROP TABLE local_model_directory;
        DROP TABLE local_residency_group;
        DROP TABLE excluded_local_model;
        DELETE FROM provider_config WHERE type = 'local-llama';
    )sql";
    if (!run_sql(path, remove_transcript_schema) || !run_sql(path, remove_local_schema) || !run_sql(path, R"sql(
        INSERT INTO provider_config VALUES ('fixture', 'openai-compatible', 'Fixture', 1, 1, 'http://localhost', 1, '{}', '{}');
        INSERT INTO provider_credential VALUES ('fixture', 'fixture-key');
        INSERT INTO model_config VALUES ('fixture', 'fixture-model', 1, 1, '{}', '{}');
        INSERT INTO model_discovery VALUES ('fixture', 'fixture-model', '{}');
        UPDATE config SET value=16 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(path)) || !has_version(path, latest_version) ||
        !run_sql(path, R"sql(
        CREATE TEMP TABLE check_migration(ok INTEGER CHECK(ok=1));
        INSERT INTO check_migration SELECT EXISTS (
            SELECT 1 FROM provider_config AS p
            JOIN provider_credential AS c ON c.provider_id=p.id
            JOIN model_config AS m ON m.provider_id=p.id
            JOIN model_discovery AS d USING (provider_id, model_id)
            WHERE p.id='fixture' AND c.secret='fixture-key' AND d.descriptor='{}'
        );
    )sql")) {
        std::cerr << "Provider migration did not preserve the credentials and catalog\n";
        return 1;
    }

    if (!run_sql(path, remove_transcript_schema) || !run_sql(path, remove_local_schema) || !run_sql(path, R"sql(
        INSERT INTO provider_config VALUES
            ('13cdf252-6665-11ee-8c99-0242ac120002', 'local-llama', 'Old local', 1, 0, '', 1,
                '{"version":1,"data":{"model_file":"/old/One.gguf"}}', '{}'),
            ('23cdf252-6665-11ee-8c99-0242ac120002', 'local-llama', 'Other local', 1, 0, '', 1,
                '{"version":1,"data":{"model_file":"/old/Two.gguf"}}', '{}');
        INSERT INTO model_config VALUES
            ('13cdf252-6665-11ee-8c99-0242ac120002', 'model', 0, 0, '{"name":"Custom"}', '{}');
        UPDATE config SET value=17 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(path)) ||
        !run_sql(path, R"sql(
        CREATE TEMP TABLE check_local(count INTEGER CHECK(count = 2));
        INSERT INTO check_local SELECT count(*) FROM local_model l
        JOIN installed_package i ON i.id = l.package_id
        JOIN model_config m USING(provider_id, model_id)
        JOIN provider_config p ON p.id = l.provider_id
        WHERE l.provider_id = '13cdf252-6665-11ee-8c99-0242ac120002'
          AND json_extract(p.options, '$.data.model_file') IS NULL
          AND ((l.model_id = 'model' AND json_extract(i.components, '$[0].path') = '/old/One.gguf'
            AND NOT m.enabled AND json_extract(m.overrides, '$.name') = 'Custom')
            OR (l.model_id = '23cdf252-6665-11ee-8c99-0242ac120002'
            AND json_extract(i.components, '$[0].path') = '/old/Two.gguf'));
    )sql")) {
        std::cerr << "Version 17 did not migrate the embedded model registrations\n";
        return 1;
    }

    if (!run_sql(path, restore_legacy_local_schema) || !run_sql(path, R"sql(
        INSERT INTO local_model_directory VALUES ('/models');
        INSERT INTO local_model VALUES (
            '13cdf252-6665-11ee-8c99-0242ac120002', 'model',
            '["/models/model-00001-of-00002.gguf","/models/model-00002-of-00002.gguf"]',
            '/models/mmproj.gguf', 1, '/models', 'fingerprint', 'identity', 0,
            '13cdf252-6665-11ee-8c99-0242ac120002', '{"version":1,"data":{"threads":2}}'
        ), (
            '13cdf252-6665-11ee-8c99-0242ac120002', '23cdf252-6665-11ee-8c99-0242ac120002',
            '["/cleanup/model.gguf"]', NULL, 2, NULL, '', '', 1,
            '13cdf252-6665-11ee-8c99-0242ac120002', '{"version":1,"data":{}}'
        );
        UPDATE config SET value=20 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(path)) || !has_version(path, latest_version) ||
        !run_sql(path, R"sql(
        CREATE TEMP TABLE check_packages(count INTEGER CHECK(count = 2));
        INSERT INTO check_packages SELECT count(*) FROM local_model l
        JOIN installed_package i ON i.id = l.package_id
        WHERE i.id != l.model_id AND i.format = 'gguf' AND i.source_repository IS NULL
          AND ((l.model_id = 'model' AND NOT l.runtime_ready AND i.origin = 1 AND i.directory = '/models'
            AND json_array_length(i.components) = 3
            AND json_extract(i.components, '$[0].role') = 'weights'
            AND json_extract(i.components, '$[0].path') = '/models/model-00001-of-00002.gguf'
            AND json_extract(i.components, '$[1].path') = '/models/model-00002-of-00002.gguf'
            AND json_extract(i.components, '$[2].role') = 'projector'
            AND json_extract(i.components, '$[2].path') = '/models/mmproj.gguf'
            AND i.fingerprint = 'fingerprint' AND i.file_identity = 'identity'
            AND json_extract(l.options, '$.data.threads') = 2)
            OR (l.model_id = '23cdf252-6665-11ee-8c99-0242ac120002' AND l.runtime_ready AND i.origin = 2
            AND json_extract(i.components, '$[0].path') = '/cleanup/model.gguf'));
    )sql")) {
        std::cerr << "Version 20 did not preserve the package files and local model bindings\n";
        return 1;
    }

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
    const auto remove_chat_input_schema = R"sql(
        ALTER TABLE conversations DROP COLUMN workflow_instructions;
        DROP INDEX idx_inference_stats_conversation;
        DROP TABLE conversation_alternatives;
        DROP TABLE notes;
        ALTER TABLE conversation_turns DROP COLUMN answer_snapshot;
        ALTER TABLE conversation_turns DROP COLUMN prompt_parts;
        ALTER TABLE conversations DROP COLUMN effort_model;
        ALTER TABLE conversations DROP COLUMN effort_provider;
        ALTER TABLE conversations DROP COLUMN automatic_context;
        ALTER TABLE conversations DROP COLUMN context_mode;
        ALTER TABLE conversations DROP COLUMN locked_context_mode;
        ALTER TABLE assistants DROP COLUMN default_context_mode;
        ALTER TABLE conversations DROP COLUMN translation_helper;
        ALTER TABLE conversations DROP COLUMN context_helper;
        ALTER TABLE conversations DROP COLUMN web_subset;
        ALTER TABLE conversations DROP COLUMN enabled_tools;
    )sql";
    if (!run_sql(retry_path, remove_transcript_schema) || !run_sql(retry_path, remove_local_schema) || !run_sql(retry_path, remove_chat_input_schema) ||
        !run_sql(retry_path, "DROP TABLE assistants; DROP TABLE personalities; DELETE FROM config WHERE key='default_assistant_id'; DROP TABLE web_search_statistics; DROP TABLE conversation_reply_parts; DROP TABLE conversation_turns; DROP TABLE conversations; DROP TABLE inference_statistics; DROP TABLE model_discovery; DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt'); UPDATE config SET value=2 WHERE key='schema_version'") ||
        !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, "SELECT descriptor FROM model_discovery")) {
        std::cerr << "Version 2 did not upgrade to the discovery schema\n";
        return 1;
    }
    if (!run_sql(retry_path, remove_transcript_schema) || !run_sql(retry_path, remove_local_schema) || !run_sql(retry_path, remove_chat_input_schema) ||
        !run_sql(retry_path, "DROP TABLE assistants; DROP TABLE personalities; DELETE FROM config WHERE key='default_assistant_id'; DROP TABLE web_search_statistics; DROP TABLE conversation_reply_parts; DROP TABLE conversation_turns; DROP TABLE conversations; DROP TABLE inference_statistics; DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt'); UPDATE config SET value=3 WHERE key='schema_version'") ||
        !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, "SELECT outcome, cost_amount FROM inference_statistics")) {
        std::cerr << "Version 3 did not upgrade to the inference statistics schema\n";
        return 1;
    }
    if (!run_sql(retry_path, remove_transcript_schema) || !run_sql(retry_path, remove_local_schema) || !run_sql(retry_path, remove_chat_input_schema) ||
        !run_sql(retry_path, R"sql(
        DROP TABLE assistants; DROP TABLE personalities; DELETE FROM config WHERE key='default_assistant_id';
        DROP TABLE web_search_statistics; DROP TABLE conversation_reply_parts; DROP TABLE conversation_turns; DROP TABLE conversations;
        DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt');
        UPDATE config SET value=4 WHERE key='schema_version'
    )sql") || !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, "SELECT id, updated_at FROM conversations")) {
        std::cerr << "Version 4 did not upgrade to the conversation history schema\n";
        return 1;
    }
    if (!run_sql(retry_path, remove_transcript_schema) || !run_sql(retry_path, remove_local_schema) || !run_sql(retry_path, remove_chat_input_schema) ||
        !run_sql(retry_path, R"sql(
        DROP TRIGGER validate_chat_assistant_insert;
        DROP TRIGGER validate_chat_assistant_update;
        DROP TRIGGER protect_chat_assistant;
        DROP INDEX conversation_assistant;
        ALTER TABLE conversations DROP COLUMN last_model_id;
        ALTER TABLE conversations DROP COLUMN last_provider_id;
        ALTER TABLE conversations DROP COLUMN assistant_id;
        DROP TABLE assistants; DROP TABLE personalities; DELETE FROM config WHERE key='default_assistant_id';
        ALTER TABLE conversations DROP COLUMN prompt_mode;
        ALTER TABLE conversation_turns DROP COLUMN tool_rounds;
        INSERT INTO conversations (id, title, updated_at, defaults, root_prompt)
            VALUES ('custom', 'Custom', 0, '{}', 'My prompt'), ('empty', 'Empty', 0, '{}', '');
        DROP TABLE web_search_statistics; DROP TABLE mcp_credentials; DROP TABLE mcp_servers; DROP TABLE tool_grants; DELETE FROM config WHERE key IN ('tool_grant_epoch', 'tool_grant_salt');
        UPDATE config SET value=5 WHERE key='schema_version'
    )sql") || !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, R"sql(
            CREATE TEMP TABLE check_prompts (count INTEGER CHECK(count = 2));
            INSERT INTO check_prompts SELECT count(*) FROM conversations WHERE prompt_mode=2
                AND assistant_id=(SELECT value FROM config WHERE key='default_assistant_id')
                AND ((id='custom' AND root_prompt='My prompt') OR (id='empty' AND root_prompt=''))
        )sql")) {
        std::cerr << "Version 5 did not preserve custom and empty prompts as replacements\n";
        return 1;
    }
    if (!run_sql(retry_path, remove_transcript_schema) || !run_sql(retry_path, remove_local_schema) || !run_sql(retry_path, remove_chat_input_schema) ||
        !run_sql(retry_path, R"sql(
        ALTER TABLE conversations DROP COLUMN last_model_id;
        ALTER TABLE conversations DROP COLUMN last_provider_id;
        UPDATE config SET value=11 WHERE key='schema_version';
        UPDATE conversations SET provider_id='explicit-provider', model_id='explicit-model' WHERE id='custom';
        INSERT INTO conversation_turns (conversation_id, position, execution_id, prompt_id, prompt, reply_id, outcome)
            VALUES ('custom', 0, 'old', 'prompt-0', 'old prompt', 'reply-0', 0),
                   ('custom', 1, 'recent', 'prompt-1', 'new prompt', 'reply-1', 0);
        INSERT INTO inference_statistics (id, execution_id, conversation_id, provider_id, model_id, started_at, outcome)
            VALUES ('stat-0', 'old', 'custom', 'old-provider', 'old-model', 100, 0),
                   ('stat-1', 'recent', 'custom', 'used-provider', 'used-model', 200, 0);
    )sql") || !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, R"sql(
            CREATE TEMP TABLE check_models (count INTEGER CHECK(count = 2));
            INSERT INTO check_models SELECT count(*) FROM conversations
            WHERE (id='custom' AND provider_id='explicit-provider' AND model_id='explicit-model'
                AND last_provider_id='used-provider' AND last_model_id='used-model')
                OR (id='empty' AND last_provider_id IS NULL AND last_model_id IS NULL);
            CREATE TEMP TABLE check_composer (count INTEGER CHECK(count = 2));
            INSERT INTO check_composer SELECT count(*) FROM conversations
                WHERE enabled_tools=63 AND web_subset=3 AND NOT automatic_context
                  AND context_helper IS NULL AND effort_model IS NULL;
        )sql")) {
        std::cerr << "Version 11 did not restore the actual model separately from the explicit choice\n";
        return 1;
    }
    if (!run_sql(retry_path, remove_transcript_schema) || !run_sql(retry_path, remove_local_schema) || !run_sql(retry_path, R"sql(
        ALTER TABLE conversations DROP COLUMN context_mode;
        ALTER TABLE conversations DROP COLUMN locked_context_mode;
        ALTER TABLE assistants DROP COLUMN default_context_mode;
        UPDATE conversations SET automatic_context=1 WHERE id='custom';
        ALTER TABLE conversations DROP COLUMN workflow_instructions;
        UPDATE config SET value=14 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, R"sql(
            CREATE TEMP TABLE check_policy (count INTEGER CHECK(count = 2));
            INSERT INTO check_policy SELECT count(*) FROM conversations
            WHERE (id='custom' AND context_mode=4 AND locked_context_mode=4)
               OR (id='empty' AND context_mode IS NULL AND locked_context_mode IS NULL);
        )sql")) {
        std::cerr << "Version 14 did not migrate the Smart preference and freeze the existing chat\n";
        return 1;
    }
    if (!run_sql(retry_path, remove_transcript_schema) || !run_sql(retry_path, remove_local_schema) || !run_sql(retry_path, R"sql(
        ALTER TABLE conversations DROP COLUMN workflow_instructions;
        UPDATE config SET value=15 WHERE key='schema_version';
    )sql") || !QCoro::waitFor(initialize_database(retry_path)) || !has_version(retry_path, latest_version) ||
        !run_sql(retry_path, R"sql(
            CREATE TEMP TABLE check_workflows (count INTEGER CHECK(count = 2));
            INSERT INTO check_workflows SELECT count(*) FROM conversations WHERE workflow_instructions IS NULL;
        )sql")) {
        std::cerr << "Version 15 did not preserve existing sessions as ordinary chats\n";
        return 1;
    }
    return 0;
}
