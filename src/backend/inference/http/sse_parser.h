#pragma once

#include <QByteArray>

#include <vector>

namespace gloriosus::inference::http {

struct SseEvent {
    QByteArray type;
    QByteArray data;
    QByteArray id;
    bool operator==(const SseEvent &) const = default;
};

/** @brief Bounded SSE framing with owning UTF-8 output. No HTTP or provider semantics. */
class SseParser {
public:
    struct Limits {
        qsizetype line = 128 * 1024;
        qsizetype event = 256 * 1024;
        qsizetype field = 4096;
        qsizetype chunk = 8192;
        qsizetype batch = 2048;
    };
    struct Batch {
        std::vector<SseEvent> events; ///< Complete events before any failure in this feed.
        bool failed = false;
    };

    SseParser();
    explicit SseParser(Limits limits);
    Batch feed(QByteArrayView bytes);

    /** @brief Discard unfinished input at EOF. Return false after a parser failure.
     *  After finish or failure, reset is required before accepting further input.
     */
    bool finish();
    void reset();

private:
    bool processLine(Batch &batch);

    Limits limits_;
    QByteArray line_;
    QByteArray data_;
    QByteArray type_;
    QByteArray id_;
    bool first_line_ = true;
    bool skip_lf_ = false;
    bool failed_ = false;
    bool finished_ = false;
};

} // namespace gloriosus::inference::http
