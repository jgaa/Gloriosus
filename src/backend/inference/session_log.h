#pragma once

#include <gloriosus/logging.h>

#include <functional>
#include <QString>

namespace gloriosus::inference {

/** Sends sensitive diagnostics to the in-app log and any explicitly opted-in file sink. */
struct SessionLog {
    logfault::Handler *handler = nullptr;
    std::function<bool()> private_data;
    logfault::Handler *file_handler = nullptr;
    std::function<bool()> private_file;

    bool accepts(logfault::LogLevel level) const
    {
        return accepts_in_app(level) || accepts_file(level);
    }

    bool tracePrivateData() const
    {
        return accepts(logfault::LogLevel::TRACE);
    }

    bool fileTraceEnabled() const
    {
        return accepts_file(logfault::LogLevel::TRACE);
    }

    void traceFile(const QString &text) const
    {
        if (fileTraceEnabled())
            file_handler->LogMessage(logfault::Message{text.toStdString(), logfault::LogLevel::TRACE});
    }

    void write(logfault::LogLevel level, const QString &text) const
    {
        const auto in_app = accepts_in_app(level);
        const auto file = accepts_file(level);
        if (!in_app && !file)
            return;
        const auto body = text.toStdString();
        const logfault::Message message{body, level};
        if (in_app)
            handler->LogMessage(message);
        if (file)
            file_handler->LogMessage(message);
    }

    void trace(const QString &label, const QString &text) const
    {
        // Keep entries below the viewer's per-line limit and preserve surrogate pairs.
        for (qsizetype offset = 0; offset < text.size();) {
            auto length = qMin<qsizetype>(2000, text.size() - offset);
            if (text.at(offset + length - 1).isHighSurrogate())
                --length;
            if (length == 0)
                length = 1;
            write(logfault::LogLevel::TRACE, label + QStringLiteral(" [offset %1]: ").arg(offset)
                  + text.sliced(offset, length));
            offset += length;
        }
    }

private:
    bool accepts_in_app(logfault::LogLevel level) const
    {
        return handler && handler->level_ >= level
            && (level != logfault::LogLevel::TRACE || (private_data && private_data()));
    }

    bool accepts_file(logfault::LogLevel level) const
    {
        return file_handler && file_handler->level_ >= level && private_file && private_file();
    }
};

} // namespace gloriosus::inference
