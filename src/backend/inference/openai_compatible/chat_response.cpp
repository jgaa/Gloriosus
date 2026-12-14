#include "chat_response.h"

#include "../accounting.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace gloriosus::inference::openai {
namespace {

void require(bool valid, const char *description)
{
    if (!valid)
        throw std::runtime_error{description};
}

QString string(const QJsonObject &object, const char *key)
{
    const auto value = object.value(QLatin1String(key));
    if (value.isNull() || value.isUndefined())
        return {};
    require(value.isString() && value.toString().isValidUtf16(), "Invalid inference response text.");
    return value.toString();
}

std::optional<quint64> count(const QJsonObject &object, const char *key)
{
    const auto number = object.value(QLatin1String(key)).toInteger(-1);
    if (number >= 0)
        return quint64(number);
    return std::nullopt;
}

std::optional<double> rate(const QJsonObject &object, const char *key)
{
    const auto number = object.value(QLatin1String(key)).toDouble(-1);
    if (std::isfinite(number) && number >= 0)
        return number;
    return std::nullopt;
}

std::optional<std::chrono::milliseconds> timing(const QJsonObject &object, const char *key)
{
    if (const auto value = rate(object, key); value && *value <= 1e12)
        return std::chrono::milliseconds{qint64(std::llround(*value))};
    return std::nullopt;
}

void apply_llama_timings(InferenceStatistics &result, const QJsonObject &performance)
{
    // llama-server timings are a separate wire extension. prompt_n reports
    // newly processed tokens, not inclusive prompt usage.
    if (!result.usage.cachedTokens)
        result.usage.cachedTokens = count(performance, "cache_n");
    if (!result.usage.outputTokens)
        result.usage.outputTokens = count(performance, "predicted_n");
    result.prompt_processing_time = timing(performance, "prompt_ms");
    result.generation_time = timing(performance, "predicted_ms");
    result.prompt_tokens_per_second = rate(performance, "prompt_per_second");
    result.generation_tokens_per_second = rate(performance, "predicted_per_second");
    if (const auto draft = count(performance, "draft_n"))
        result.provider_metadata.insert(QStringLiteral("draft_tokens"), qint64(*draft));
    if (const auto accepted = count(performance, "draft_n_accepted"))
        result.provider_metadata.insert(QStringLiteral("accepted_draft_tokens"), qint64(*accepted));
}

InferenceStatistics statistics(const QJsonObject &frame)
{
    InferenceStatistics result;
    const auto usage = frame.value(QStringLiteral("usage")).toObject();
    const auto input = usage.value(QStringLiteral("prompt_tokens_details")).toObject();
    const auto output = usage.value(QStringLiteral("completion_tokens_details")).toObject();
    const auto performance = frame.value(QStringLiteral("timings")).toObject();
    result.usage.inputTokens = count(usage, "prompt_tokens");
    result.usage.outputTokens = count(usage, "completion_tokens");
    result.usage.total_tokens = count(usage, "total_tokens");
    result.usage.cachedTokens = count(input, "cached_tokens");
    result.usage.cache_write_tokens = count(input, "cache_write_tokens");
    result.usage.reasoning_tokens = count(output, "reasoning_tokens");

    apply_llama_timings(result, performance);

    // The base OpenAI wire format has no monetary field. Only a compatible
    // extension supplying both currency and exact decimal text can be retained.
    auto monetary = usage.value(QStringLiteral("cost")).toObject();
    if (monetary.isEmpty())
        monetary = frame.value(QStringLiteral("cost")).toObject();
    const InferenceCost cost{monetary.value(QStringLiteral("currency")).toString(),
                             monetary.value(QStringLiteral("amount")).toString()};
    if (valid_cost(cost))
        result.cost = cost;
    return result;
}

InferenceResult::FinishReason finish_reason(const QString &native)
{
    using Reason = InferenceResult::FinishReason;
    if (native == QStringLiteral("stop"))
        return Reason::Completed;
    if (native == QStringLiteral("tool_calls") || native == QStringLiteral("function_call"))
        return Reason::ToolCalls;
    if (native == QStringLiteral("length"))
        return Reason::OutputLimit;
    if (native == QStringLiteral("content_filter"))
        return Reason::ContentFiltered;
    return Reason::Other;
}

} // namespace

ChatResponse::ChatResponse(const InferenceRequest &request, IInferenceEventSink &sink, std::stop_token cancellation)
    : model_{request.model.model}, streaming_{request.options.streaming.value_or(false)},
      sink_{sink}, cancellation_{cancellation}
{
    for (const auto &tool : request.tools)
        tools_.insert(tool.name);
}

QCoro::Task<void> ChatResponse::publish(quint64 part, InferenceEvent::Payload payload)
{
    co_await sink_.publish(InferenceEvent{part, std::move(payload)}, cancellation_);
}

QCoro::Task<void> ChatResponse::consume(QByteArray chunk)
{
    if (!streaming_) {
        json_.append(chunk);
        co_return;
    }
    auto batch = parser_.feed(chunk);
    for (const auto &event : batch.events) {
        require(!terminal_ && event.type == "message", "Unexpected event from the inference provider.");
        if (event.data == "[DONE]")
            terminal_ = true;
        else
            co_await json(event.data);
    }
    require(!batch.failed, "The inference event stream exceeded a framing limit.");
}

