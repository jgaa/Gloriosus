#include "inference/http/sse_parser.h"

#include <iostream>
#include <stdexcept>

namespace {
using namespace Qt::Literals::StringLiterals;

using namespace gloriosus::inference::http;

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

void framing()
{
    const QByteArray text =
        "\xef\xbb\xbf: greeting\r\nretry: 25\rretry: 9999999999999999999999999999\n"
        "retry: -9\nunknown:data\n\nevent: unused\r\n\r\n"
        "id: ident\rdata: one:two\ndata:  \xe2\x82\xac\r\n\r\n"
        "event: custom\ndata\n\n"
        "id: bad\0id\r\ndata: \xe2\x82\r\n\n"
        "id\ndata:\n\n"
        "data: \xef\xbb\xbfinside\n\n"
        "data: pending\n"_ba;
    const std::vector<SseEvent> expected{
        {"message", "one:two\n \xe2\x82\xac", "ident"},
        {"custom", "", "ident"},
        {"message", "\xef\xbf\xbd", "ident"},
        {"message", "", ""},
        {"message", "\xef\xbb\xbfinside", ""}
    };
    auto verify = [&](qsizetype split, bool bytes) {
        SseParser parser;
        std::vector<SseEvent> actual;
        auto feed = [&](QByteArrayView view) {
            auto batch = parser.feed(view);
            expect(!batch.failed, "Framing was rejected.");
            actual.insert(actual.end(), batch.events.begin(), batch.events.end());
        };
        if (bytes) {
            for (const auto &byte : text)
                feed(QByteArrayView(&byte, 1));
        } else {
            const QByteArrayView data{text};
            feed(data.first(split));
            feed(data.sliced(split));
        }
        expect(parser.finish() && actual == expected, "SSE framing changed with fragmentation or EOF.");
    };
    for (qsizetype split = 0; split <= text.size(); ++split)
        verify(split, false);
    verify(0, true);
}

void limits()
{
    SseParser parser({8, 6, 2, 32, 2});
    expect(!parser.feed(":1234567\n").failed, "Line limit rejected its boundary.");
    expect(parser.feed(":12345678").failed && parser.feed("\n").failed && !parser.finish(),
           "Oversized line did not put the parser in a persistent failed state.");
    parser.reset();
    expect(!parser.feed("data:ab\ndata:c\ndata:\n\n").failed,
           "Event size limit rejected its boundary.");
    expect(parser.feed("data:ab\ndata:c\ndata:d\n").failed, "Oversized event was accepted.");
    parser.reset();
    expect(parser.feed("id:xy\n").events.empty() && !parser.feed("event:xy\n").failed,
           "ID or type limit rejected its boundary.");
    expect(parser.feed("id:xyz\n").failed, "Oversized retained ID was accepted.");
    parser.reset();
    expect(parser.feed("event:abc\n").failed, "Oversized retained type was accepted.");
    parser.reset();
    auto batch = parser.feed("data\n\ndata\n\ndata\n\n");
    expect(batch.failed && batch.events.size() == 2, "Batch failure lost complete earlier events.");
    parser.reset();
    expect(!parser.feed(QByteArray(32, '\n')).failed, "Chunk limit rejected its boundary.");
    expect(parser.feed(QByteArray(33, '\n')).failed, "Oversized chunk was accepted.");
    parser.reset();
    expect(!parser.feed("data:x").failed && parser.finish() && parser.feed("\n\n").failed,
           "EOF must discard incomplete input and require reset.");
    parser.reset();
    expect(parser.feed("\xef\xbb\xbf:1234567\r\n").events.empty() && parser.finish(),
           "The initial UTF-8 BOM counted toward the line limit.");
}

} // namespace

int main()
{
    try {
        framing();
        limits();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
