#include "chat_request.h"
#include "../../media/attachments.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace gloriosus::inference::openai {
namespace {

void require(bool valid, const char *description)
{
    if (!valid)
        throw std::invalid_argument{description};
}

bool valid_name(const QString &name)
{
    static const QRegularExpression pattern{QStringLiteral(R"(\A[A-Za-z0-9_-]{1,64}\z)")};
    return pattern.match(name).hasMatch();
}

bool valid_id(const QString &name)
{
    return !name.isEmpty() && name.size() <= 256 && name.isValidUtf16() &&
        std::ranges::none_of(name, [](QChar c) { return c.category() == QChar::Other_Control; });
}

void validate_json(const QJsonValue &value, qsizetype &remaining, unsigned depth = 0)
{
    require(depth <= 32 && remaining > 0, "Inference JSON exceeds its structural budget.");
    --remaining;
    if (value.isObject()) {
        const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            require(it.key().size() <= remaining && it.key().isValidUtf16(),
                    "Invalid inference JSON key.");
            remaining -= it.key().size();
            validate_json(it.value(), remaining, depth + 1);
        }
    } else if (value.isArray()) {
        for (const auto &item : value.toArray())
            validate_json(item, remaining, depth + 1);
    } else if (value.isString()) {
        require(value.toString().size() <= remaining && value.toString().isValidUtf16(),
                "Invalid or oversized inference JSON string.");
        remaining -= value.toString().size();
    } else if (value.isDouble()) {
        require(std::isfinite(value.toDouble()), "Invalid inference JSON number.");
    }
}

class Messages {
public:
    Messages(qsizetype remaining, std::stop_token stop) : remaining_{remaining}, stop_{stop} {}

    QJsonObject encode(const Message &message)
    {
        require(!message.content.empty() && message.content.size() <= 256, "Invalid inference message size.");
        if (message.role == Message::Role::Tool)
            return tool_result(message);

        require(outstanding_.isEmpty(), "Tool calls must have correlated results before another message.");
        QString role;
        switch (message.role) {
        case Message::Role::System: role = QStringLiteral("system"); break;
        case Message::Role::User:
            // Provider correlation IDs are unique within each user turn.
            seen_ids_.clear();
            role = QStringLiteral("user");
            break;
        case Message::Role::Assistant: role = QStringLiteral("assistant"); break;
        default: throw std::invalid_argument{"Unsupported inference message role."};
        }
        QString text;
        QJsonArray typed;
        const bool media = ExternalAttachments::present(message);
        QString reasoning;
        QJsonArray calls;
        bool seen_reasoning = false;
        for (const auto &part : message.content) {
            if (const auto *content = std::get_if<TextContent>(&part)) {
                require(calls.isEmpty(), "Text cannot follow tool calls within one Chat Completions message.");
                if (media) {
                    QString value;
                    append(value, content->text);
                    typed.append(QJsonObject{{"type", "text"}, {"text", value}});
                } else {
                    append(text, content->text);
                }
            } else if (const auto *attachment = std::get_if<AttachmentContent>(&part)) {
                require(message.role == Message::Role::User && !seen_reasoning && calls.isEmpty(),
                    "Attachments must be in user messages.");
                const auto expanded = ((attachment->size() + 2) / 3) * 4 + 128;
                require(expanded <= remaining_, "Media and text exceed the inference request size limit.");
                remaining_ -= expanded;
                const auto data = ExternalAttachments::read(*attachment, stop_).toBase64();
                if (attachment->type() == Modality::Image) {
                    typed.append(QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{
                        {"url", QStringLiteral("data:%1;base64,%2").arg(attachment->mimeType(), QString::fromLatin1(data))}}}});
                } else {
                    const auto type = attachment->type() == Modality::Audio
                        ? QStringLiteral("input_audio") : QStringLiteral("input_video");
                    typed.append(QJsonObject{{"type", type}, {type, QJsonObject{{"data", QString::fromLatin1(data)}}}});
                }
            } else if (const auto *thought = std::get_if<ReasoningContent>(&part)) {
                require(message.role == Message::Role::Assistant && text.isEmpty() && calls.isEmpty(),
                        "This reasoning part cannot be encoded in Chat Completions.");
                seen_reasoning = true;
                append(reasoning, thought->text);
            } else if (const auto *call = std::get_if<ToolCallContent>(&part)) {
                require(message.role == Message::Role::Assistant && valid_id(call->callId) &&
                        valid_name(call->name) && !seen_ids_.contains(call->callId),
                        "Invalid inference tool call history.");
                validate_json(call->arguments, remaining_);
                seen_ids_.insert(call->callId);
                outstanding_.insert(call->callId);
                calls.append(QJsonObject{
                    {QStringLiteral("id"), call->callId}, {QStringLiteral("type"), QStringLiteral("function")},
                    {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), call->name},
                        {QStringLiteral("arguments"), QString::fromUtf8(
                            QJsonDocument(call->arguments).toJson(QJsonDocument::Compact))}}}
                });
            } else {
                throw std::invalid_argument{"The provider cannot encode the requested input content."};
            }
        }
        QJsonObject encoded{{QStringLiteral("role"), role}, {QStringLiteral("content"), media ? QJsonValue(typed) : QJsonValue(text)}};
        if (seen_reasoning)
            encoded.insert(QStringLiteral("reasoning_content"), reasoning);
        if (!calls.isEmpty())
            encoded.insert(QStringLiteral("tool_calls"), calls);
        return encoded;
    }

    bool completed() const { return outstanding_.isEmpty(); }
    qsizetype &remaining() { return remaining_; }