QCoro::Task<void> ChatResponse::json(QByteArrayView bytes)
{
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(QByteArray::fromRawData(bytes.data(), bytes.size()), &error);
    require(error.error == QJsonParseError::NoError && document.isObject(), "Invalid JSON from the inference server.");
    const auto object = document.object();
    const auto model = string(object, "model");
    require(model.isEmpty() || model == model_, "The inference server reported an unexpected model.");

    if (object.contains(QStringLiteral("usage")) || object.contains(QStringLiteral("timings")) ||
        object.contains(QStringLiteral("cost"))) {
        const auto snapshot = statistics(object);
        merge_statistics(result_.statistics, snapshot);
        co_await publish(0, snapshot);
    }
    const auto failure = object.value(QStringLiteral("error"));
    require(failure.isUndefined() || failure.isNull(), "The inference server reported an error.");
    const auto choices = object.value(QStringLiteral("choices"));
    require(choices.isArray() && choices.toArray().size() <= 1, "Invalid inference choices.");
    const auto list = choices.toArray();
    if (!list.isEmpty()) {
        require(list.first().isObject(), "Invalid inference choice.");
        co_await choice(list.first().toObject());
    }
}

QCoro::Task<void> ChatResponse::choice(QJsonObject value)
{
    const auto index = value.value(QStringLiteral("index"));
    require((index.isUndefined() || index.toInteger(-1) == 0) && result_.native_finish_reason.isEmpty(),
            "Invalid or repeated inference choice.");
    const auto message_value = value.value(streaming_ ? QStringLiteral("delta") : QStringLiteral("message"));
    require(message_value.isObject(), "Invalid inference message.");
    const auto message = message_value.toObject();
    const auto role = string(message, "role");
    require(role.isEmpty() || role == QStringLiteral("assistant"), "Invalid inference response role.");

    const auto thought = string(message, "reasoning_content");
    if (!thought.isEmpty()) {
        if (!reasoning_.part)
            reasoning_.part = next_part_++;
        reasoning_.value += thought;
        co_await publish(*reasoning_.part, InferenceEvent::ReasoningDelta{thought});
    }
    const auto text = string(message, "content");
    if (!text.isEmpty()) {
        if (!answer_.part)
            answer_.part = next_part_++;
        answer_.value += text;
        co_await publish(*answer_.part, InferenceEvent::TextDelta{text});
    }
    const auto tools = message.value(QStringLiteral("tool_calls"));
    if (!tools.isNull() && !tools.isUndefined()) {
        require(tools.isArray() && tools.toArray().size() <= 128, "Invalid inference tool calls.");
        int position = 0;
        const auto calls = tools.toArray();
        for (const auto &call : calls) {
            require(call.isObject(), "Invalid inference tool call.");
            co_await tool(call.toObject(), position++);
        }
    }

    auto native = string(value, "finish_reason");
    if (!native.isEmpty()) {
        require(native.size() <= 128 && std::ranges::none_of(native, [](QChar c) {
            return c.category() == QChar::Other_Control;
        }), "Invalid inference finish reason.");
        result_.finish_reason = finish_reason(native);
        result_.native_finish_reason = std::move(native);
    }
}

QCoro::Task<void> ChatResponse::tool(QJsonObject value, int position)
{
    const auto index = value.value(QStringLiteral("index")).toInt(streaming_ ? -1 : position);
    require(index >= 0 && index < 128, "Invalid inference tool call index.");
    auto slot = calls_.find(index);
    if (slot == calls_.end())
        slot = calls_.emplace(index, Call{next_part_++, {}, {}, {}}).first;
    auto &call = slot->second;
    const auto type = string(value, "type");
    require(type.isEmpty() || type == QStringLiteral("function"), "Unsupported inference tool type.");
    const auto id = string(value, "id");
    require(id.size() <= 256 && (id.isEmpty() || call.id.isEmpty() || call.id == id) &&
            std::ranges::none_of(id, [](QChar c) { return c.category() == QChar::Other_Control; }),
            "Invalid inference tool correlation ID.");
    if (!id.isEmpty())
        call.id = id;
    const auto function = value.value(QStringLiteral("function")).toObject();
    const auto name = string(function, "name");
    const auto arguments = string(function, "arguments");
    require(name.size() <= 64 - call.name.size(), "Invalid inference tool name.");
    call.name += name;
    call.arguments += arguments;
    if (streaming_)
        co_await publish(call.part, InferenceEvent::ToolDelta{id, name, arguments});
}

QCoro::Task<InferenceResult> ChatResponse::finish()
{
    if (streaming_)
        require(parser_.finish() && terminal_, "The inference event stream ended without a terminal marker.");
    else
        co_await json(json_);
    using Reason = InferenceResult::FinishReason;
    require(!result_.native_finish_reason.isEmpty(), "Missing inference finish reason.");
    require(calls_.empty() == (result_.finish_reason != Reason::ToolCalls),
            "Inference ended without a complete tool-call finish.");

    std::vector<std::pair<quint64, Content>> parts;
    if (reasoning_.part)
        parts.emplace_back(*reasoning_.part, ReasoningContent{std::move(reasoning_.value)});
    if (answer_.part)
        parts.emplace_back(*answer_.part, TextContent{std::move(answer_.value)});
    QSet<QString> ids;
    int expected_index = 0;
    for (const auto &[index, call] : calls_) {
        const auto arguments = QJsonDocument::fromJson(call.arguments.toUtf8());
        require(index == expected_index++ && !call.id.isEmpty() && !ids.contains(call.id) &&
                tools_.contains(call.name) && arguments.isObject(), "Incomplete or unknown inference tool call.");
        ids.insert(call.id);
        parts.emplace_back(call.part, ToolCallContent{call.id, call.name, arguments.object()});
    }
    std::ranges::sort(parts, {}, &std::pair<quint64, Content>::first);
    for (auto &[part, content] : parts) {
        if (std::holds_alternative<ToolCallContent>(content))
            co_await publish(part, content);
        result_.content.push_back(std::move(content));
    }
    co_return std::move(result_);
}

} // namespace gloriosus::inference::openai
