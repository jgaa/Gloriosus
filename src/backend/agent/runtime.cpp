#include "runtime.h"

#include <gloriosus/logging.h>

#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <stdexcept>

namespace gloriosus::agent {
namespace {

bool sameCatalog(const std::vector<AdvertisedTool> &a, const std::vector<AdvertisedTool> &b)
{
    return std::ranges::equal(a, b, [](const AdvertisedTool &a, const AdvertisedTool &b) {
        return a.descriptor.id == b.descriptor.id && a.descriptor.revision == b.descriptor.revision &&
            a.descriptor.effects == b.descriptor.effects && a.definition.name == b.definition.name &&
            a.definition.description == b.definition.description && a.definition.inputSchema == b.definition.inputSchema;
    });
}

void checkActive(const ExecutionContext &context)
{
    if (context.cancellation.stop_requested() ||
        (context.deadline && std::chrono::steady_clock::now() >= *context.deadline))
        throw std::runtime_error{"The agent execution ended."};
}

} // namespace

void appendRound(std::vector<Message> &messages, const ToolRound &round, bool active)
{
    Message assistant{{QUuid::createUuid()}, Message::Role::Assistant, {}};
    // OpenAI-compatible reasoning, when present during an active turn, precedes
    // text and calls. Readable reasoning does not become later chat history.
    if (active) {
        for (const auto &part : round.assistant)
            if (std::holds_alternative<ReasoningContent>(part))
                assistant.content.push_back(part);
    }
    for (const auto &part : round.assistant)
        if (std::holds_alternative<TextContent>(part))
            assistant.content.push_back(part);
    for (const auto &exchange : round.exchanges)
        assistant.content.push_back(exchange.call);
    messages.push_back(std::move(assistant));
    for (const auto &exchange : round.exchanges) {
        auto result = exchange.result.result;
        if (result.error)
            result.content = {TextContent{exchange.result.detail}};
        messages.push_back({{QUuid::createUuid()}, Message::Role::Tool, {std::move(result)}});
    }
}

QCoro::Task<InferenceResult> run(IToolService &tools, ExecutionContext context, InferenceRequest request, std::vector<AdvertisedTool> catalog, std::vector<ToolRound> &completed, const Infer &infer,
    Checkpoint checkpoint, RejectedCall rejected_call)
{
    using Reason = InferenceResult::FinishReason;
    request.tools.clear();
    for (const auto &tool : catalog)
        request.tools.push_back(tool.definition);
    QSet<QString> call_ids;
    static const QRegularExpression call_id_pattern{QStringLiteral(R"(\A[A-Za-z0-9_-]{1,128}\z)")};
    for (unsigned step = 0; step < inference_steps; ++step) {
        checkActive(context);
        const InferenceId invocation{QUuid::createUuid()};
        auto next = co_await tools.advertise(invocation, context);
        if (!sameCatalog(catalog, next))
            throw std::runtime_error{"The tool catalog changed during this turn. Start a new turn to continue."};
        auto result = co_await infer(invocation, request);
        checkActive(context);
        request.input_policy.restrictWith(result.output_policy);
        result.output_policy.restrictWith(request.input_policy);

        ToolRound round;
        round.policy = request.input_policy;
        std::vector<ToolCallContent> calls;
        bool invalid_calls = false;
        for (auto &part : result.content) {
            if (auto *call = std::get_if<ToolCallContent>(&part)) {
                if (!call_id_pattern.match(call->callId).hasMatch() || call_ids.contains(call->callId) ||
                    std::ranges::find(request.tools, call->name, &ToolDefinition::name) == request.tools.end())
                    invalid_calls = true;
                call_ids.insert(call->callId);
                calls.push_back(*call);
            } else if (std::holds_alternative<TextContent>(part) || std::holds_alternative<ReasoningContent>(part)) {
                round.assistant.push_back(part);
            }
        }
        context.input_policy = request.input_policy;
        const auto reject = [&](ToolResult::Status status, const char *detail) {
            if (rejected_call)
                for (const auto &call : calls)
                    rejected_call({invocation, call}, status, QString::fromLatin1(detail), context);
            throw std::runtime_error{detail};
        };
        LFLOG_TRACE << "Agent inference step " << (step + 1) << " returned " << calls.size() << " tool call(s)";
        if (invalid_calls)
            reject(ToolResult::Status::Denied, "The model returned an invalid or unadvertised tool call.");
        if (result.finish_reason != Reason::ToolCalls) {
            if (!calls.empty())
                reject(ToolResult::Status::Denied, "The model did not complete its tool calls.");
            co_return result;
        }
        if (calls.empty() || call_ids.size() > max_tool_calls || step + 1 == inference_steps)
            reject(ToolResult::Status::LimitExceeded, "The agent reached its tool call or inference step limit.");

        for (auto &call : calls) {
            checkActive(context);
            auto response = co_await tools.invoke({invocation, call}, context);
            checkActive(context);
            if (response.result.callId != call.callId || response.status == ToolResult::Status::Cancelled)
                throw std::runtime_error{"The tool exchange did not complete."};
            response.result.policy.restrictWith(context.input_policy);
            round.policy.restrictWith(response.result.policy);
            round.exchanges.push_back({std::move(call), std::move(response)});
        }
        completed.push_back(std::move(round));
        if (checkpoint)
            co_await checkpoint();
        appendRound(request.messages, completed.back(), true);
        request.input_policy.restrictWith(completed.back().policy);
        request.continuation = std::move(result.continuation);
        for (const auto &state : request.continuation)
            if (state.origin != request.model || state.execution != context.id)
                throw std::runtime_error{"The provider returned incompatible inference continuation."};
    }
    throw std::runtime_error{"The agent reached its inference step limit."};
}

} // namespace gloriosus::agent