private:
    void append(QString &out, const QString &value)
    {
        require(value.size() <= remaining_ && value.isValidUtf16(), "Invalid or oversized inference text.");
        remaining_ -= value.size();
        out += value;
    }

    QJsonObject tool_result(const Message &message)
    {
        const auto *result = std::get_if<ToolResultContent>(&message.content.front());
        require(message.content.size() == 1 && result && outstanding_.remove(result->callId),
                "A tool message must correlate with an outstanding call.");
        require(result->content.size() <= 256, "Invalid tool result size.");
        QString text;
        for (const auto &part : result->content) {
            if (const auto *content = std::get_if<TextContent>(&part)) {
                append(text, content->text);
            } else if (const auto *structured = std::get_if<StructuredContent>(&part)) {
                validate_json(structured->value, remaining_);
                // QJsonDocument serializes arrays/objects only. Wrap a scalar
                // temporarily, then keep the exact JSON value as tool text.
                const QJsonArray array{structured->value};
                auto bytes = QJsonDocument(array).toJson(QJsonDocument::Compact);
                append(text, QString::fromUtf8(bytes.sliced(1, bytes.size() - 2)));
            } else {
                throw std::invalid_argument{"The provider cannot encode this tool result modality."};
            }
        }
        return {{QStringLiteral("role"), QStringLiteral("tool")}, {QStringLiteral("tool_call_id"), result->callId},
                {QStringLiteral("content"), text}};
    }

    qsizetype remaining_;
    std::stop_token stop_;
    QSet<QString> seen_ids_;
    QSet<QString> outstanding_;
};

