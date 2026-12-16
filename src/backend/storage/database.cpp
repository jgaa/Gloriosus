#include "database.h"
#include "../models/catalog_values.h"

#include <gloriosus/assistant.h>
#include <gloriosus/logging.h>

#include <QCoroFuture>
#include <QDateTime>
#include <QFile>
#include <QUuid>
#include <QPromise>
#include <QThreadPool>

#include <sqlite3.h>

#include <array>
#include <memory>
#include <optional>
#include <utility>

namespace gloriosus::storage {
namespace {

constexpr int busy_timeout_ms = 3000;

// Each entry upgrades its zero-based index to the next schema version.
// Keep released entries intact and append new migrations in order.
constexpr std::array migrations{
    R"sql(
        CREATE TABLE config (
            key TEXT PRIMARY KEY NOT NULL,
            value ANY NOT NULL
        ) STRICT;
    )sql",
    R"sql(
        CREATE TABLE provider_config (
            id TEXT PRIMARY KEY NOT NULL,
            type TEXT NOT NULL,
            name TEXT NOT NULL,
            enabled INTEGER NOT NULL CHECK(enabled IN (0, 1)),
            deployment INTEGER NOT NULL CHECK(deployment IN (1, 2, 3)),
            endpoint TEXT NOT NULL,
            discovery_enabled INTEGER NOT NULL CHECK(discovery_enabled IN (0, 1)),
            options TEXT NOT NULL,
            defaults TEXT NOT NULL
        ) STRICT;
        CREATE TABLE provider_credential (
            provider_id TEXT PRIMARY KEY NOT NULL REFERENCES provider_config(id) ON DELETE CASCADE,
            secret TEXT NOT NULL
        ) STRICT;
        CREATE TABLE model_config (
            provider_id TEXT NOT NULL REFERENCES provider_config(id) ON DELETE CASCADE,
            model_id TEXT COLLATE BINARY NOT NULL,
            enabled INTEGER NOT NULL CHECK(enabled IN (0, 1)),
            manual INTEGER NOT NULL CHECK(manual IN (0, 1)),
            overrides TEXT NOT NULL,
            defaults TEXT NOT NULL,
            PRIMARY KEY (provider_id, model_id)
        ) STRICT;
    )sql",
    R"sql(
        CREATE TABLE model_discovery (
            provider_id TEXT NOT NULL,
            model_id TEXT COLLATE BINARY NOT NULL,
            descriptor TEXT NOT NULL,
            PRIMARY KEY (provider_id, model_id),
            FOREIGN KEY (provider_id, model_id)
                REFERENCES model_config(provider_id, model_id) ON DELETE CASCADE
        ) STRICT;
    )sql",
    R"sql(
        CREATE TABLE inference_statistics (
            id TEXT PRIMARY KEY NOT NULL,
            execution_id TEXT NOT NULL,
            conversation_id TEXT,
            provider_id TEXT NOT NULL,
            model_id TEXT NOT NULL,
            purpose TEXT,
            started_at INTEGER NOT NULL,
            duration_ms INTEGER CHECK(duration_ms >= 0),
            first_token_ms INTEGER CHECK(first_token_ms >= 0),
            input_tokens INTEGER CHECK(input_tokens >= 0),
            output_tokens INTEGER CHECK(output_tokens >= 0),
            total_tokens INTEGER CHECK(total_tokens >= 0),
            reasoning_tokens INTEGER CHECK(reasoning_tokens >= 0),
            cached_input_tokens INTEGER CHECK(cached_input_tokens >= 0),
            cache_write_tokens INTEGER CHECK(cache_write_tokens >= 0),
            cost_amount TEXT,
            cost_currency TEXT,
            prompt_processing_ms INTEGER CHECK(prompt_processing_ms >= 0),
            generation_ms INTEGER CHECK(generation_ms >= 0),
            prompt_tokens_per_second REAL CHECK(prompt_tokens_per_second >= 0),
            generation_tokens_per_second REAL CHECK(generation_tokens_per_second >= 0),
            outcome INTEGER NOT NULL CHECK(outcome IN (0,1,2)),
            metadata TEXT,
            CHECK((cost_amount IS NULL) = (cost_currency IS NULL))
        ) STRICT;
        CREATE INDEX idx_inference_stats_model ON inference_statistics(provider_id, model_id, started_at);
        CREATE INDEX idx_inference_stats_time ON inference_statistics(started_at);
        CREATE INDEX idx_inference_stats_execution ON inference_statistics(execution_id);
    )sql",
    R"sql(
        CREATE TABLE conversations (
            id TEXT PRIMARY KEY NOT NULL,
            title TEXT NOT NULL,
            updated_at INTEGER NOT NULL,
            provider_id TEXT,
            model_id TEXT,
            defaults TEXT NOT NULL,
            root_prompt TEXT NOT NULL,
            context_tokens INTEGER CHECK(context_tokens BETWEEN 1 AND 1000000),
            http_seconds INTEGER CHECK(http_seconds BETWEEN 1 AND 3600),
            answer_seconds INTEGER CHECK(answer_seconds BETWEEN 0 AND 3600),
            CHECK((provider_id IS NULL) = (model_id IS NULL))
        ) STRICT;
        CREATE INDEX idx_conversations_updated ON conversations(updated_at DESC);
        CREATE TABLE conversation_turns (
            conversation_id TEXT NOT NULL REFERENCES conversations(id) ON DELETE CASCADE,
            position INTEGER NOT NULL CHECK(position BETWEEN 0 AND 63),
            execution_id TEXT NOT NULL,
            prompt_id TEXT NOT NULL,
            prompt TEXT NOT NULL,
            reply_id TEXT NOT NULL,
            outcome INTEGER CHECK(outcome IN (0, 1, 2)),
            detail TEXT NOT NULL DEFAULT '',
            PRIMARY KEY(conversation_id, position)
        ) STRICT;
        CREATE TABLE conversation_reply_parts (
            conversation_id TEXT NOT NULL,
            turn INTEGER NOT NULL,
            position INTEGER NOT NULL CHECK(position >= 0),
            reasoning INTEGER NOT NULL CHECK(reasoning IN (0, 1)),
            text TEXT NOT NULL,
            PRIMARY KEY(conversation_id, turn, position),
            FOREIGN KEY(conversation_id, turn) REFERENCES conversation_turns ON DELETE CASCADE
        ) STRICT;
    )sql",
    R"sql(
        ALTER TABLE conversations ADD COLUMN prompt_mode INTEGER NOT NULL DEFAULT 2
            CHECK(prompt_mode IN (0, 1, 2));
    )sql",
    R"sql(
        ALTER TABLE conversation_turns ADD COLUMN tool_rounds TEXT NOT NULL DEFAULT '[]';
    )sql",
    R"sql(
        CREATE TABLE tool_grants (
            digest TEXT PRIMARY KEY NOT NULL CHECK(length(digest) = 64),
            conversation_id TEXT REFERENCES conversations(id) ON DELETE CASCADE
        ) STRICT;
        INSERT INTO config (key, value) VALUES ('tool_grant_epoch', 0), ('tool_grant_salt', lower(hex(randomblob(32))));
    )sql",
    R"sql(
        CREATE TABLE mcp_servers (
            id TEXT PRIMARY KEY NOT NULL,
            config TEXT NOT NULL,
            catalog TEXT NOT NULL
        ) STRICT;
        CREATE TABLE mcp_credentials (
            server_id TEXT PRIMARY KEY NOT NULL REFERENCES mcp_servers(id) ON DELETE CASCADE,
            secret TEXT NOT NULL
        ) STRICT;
    )sql",
    R"sql(
        CREATE TABLE web_search_statistics (
            source_id TEXT NOT NULL,
            timestamp INTEGER NOT NULL,
            success INTEGER NOT NULL CHECK(success IN (0, 1)),
            latency_ms INTEGER NOT NULL CHECK(latency_ms >= 0)
        ) STRICT;
        CREATE INDEX web_search_statistics_source_time ON web_search_statistics(source_id, timestamp);
    )sql",
    R"sql(
        CREATE TABLE personalities (
            id TEXT PRIMARY KEY NOT NULL,
            name TEXT NOT NULL CHECK(length(trim(name)) > 0),
            description TEXT NOT NULL, instructions TEXT NOT NULL,
            created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL
        ) STRICT;
        CREATE TABLE assistants (
            id TEXT PRIMARY KEY NOT NULL,
            name TEXT NOT NULL CHECK(length(trim(name)) > 0),
            description TEXT NOT NULL,
            root_mode INTEGER NOT NULL CHECK(root_mode IN (0,1,2)),
            root_template TEXT NOT NULL, personality_id TEXT NOT NULL,
            provider_id TEXT, model_id TEXT, defaults TEXT NOT NULL,
            created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL,
            CHECK((provider_id IS NULL) = (model_id IS NULL))
        ) STRICT;
        -- SQLite cannot add a populated NOT NULL REFERENCES column. Validate the
        -- relationship with triggers while preserving both transcript tables.
        ALTER TABLE conversations ADD COLUMN assistant_id TEXT NOT NULL DEFAULT '';
        CREATE INDEX conversation_assistant ON conversations(assistant_id);
        CREATE INDEX assistant_personality ON assistants(personality_id);
        CREATE TRIGGER validate_chat_assistant_insert BEFORE INSERT ON conversations
        WHEN NOT EXISTS (SELECT 1 FROM assistants WHERE id=NEW.assistant_id)
        BEGIN SELECT RAISE(ABORT, 'Invalid chat assistant'); END;
        CREATE TRIGGER validate_chat_assistant_update BEFORE UPDATE OF assistant_id ON conversations
        WHEN NOT EXISTS (SELECT 1 FROM assistants WHERE id=NEW.assistant_id)
        BEGIN SELECT RAISE(ABORT, 'Invalid chat assistant'); END;
        CREATE TRIGGER protect_chat_assistant BEFORE DELETE ON assistants
        WHEN EXISTS (SELECT 1 FROM conversations WHERE assistant_id=OLD.id)
          OR EXISTS (SELECT 1 FROM config WHERE key='default_assistant_id' AND value=OLD.id)
        BEGIN SELECT RAISE(ABORT, 'Assistant is referenced'); END;
    )sql",
    R"sql(
        ALTER TABLE conversations ADD COLUMN last_provider_id TEXT;
        ALTER TABLE conversations ADD COLUMN last_model_id TEXT
            CHECK((last_provider_id IS NULL) = (last_model_id IS NULL));
        UPDATE conversations SET (last_provider_id, last_model_id) = (
            SELECT stats.provider_id, stats.model_id
            FROM conversation_turns AS turn
            JOIN inference_statistics AS stats ON stats.execution_id=turn.execution_id
            WHERE turn.conversation_id=conversations.id AND stats.conversation_id=conversations.id
            ORDER BY turn.position DESC, stats.started_at DESC, stats.id DESC LIMIT 1
        );
    )sql",
    R"sql(
        ALTER TABLE conversations ADD COLUMN enabled_tools INTEGER NOT NULL DEFAULT 63 CHECK(enabled_tools BETWEEN 0 AND 63);
        ALTER TABLE conversations ADD COLUMN web_subset INTEGER NOT NULL DEFAULT 3 CHECK(web_subset BETWEEN 1 AND 3);
        ALTER TABLE conversations ADD COLUMN context_helper TEXT;
        ALTER TABLE conversations ADD COLUMN translation_helper TEXT;
        ALTER TABLE conversations ADD COLUMN automatic_context INTEGER NOT NULL DEFAULT 0 CHECK(automatic_context IN (0,1));
        ALTER TABLE conversations ADD COLUMN effort_provider TEXT;
        ALTER TABLE conversations ADD COLUMN effort_model TEXT CHECK((effort_provider IS NULL) = (effort_model IS NULL));
        ALTER TABLE conversation_turns ADD COLUMN answer_snapshot TEXT NOT NULL DEFAULT '{}';
        CREATE TABLE conversation_alternatives (
            conversation_id TEXT NOT NULL,
            turn INTEGER NOT NULL,
            position INTEGER NOT NULL,
            reply_id TEXT NOT NULL,
            execution_id TEXT NOT NULL,
            outcome INTEGER NOT NULL CHECK(outcome IN (0,1,2)),
            detail TEXT NOT NULL,
            tool_rounds TEXT NOT NULL,
            answer_snapshot TEXT NOT NULL,
            parts TEXT NOT NULL,
            PRIMARY KEY(conversation_id, turn, position),
            FOREIGN KEY(conversation_id, turn) REFERENCES conversation_turns ON DELETE CASCADE
        ) STRICT;
        CREATE TABLE notes (
            id TEXT PRIMARY KEY NOT NULL,
            title TEXT NOT NULL,
            markdown TEXT NOT NULL,
            updated_at INTEGER NOT NULL
        ) STRICT;
        CREATE INDEX idx_inference_stats_conversation ON inference_statistics(conversation_id);
    )sql",
    R"sql(
        ALTER TABLE conversation_turns ADD COLUMN prompt_parts TEXT;
    )sql",
    R"sql(
        ALTER TABLE assistants ADD COLUMN default_context_mode INTEGER NOT NULL DEFAULT 0 CHECK(default_context_mode BETWEEN 0 AND 4);
        ALTER TABLE conversations ADD COLUMN context_mode INTEGER CHECK(context_mode BETWEEN 0 AND 4);
        ALTER TABLE conversations ADD COLUMN locked_context_mode INTEGER CHECK(locked_context_mode BETWEEN 0 AND 4);
        UPDATE conversations SET context_mode=4 WHERE automatic_context=1;
        UPDATE conversations SET locked_context_mode=CASE automatic_context WHEN 1 THEN 4 ELSE 0 END
        WHERE EXISTS (SELECT 1 FROM conversation_turns WHERE conversation_id=conversations.id);
    )sql",
    R"sql(
        ALTER TABLE conversations ADD COLUMN workflow_instructions TEXT
            CHECK(workflow_instructions IS NULL OR length(workflow_instructions) <= 16384);
    )sql",
    R"sql(
        CREATE TABLE provider_config_new (
            id TEXT PRIMARY KEY NOT NULL,
            type TEXT NOT NULL,
            name TEXT NOT NULL,
            enabled INTEGER NOT NULL CHECK(enabled IN (0, 1)),
            deployment INTEGER NOT NULL CHECK(deployment IN (0, 1, 2, 3)),
            endpoint TEXT NOT NULL,
            discovery_enabled INTEGER NOT NULL CHECK(discovery_enabled IN (0, 1)),
            options TEXT NOT NULL,
            defaults TEXT NOT NULL
        ) STRICT;
        INSERT INTO provider_config_new SELECT * FROM provider_config;
        DROP TABLE provider_config;
        ALTER TABLE provider_config_new RENAME TO provider_config;
    )sql",

    R"sql(
        CREATE TABLE local_residency_group (
            id TEXT PRIMARY KEY NOT NULL,
            provider_id TEXT NOT NULL REFERENCES provider_config(id) ON DELETE CASCADE,
            name TEXT NOT NULL,
            capacity INTEGER NOT NULL CHECK(capacity > 0),
            idle_seconds INTEGER CHECK(idle_seconds > 0),
            options TEXT NOT NULL DEFAULT '{"version":1,"data":{}}'
        ) STRICT;
        CREATE TABLE local_model_directory (
            path TEXT PRIMARY KEY NOT NULL
        ) STRICT;
        CREATE TABLE excluded_local_model (
            fingerprint TEXT PRIMARY KEY NOT NULL
        ) STRICT;
        CREATE TABLE local_model (
            provider_id TEXT NOT NULL,
            model_id TEXT NOT NULL,
            files TEXT NOT NULL,
            projector TEXT,
            origin INTEGER NOT NULL CHECK(origin BETWEEN 0 AND 2),
            directory TEXT REFERENCES local_model_directory(path),
            fingerprint TEXT NOT NULL DEFAULT '',
            file_identity TEXT NOT NULL DEFAULT '',
            available INTEGER NOT NULL DEFAULT 0 CHECK(available IN (0,1)),
            residency_group TEXT NOT NULL REFERENCES local_residency_group(id),
            options TEXT NOT NULL DEFAULT '{"version":1,"data":{}}',
            PRIMARY KEY(provider_id, model_id),
            FOREIGN KEY(provider_id, model_id) REFERENCES model_config(provider_id, model_id) ON DELETE CASCADE
        ) STRICT;
        CREATE TEMP TABLE old_local AS
            SELECT id AS old_id, first_value(id) OVER (ORDER BY id) AS provider_id,
                row_number() OVER (ORDER BY id) AS position, enabled,
                json_extract(options, '$.data.model_file') AS path
            FROM provider_config WHERE type = 'local-llama';
        INSERT INTO local_residency_group(id, provider_id, name, capacity)
            SELECT provider_id, provider_id, 'Default', 1 FROM old_local WHERE position = 1;
        INSERT OR IGNORE INTO model_config
            SELECT old_id, 'model', enabled, 1, '{"version":1,"data":{}}', '{"version":1,"data":{"extensions":{}}}' FROM old_local WHERE length(path) > 0;
        INSERT INTO model_config
            SELECT o.provider_id, o.old_id, o.enabled AND m.enabled, 1, m.overrides,
                json_patch(p.defaults, m.defaults)
            FROM old_local o JOIN model_config m ON m.provider_id = o.old_id AND m.model_id = 'model'
            JOIN provider_config p ON p.id = o.old_id
            WHERE o.position > 1 AND length(o.path) > 0;
        INSERT INTO model_discovery
            SELECT o.provider_id, o.old_id, d.descriptor
            FROM old_local o JOIN model_discovery d ON d.provider_id = o.old_id AND d.model_id = 'model'
            WHERE o.position > 1 AND length(o.path) > 0;
        INSERT INTO local_model(provider_id, model_id, files, origin, available, residency_group)
            SELECT provider_id, CASE position WHEN 1 THEN 'model' ELSE old_id END,
                json_array(path), 0, 1, provider_id FROM old_local WHERE length(path) > 0;
        UPDATE model_config SET manual = 1,
            enabled = enabled AND (SELECT enabled FROM old_local WHERE position = 1)
            WHERE (provider_id, model_id) IN (SELECT provider_id, model_id FROM local_model WHERE model_id = 'model');
        UPDATE provider_config SET enabled = (SELECT max(enabled) FROM old_local)
            WHERE id IN (SELECT provider_id FROM old_local);
        UPDATE inference_statistics SET (provider_id, model_id) =
            (SELECT provider_id, old_id FROM old_local WHERE old_id = inference_statistics.provider_id)
            WHERE model_id = 'model' AND provider_id IN (SELECT old_id FROM old_local WHERE position > 1 AND length(path) > 0);
        UPDATE conversations SET (provider_id, model_id) =
            (SELECT provider_id, old_id FROM old_local WHERE old_id = conversations.provider_id)
            WHERE model_id = 'model' AND provider_id IN (SELECT old_id FROM old_local WHERE position > 1 AND length(path) > 0);
        UPDATE assistants SET (provider_id, model_id) =
            (SELECT provider_id, old_id FROM old_local WHERE old_id = assistants.provider_id)
            WHERE model_id = 'model' AND provider_id IN (SELECT old_id FROM old_local WHERE position > 1 AND length(path) > 0);
        UPDATE conversations SET (effort_provider, effort_model) =
            (SELECT provider_id, old_id FROM old_local WHERE old_id = conversations.effort_provider)
            WHERE effort_model = 'model' AND effort_provider IN (SELECT old_id FROM old_local WHERE position > 1 AND length(path) > 0);
        UPDATE conversations SET (last_provider_id, last_model_id) =
            (SELECT provider_id, old_id FROM old_local WHERE old_id = conversations.last_provider_id)
            WHERE last_model_id = 'model' AND last_provider_id IN (SELECT old_id FROM old_local WHERE position > 1 AND length(path) > 0);
        DELETE FROM model_discovery WHERE provider_id IN (SELECT old_id FROM old_local WHERE position > 1);
        DELETE FROM model_config WHERE provider_id IN (SELECT old_id FROM old_local WHERE position > 1);
        DELETE FROM provider_credential WHERE provider_id IN (SELECT old_id FROM old_local);
        DELETE FROM provider_config WHERE id IN (SELECT old_id FROM old_local WHERE position > 1);
        UPDATE provider_config SET options = json_remove(options, '$.data.model_file'), discovery_enabled = 1
            WHERE type = 'local-llama';
        DROP TABLE old_local;
        CREATE UNIQUE INDEX builtin_local_provider ON provider_config(type) WHERE type = 'local-llama';
    )sql",

    R"sql(
        CREATE TABLE transcript_session (
            id TEXT PRIMARY KEY, title TEXT NOT NULL, samples INTEGER NOT NULL DEFAULT 0,
            elapsed INTEGER NOT NULL DEFAULT 0, revision INTEGER NOT NULL DEFAULT 0,
            completed INTEGER NOT NULL DEFAULT 0, settings TEXT NOT NULL DEFAULT '',
            language TEXT NOT NULL DEFAULT '', edited TEXT, archived INTEGER NOT NULL DEFAULT 0
        ) STRICT;
        CREATE TABLE transcript_pcm (
            session TEXT NOT NULL REFERENCES transcript_session(id) ON DELETE CASCADE,
            segment INTEGER NOT NULL, samples INTEGER NOT NULL,
            PRIMARY KEY(session, segment)
        ) STRICT;
        CREATE TABLE transcript_boundary (
            session TEXT NOT NULL REFERENCES transcript_session(id) ON DELETE CASCADE,
            offset INTEGER NOT NULL, kind INTEGER NOT NULL, removed INTEGER NOT NULL,
            PRIMARY KEY(session, offset, kind)
        ) STRICT;
        CREATE TABLE transcript_range (
            session TEXT NOT NULL REFERENCES transcript_session(id) ON DELETE CASCADE,
            end_sample INTEGER NOT NULL, source_revision INTEGER NOT NULL,
            language TEXT NOT NULL, segments TEXT NOT NULL,
            PRIMARY KEY(session, end_sample)
        ) STRICT;
        CREATE TABLE transcript_format (
            session TEXT NOT NULL REFERENCES transcript_session(id) ON DELETE CASCADE,
            settings TEXT NOT NULL, block INTEGER NOT NULL, text TEXT NOT NULL, rejected INTEGER NOT NULL,
            PRIMARY KEY(session, block)
        ) STRICT;
    )sql",

    R"sql(
        CREATE TABLE transcript_import (
            session TEXT PRIMARY KEY REFERENCES transcript_session(id) ON DELETE CASCADE,
            samples INTEGER NOT NULL CHECK(samples >= 0),
            elapsed INTEGER NOT NULL CHECK(elapsed >= samples),
            revision INTEGER NOT NULL CHECK(revision >= 0),
            created INTEGER NOT NULL CHECK(created IN (0, 1)),
            CHECK(created = 0 OR (samples = 0 AND elapsed = 0 AND revision = 0))
        ) STRICT;
    )sql",

    R"sql(
        CREATE TABLE installed_package (
            id TEXT PRIMARY KEY NOT NULL,
            name TEXT NOT NULL,
            format TEXT NOT NULL CHECK(length(format) > 0),
            architecture TEXT NOT NULL DEFAULT '',
            quantization TEXT NOT NULL DEFAULT '',
            origin INTEGER NOT NULL CHECK(origin BETWEEN 0 AND 2),
            source_repository TEXT,
            source_entry TEXT,
            source_revision TEXT,
            source_variant TEXT,
            components TEXT NOT NULL CHECK(length(components) > 2),
            directory TEXT REFERENCES local_model_directory(path),
            fingerprint TEXT NOT NULL DEFAULT '',
            file_identity TEXT NOT NULL DEFAULT '',
            reference_revision INTEGER NOT NULL DEFAULT 0
        ) STRICT;

        ALTER TABLE local_model ADD COLUMN package_id TEXT;
        UPDATE local_model SET package_id = lower(hex(randomblob(4)) || '-' || hex(randomblob(2))
            || '-4' || substr(hex(randomblob(2)), 2) || '-8' || substr(hex(randomblob(2)), 2)
            || '-' || hex(randomblob(6)));

        INSERT INTO installed_package(id, name, format, architecture, origin, components, directory,
            fingerprint, file_identity)
        SELECT l.package_id, COALESCE(json_extract(d.descriptor, '$.data.name'), ''), 'gguf',
            COALESCE(json_extract(d.descriptor, '$.data.metadata.architecture'), ''), l.origin,
            CASE WHEN l.projector IS NULL THEN components ELSE
                json_insert(components, '$[#]', json_object('role', 'projector', 'path', l.projector)) END,
            l.directory, l.fingerprint, l.file_identity
        FROM (
            SELECT l.*, (SELECT json_group_array(json_object('role', 'weights', 'path', value))
                FROM (SELECT value FROM json_each(l.files) ORDER BY key)) AS components
            FROM local_model l
        ) l LEFT JOIN model_discovery d USING (provider_id, model_id);

        CREATE TABLE local_model_new (
            provider_id TEXT NOT NULL,
            model_id TEXT NOT NULL,
            package_id TEXT NOT NULL UNIQUE REFERENCES installed_package(id) ON DELETE CASCADE,
            runtime_ready INTEGER NOT NULL DEFAULT 0 CHECK(runtime_ready IN (0,1)),
            residency_group TEXT NOT NULL REFERENCES local_residency_group(id),
            options TEXT NOT NULL DEFAULT '{"version":1,"data":{}}',
            PRIMARY KEY(provider_id, model_id),
            FOREIGN KEY(provider_id, model_id) REFERENCES model_config(provider_id, model_id) ON DELETE CASCADE
        ) STRICT;
        INSERT INTO local_model_new SELECT provider_id, model_id, package_id, available, residency_group, options
            FROM local_model;
        DROP TABLE local_model;
        ALTER TABLE local_model_new RENAME TO local_model;

        CREATE INDEX installed_package_fingerprint ON installed_package(fingerprint);
        CREATE INDEX installed_package_file_identity ON installed_package(file_identity);
    )sql",
    R"sql( -- 22: model acquisition jobs and their durable control state.
        CREATE TABLE IF NOT EXISTS model_download_job (
            id TEXT PRIMARY KEY NOT NULL,
            repository TEXT NOT NULL,
            entry TEXT NOT NULL,
            revision TEXT NOT NULL,
            variant TEXT NOT NULL,
            state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 7),
            sequence INTEGER NOT NULL DEFAULT 0,
            installed TEXT,
            error TEXT NOT NULL DEFAULT '',
            checksums_missing INTEGER NOT NULL DEFAULT 0 CHECK(checksums_missing IN (0, 1)),
            runtime_provider TEXT,
            runtime_model TEXT,
            binding_error TEXT NOT NULL DEFAULT '',
            commit_started INTEGER NOT NULL DEFAULT 0 CHECK(commit_started IN (0, 1)),
            existing_only INTEGER NOT NULL DEFAULT 0 CHECK(existing_only IN (0, 1)),
            bytes_received INTEGER NOT NULL DEFAULT 0,
            bytes_total INTEGER
        ) STRICT;
        CREATE UNIQUE INDEX IF NOT EXISTS model_download_pending
            ON model_download_job(repository, entry, revision, variant) WHERE state NOT IN (5, 7);
    )sql",
};
constexpr int current_version = migrations.size();

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

