#pragma once

#include <gloriosus/logging.h>

#include <QCoroFuture>
#include <QPromise>
#include <QThreadPool>

#include <sqlite3.h>

#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace gloriosus::storage {

inline void check(const char *operation, const char *stage, int code, int expected = SQLITE_OK)
{
    if (code != expected) {
        LFLOG_ERROR << "SQLite backend storage: " << operation << ", " << stage
                    << " expected SQLite code " << expected << ", observed " << code;
        throw std::runtime_error{"The profile database could not be accessed. See logs for details."};
    }
}

class Statement {
public:
    Statement(sqlite3 *db, const char *sql, const char *operation) : operation_{operation}
    {
        sqlite3_stmt *raw = nullptr;
        const auto code = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
        statement_.reset(raw);
        check(operation_, "prepare statement", code);
    }

    void bind(int index, const QString &value)
    {
        const auto bytes = value.toUtf8();
        check(operation_, "bind text", sqlite3_bind_text64(statement_.get(), index,
            bytes.constData(), bytes.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }

    void bind(int index, std::nullptr_t)
    {
        check(operation_, "bind NULL", sqlite3_bind_null(statement_.get(), index));
    }

    template<class T>
    void bind(int index, const std::optional<T> &value)
    {
        if (value)
            bind(index, *value);
        else
            bind(index, nullptr);
    }

    void bind(int index, qint64 value)
    {
        check(operation_, "bind 64-bit integer", sqlite3_bind_int64(statement_.get(), index, value));
    }

    void bind(int index, double value)
    {
        check(operation_, "bind real", sqlite3_bind_double(statement_.get(), index, value));
    }

    void bind(int index, int value)
    {
        check(operation_, "bind integer", sqlite3_bind_int(statement_.get(), index, value));
    }

    bool next()
    {
        const auto code = sqlite3_step(statement_.get());
        if (code == SQLITE_DONE)
            return false;
        check(operation_, "read row", code, SQLITE_ROW);
        return true;
    }

    void write()
    {
        check(operation_, "write row", sqlite3_step(statement_.get()), SQLITE_DONE);
    }

    QString text(int column) const
    {
        const auto data = sqlite3_column_text(statement_.get(), column);
        const auto length = sqlite3_column_bytes(statement_.get(), column);
        const QByteArray bytes(reinterpret_cast<const char *>(data), length);
        const auto value = QString::fromUtf8(bytes);
        if (!data || value.toUtf8() != bytes) {
            LFLOG_ERROR << "SQLite backend storage: " << operation_ << ", invalid text in result column " << column;
            throw std::runtime_error{"Invalid profile database text."};
        }
        return value;
    }

    int integer(int column) const
    {
        return sqlite3_column_int(statement_.get(), column);
    }

    qint64 integer64(int column) const
    {
        return sqlite3_column_int64(statement_.get(), column);
    }

    bool isNull(int column) const { return sqlite3_column_type(statement_.get(), column) == SQLITE_NULL; }

private:
    const char *operation_;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement_{nullptr, sqlite3_finalize};
};

class Database {
public:
    Database(const QString &path, const char *operation) : operation_{operation}
    {
        sqlite3 *raw = nullptr;
        const auto code = sqlite3_open_v2(path.toUtf8().constData(), &raw,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_EXRESCODE, nullptr);
        db_.reset(raw);
        check(operation_, "open database", code);
        sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, 1024 * 1024);
        check(operation_, "set busy timeout", sqlite3_busy_timeout(raw, 3000));
        check(operation_, "disable trusted schema", sqlite3_db_config(raw, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr));
        check(operation_, "enable defensive mode", sqlite3_db_config(raw, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr));
        execute("PRAGMA foreign_keys = ON", "enable foreign keys");
    }

    template<class... Args>
    Statement prepare(const char *sql, const Args &...values)
    {
        Statement statement{db_.get(), sql, operation_};
        [[maybe_unused]] int index = 0;
        (statement.bind(++index, values), ...);
        return statement;
    }

    template<class... Args>
    void write(const char *sql, const Args &...values)
    {
        auto statement = prepare(sql, values...);
        statement.write();
    }

    void execute(const char *sql, const char *stage)
    {
        check(operation_, stage, sqlite3_exec(db_.get(), sql, nullptr, nullptr, nullptr));
    }

    int changes() const { return sqlite3_changes(db_.get()); }

private:
    const char *operation_;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};
};

enum class Access { Read, Write };

template<class Function>
QCoro::Task<std::invoke_result_t<Function, Database &>> database_task(
    QString path, const char *operation, Access access, Function function)
{
    using Result = std::invoke_result_t<Function, Database &>;
    using Value = std::conditional_t<std::is_void_v<Result>, std::monostate, Result>;
    QPromise<Value> promise;
    const auto future = promise.future();
    promise.start();
    QThreadPool::globalInstance()->start(
        [path = std::move(path), operation, access, function = std::move(function),
         promise = std::move(promise)]() mutable {
            try {
                Database db{path, operation};
                if (access == Access::Write) {
                    db.execute("PRAGMA secure_delete = ON", "enable secure deletion");
                    db.execute("BEGIN IMMEDIATE", "begin write transaction");
                }
                Value value;
                if constexpr (std::is_void_v<Result>)
                    function(db);
                else
                    value = function(db);
                if (access == Access::Write) {
                    db.execute("COMMIT", "commit write transaction");
                    LFLOG_DEBUG << "Database: completed " << operation;
                }
                promise.addResult(std::move(value));
            } catch (...) {
                LFLOG_ERROR << "Database operation failed: " << operation;
                promise.setException(std::current_exception());
            }
            promise.finish();
        });
    if constexpr (std::is_void_v<Result>)
        co_await future;
    else
        co_return co_await future;
}

} // namespace gloriosus::storage
