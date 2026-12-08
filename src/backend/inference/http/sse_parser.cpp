#include "sse_parser.h"

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <utility>

namespace gloriosus::inference::http {
namespace {

// Replace each invalid UTF-8 maximal subpart. ASCII CR/LF cannot occur inside
// a valid multibyte sequence, so completing a line also completes decoding it.
QByteArray decoded_utf8(QByteArrayView bytes, qsizetype limit, bool &fits)
{
    QByteArray result;
    auto append = [&](QByteArrayView part) {
        if (part.size() > limit - result.size()) {
            fits = false;
            return false;
        }
        result.append(part.data(), part.size());
        return true;
    };

    qsizetype run = 0;
    for (qsizetype i = 0; i < bytes.size();) {
        const auto first = static_cast<unsigned char>(bytes[i]);
        if (first < 0x80) {
            ++i;
            continue;
        }
        int expected = 0;
        if (first >= 0xc2 && first <= 0xf4)
            expected = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
        int valid = 1;
        while (valid < expected && valid < bytes.size() - i) {
            const auto next = static_cast<unsigned char>(bytes[i + valid]);
            const int low = valid == 1 && first == 0xe0 ? 0xa0 :
                            valid == 1 && first == 0xf0 ? 0x90 : 0x80;
            const int high = valid == 1 && first == 0xed ? 0x9f :
                             valid == 1 && first == 0xf4 ? 0x8f : 0xbf;
            if (next < low || next > high)
                break;
            ++valid;
        }
        if (valid != expected) {
            if (!append(bytes.sliced(run, i - run)) || !append("\xef\xbf\xbd"))
                return {};
            run = i + valid;
        }
        i += valid;
    }
    append(bytes.sliced(run));
    return result;
}

} // namespace

SseParser::SseParser() : SseParser(Limits{}) {}

SseParser::SseParser(Limits limits) : limits_{limits}
{
    if (limits.line <= 0 || limits.event <= 0 || limits.field <= 0 ||
        limits.chunk <= 0 || limits.batch <= 0)
        throw std::invalid_argument{"Invalid SSE limits."};
}

SseParser::Batch SseParser::feed(QByteArrayView bytes)
{
    Batch batch;
    if (finished_ || failed_ || bytes.size() > limits_.chunk) {
        failed_ = batch.failed = true;
        return batch;
    }
    for (const char byte : bytes) {
        if (std::exchange(skip_lf_, false) && byte == '\n')
            continue;
        if (byte == '\r' || byte == '\n') {
            skip_lf_ = byte == '\r';
            if (!processLine(batch)) {
                failed_ = batch.failed = true;
                break;
            }
            line_.clear();
        } else {
            // A leading BOM is excluded from the logical line limit.
            const auto allowed = first_line_ && line_.startsWith("\xef\xbb\xbf") ? 3 : 0;
            const bool possible_bom = first_line_ && line_.size() < 3 &&
                QByteArrayView("\xef\xbb\xbf").startsWith(QByteArrayView(line_)) &&
                byte == QByteArrayView("\xef\xbb\xbf")[line_.size()];
            if (line_.size() - allowed >= limits_.line && !possible_bom) {
                failed_ = batch.failed = true;
                break;
            }
            line_.append(byte);
        }
    }
    return batch;
}

bool SseParser::processLine(Batch &batch)
{
    QByteArrayView line(line_);
    if (std::exchange(first_line_, false) && line.startsWith("\xef\xbb\xbf"))
        line = line.sliced(3);
    if (line.size() > limits_.line)
        return false;
    if (line.empty()) {
        if (!data_.isEmpty()) {
            if (std::ssize(batch.events) == limits_.batch)
                return false;
            data_.chop(1);
            batch.events.push_back({type_.isEmpty() ? QByteArray("message") : std::move(type_),
                                    std::exchange(data_, {}), id_});
        }
        type_.clear();
        return true;
    }
    if (line.startsWith(':'))
        return true;

    const auto colon = line.indexOf(':');
    const auto field = colon < 0 ? line : line.first(colon);
    auto value = colon < 0 ? line.last(0) : line.sliced(colon + 1);
    if (value.startsWith(' '))
        value = value.sliced(1);

    bool fits = true;
    if (field == "data") {
        const auto remaining = limits_.event - data_.size();
        if (remaining <= 0)
            return false;
        const auto decoded = decoded_utf8(value, remaining - 1, fits);
        if (fits) {
            data_.append(decoded);
            data_.append('\n');
        }
    } else if (field == "event") {
        type_ = decoded_utf8(value, limits_.field, fits);
    } else if (field == "id" && !value.contains('\0')) {
        id_ = decoded_utf8(value, limits_.field, fits);
    } else if (field == "retry" && !value.empty() && std::ranges::all_of(value, [](char c) {
        return c >= '0' && c <= '9';
    })) {
        quint64 delay = 0;
        // Out-of-range retry values are ignored. This transport never reconnects.
        [[maybe_unused]] const auto parsed = std::from_chars(value.data(), value.data() + value.size(), delay);
    }
    return fits;
}

bool SseParser::finish()
{
    finished_ = true;
    line_.clear();
    data_.clear();
    type_.clear();
    id_.clear();
    return !failed_;
}

void SseParser::reset()
{
    *this = SseParser(limits_);
}

} // namespace gloriosus::inference::http