void encode_options(QJsonObject &body, const InferenceOptions &options)
{
    const auto set_number = [&](const char *key, std::optional<double> value, double lower, double upper) {
        if (!value)
            return;
        require(std::isfinite(*value) && *value >= lower && *value <= upper, "Invalid inference option.");
        body.insert(QLatin1String(key), *value);
    };
    set_number("temperature", options.temperature, 0, 100);
    set_number("top_p", options.top_p, 0, 1);
    set_number("frequency_penalty", options.frequency_penalty, -2, 2);
    set_number("presence_penalty", options.presence_penalty, -2, 2);
    set_number("repeat_penalty", options.repetition_penalty, 0, 100);
    if (options.top_k)
        body.insert(QStringLiteral("top_k"), qint64(*options.top_k));
    require(options.max_output_tokens && *options.max_output_tokens > 0 &&
            *options.max_output_tokens <= 1'000'000, "Invalid inference output token budget.");
    body.insert(QStringLiteral("max_tokens"), qint64(*options.max_output_tokens));
    if (options.seed) {
        require(*options.seed <= quint64(std::numeric_limits<qint64>::max()), "Invalid inference seed.");
        body.insert(QStringLiteral("seed"), qint64(*options.seed));
    }
    if (options.parallel_tool_calls)
        body.insert(QStringLiteral("parallel_tool_calls"), *options.parallel_tool_calls);
    if (options.reasoning) {
        const auto &reasoning = *options.reasoning;
        require(!reasoning.token_budget && !reasoning.enabled, "This provider does not implement these reasoning controls.");
        if (reasoning.provider_effort) {
            require(!reasoning.effort && valid_id(*reasoning.provider_effort) && reasoning.provider_effort->size() <= 64,
                "Invalid provider reasoning effort.");
            body.insert(QStringLiteral("reasoning_effort"), *reasoning.provider_effort);
        } else if (reasoning.effort) {
            const auto index = static_cast<unsigned>(*reasoning.effort);
            constexpr const char *names[]{"none", "minimal", "low", "medium", "high", "xhigh", "max"};
            require(index < std::size(names), "Invalid reasoning effort.");
            body.insert(QStringLiteral("reasoning_effort"), QLatin1String(names[index]));
        }
    }
    // Known, scalar llama-server extensions. No bypass for ordinary request
    // options or arbitrary provider-native tools, headers, destinations or JSON.
    for (auto it = options.extensions.begin(); it != options.extensions.end(); ++it) {
        const auto key = it.key();
        const auto value = it.value();
        if (key == QStringLiteral("min_p") || key == QStringLiteral("typical_p")) {
            set_number(key == QStringLiteral("min_p") ? "min_p" : "typical_p", value.toDouble(-1), 0, 1);
        } else if (key == QStringLiteral("timings_per_token") || key == QStringLiteral("cache_prompt")) {
            require(value.isBool(), "Invalid inference extension.");
            body.insert(key, value);
        } else {
            throw std::invalid_argument{"Unsupported Chat Completions extension."};
        }
    }
}

} // namespace

QJsonObject encode_chat(const InferenceRequest &request, qsizetype max_bytes, std::stop_token stop)
{
    require(request.operation == Operation::Generate && !request.messages.empty() &&
            request.messages.size() <= 1024 && request.continuation.empty() &&
            (request.output.empty() || request.output == std::vector{Modality::Text}),
            "This provider requires a supported Chat Completions request.");
    QJsonArray messages;
    Messages encoder(max_bytes, stop);
    for (const auto &message : request.messages)
        messages.append(encoder.encode(message));
    require(encoder.completed(), "Unresolved tool calls in inference history.");
    const auto stream = request.options.streaming.value_or(false);
    QJsonObject body{{QStringLiteral("model"), request.model.model}, {QStringLiteral("messages"), messages},
                     {QStringLiteral("stream"), stream}};
    if (stream)
        body.insert(QStringLiteral("stream_options"), QJsonObject{{QStringLiteral("include_usage"), true}});
    require(request.tools.size() <= 128, "Too many inference tool declarations.");
    if (!request.tools.empty()) {
        QJsonArray tools;
        QSet<QString> names;
        for (const auto &tool : request.tools) {
            require(valid_name(tool.name) && !names.contains(tool.name) &&
                    tool.description.size() <= 4096 && tool.description.isValidUtf16() &&
                    tool.inputSchema.value(QStringLiteral("type")) == QStringLiteral("object"),
                    "Invalid tool declaration.");
            validate_json(tool.inputSchema, encoder.remaining());
            names.insert(tool.name);
            tools.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), tool.name},
                    {QStringLiteral("description"), tool.description}, {QStringLiteral("parameters"), tool.inputSchema}}}});
        }
        body.insert(QStringLiteral("tools"), tools);
    }
    encode_options(body, request.options);
    return body;
}

} // namespace gloriosus::inference::openai