bool check(const char *stage, int code, int expected = SQLITE_OK)
{
    if (code == expected)
        return true;
    LFLOG_TRACE << "SQLite initialize: " << stage << " failed, expected SQLite code "
                << expected << ", observed " << code;
    return false;
}

bool execute(sqlite3 *db, const char *sql, const char *stage)
{
    return check(stage, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

Statement prepare(sqlite3 *db, const char *sql, const char *stage)
{
    sqlite3_stmt *raw = nullptr;
    const auto code = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    Statement statement{raw, sqlite3_finalize};
    if (!check(stage, code))
        return {nullptr, sqlite3_finalize};
    return statement;
}

std::optional<sqlite3_int64> read_version(sqlite3 *db)
{
    const auto schema = prepare(db, R"sql(
        SELECT name = 'config' AND type = 'table'
        FROM main.sqlite_schema
        ORDER BY name = 'config' DESC
        LIMIT 1
    )sql", "prepare schema inspection");
    if (!schema)
        return std::nullopt;
    const auto code = sqlite3_step(schema.get());
    if (code == SQLITE_DONE)
        return 0;
    if (!check("inspect schema", code, SQLITE_ROW))
        return std::nullopt;
    if (sqlite3_column_int(schema.get(), 0) != 1) {
        LFLOG_TRACE << "SQLite initialize: expected an empty schema or a config table, "
                    << "observed a nonempty schema without a config table (SQLite code " << code << ')';
        return std::nullopt;
    }

    const auto version = prepare(db, "SELECT value FROM main.config WHERE key = 'schema_version'",
                                 "prepare schema version read");
    if (!version)
        return std::nullopt;
    if (!check("read schema version row", sqlite3_step(version.get()), SQLITE_ROW))
        return std::nullopt;
    const auto type = sqlite3_column_type(version.get(), 0);
    if (type != SQLITE_INTEGER) {
        LFLOG_TRACE << "SQLite initialize: expected an integer schema version, observed SQLite type " << type;
        return std::nullopt;
    }
    const auto observed = sqlite3_column_int64(version.get(), 0);
    if (!check("validate exactly one schema version row", sqlite3_step(version.get()), SQLITE_DONE))
        return std::nullopt;
    if (observed < 1 || observed > current_version) {
        LFLOG_TRACE << "SQLite initialize: expected schema version 1 through " << current_version
                    << ", observed " << observed;
        return std::nullopt;
    }
    return observed;
}

bool write_version(sqlite3 *db, int version)
{
    const auto update = prepare(db, R"sql(
        INSERT INTO main.config (key, value) VALUES ('schema_version', ?)
        ON CONFLICT(key) DO UPDATE SET value = excluded.value
    )sql", "prepare schema version write");
    return update &&
        check("bind schema version", sqlite3_bind_int(update.get(), 1, version)) &&
        check("write schema version", sqlite3_step(update.get()), SQLITE_DONE);
}

bool ensure_default_assistant(sqlite3 *db)
{
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces).toUtf8();
    const auto create = prepare(db, R"sql(
        INSERT INTO assistants(id, name, description, root_mode, root_template, personality_id,
            provider_id, model_id, defaults, created_at, updated_at)
        SELECT ?1, 'Zen', '', 0, '', ?4,
               NULL, NULL, ?2,
               ?3, ?3
        WHERE NOT EXISTS (
            SELECT 1 FROM config JOIN assistants ON assistants.id=config.value
            WHERE config.key='default_assistant_id')
    )sql", "prepare default assistant");
    const auto defaults = catalog::encode(InferenceOptions{}).toUtf8();
    const auto neutral = assistant::neutral_id.value.toString(QUuid::WithoutBraces).toUtf8();
    if (!create || !check("bind default assistant", sqlite3_bind_text(create.get(), 1, id.constData(),
            id.size(), SQLITE_TRANSIENT)) ||
            !check("bind default assistant options", sqlite3_bind_text(create.get(), 2, defaults.constData(),
                defaults.size(), SQLITE_TRANSIENT)) ||
            !check("bind default assistant timestamp", sqlite3_bind_int64(create.get(), 3, QDateTime::currentMSecsSinceEpoch())) ||
            !check("bind neutral personality", sqlite3_bind_text(create.get(), 4, neutral.constData(),
                neutral.size(), SQLITE_TRANSIENT)) ||
            !check("ensure default assistant", sqlite3_step(create.get()), SQLITE_DONE))
        return false;
    if (sqlite3_changes(db)) {
        const auto designate = prepare(db, R"sql(
            INSERT INTO config(key,value) VALUES ('default_assistant_id',?)
            ON CONFLICT(key) DO UPDATE SET value=excluded.value
        )sql", "prepare default assistant designation");
        if (!designate || !check("bind default assistant designation", sqlite3_bind_text(designate.get(),
                1, id.constData(), id.size(), SQLITE_TRANSIENT)) ||
                !check("designate default assistant", sqlite3_step(designate.get()), SQLITE_DONE))
            return false;
    }
    return execute(db, R"sql(
        UPDATE conversations SET assistant_id=(SELECT value FROM config WHERE key='default_assistant_id')
        WHERE assistant_id=''
    )sql", "backfill chat assistants");
}

bool migrate(const QString &path)
{
    sqlite3 *raw = nullptr;
    const auto code = sqlite3_open_v2(path.toUtf8().constData(), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_EXRESCODE, nullptr);
    // Closing this connection also rolls back an unfinished transaction on any failure path.
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{raw, sqlite3_close};
    if (!check("open database", code))
        return false;
    const auto readonly = sqlite3_db_readonly(raw, "main");
    if (readonly != 0) {
        LFLOG_TRACE << "SQLite initialize: expected a writable database, sqlite3_db_readonly returned "
                    << readonly;
        return false;
    }
    if (!check("set busy timeout", sqlite3_busy_timeout(raw, busy_timeout_ms)) ||
        !check("disable trusted schema", sqlite3_db_config(raw, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr)) ||
        !check("enable defensive mode", sqlite3_db_config(raw, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr)) ||
        // The provider table rebuild must preserve dependent rows. Verify every
        // foreign key before committing the schema transaction.
        !execute(raw, "PRAGMA foreign_keys = OFF", "prepare table rebuild") ||
        !execute(raw, "BEGIN IMMEDIATE", "begin migration transaction"))
        return false;

    const auto version = read_version(raw);
    if (!version)
        return false;
    // Protect both new and existing profile databases before catalog credentials can be stored.
    QFile file(path);
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        LFLOG_TRACE << "SQLite initialize: secure database permissions failed, Qt file error " << file.error();
        return false;
    }
    if (*version != current_version)
        LFLOG_DEBUG << "Migrating SQLite schema from " << *version << " to " << current_version;
    for (auto from = static_cast<int>(*version); from < current_version; ++from) {
        if (!execute(raw, migrations[from], "execute schema migration") || !write_version(raw, from + 1)) {
            LFLOG_TRACE << "SQLite initialize: migration from " << from << " to " << from + 1 << " failed";
            return false;
        }
    }
    if (!ensure_default_assistant(raw))
        return false;
#ifdef GLORIOSUS_LOCAL_LLAMA
    if (!execute(raw, R"sql(
        INSERT INTO provider_config(id, type, name, enabled, deployment, endpoint, discovery_enabled, options, defaults)
        SELECT '81ea970b-a92a-44c6-8168-dabd24853eab', 'local-llama', 'Embedded llama',
            1, 0, '', 1, '{"version":1,"data":{}}', '{"version":1,"data":{"extensions":{}}}'
        WHERE NOT EXISTS (SELECT 1 FROM provider_config WHERE type = 'local-llama');
        INSERT OR IGNORE INTO local_residency_group(id, provider_id, name, capacity)
            SELECT id, id, 'Default', 1 FROM provider_config WHERE type = 'local-llama';
    )sql", "provision built-in local provider"))
        return false;
#endif
    const auto foreign_keys = prepare(raw, "PRAGMA foreign_key_check", "verify migration foreign keys");
    if (!foreign_keys || !check("verify migration foreign keys", sqlite3_step(foreign_keys.get()), SQLITE_DONE) ||
        !execute(raw, "COMMIT", "commit migration transaction"))
        return false;
    LFLOG_DEBUG << "SQLite schema version " << current_version << " is ready";
    return true;
}

} // namespace

QCoro::Task<bool> initialize_database(QString database_path)
{
    QPromise<bool> result;
    const auto future = result.future();
    result.start();
    QThreadPool::globalInstance()->start(
        [path = std::move(database_path), result = std::move(result)]() mutable {
            result.addResult(migrate(path));
            result.finish();
        });
    co_return co_await future;
}

} // namespace gloriosus::storage
