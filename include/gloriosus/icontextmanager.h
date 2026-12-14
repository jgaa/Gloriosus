#pragma once

#include "assistant.h"
#include "context.h"
#include "conversation.h"
#include "executioncontext.h"
#include "inference.h"

#include <QCoroTask>

#include <functional>

namespace gloriosus {

/** @brief One eligible completed turn, including complete ordered tool rounds.
 *  Source IDs are stable even when replay creates temporary tool messages.
 */
struct ContextTurn {
    MessageId prompt;
    MessageId reply;
    std::vector<Message> messages;
    ContentPolicy policy;
};

/** @brief Owned snapshot. active contains only the optional expanded system
 *  message and the current instruction/input with any active tool rounds.
 *  History is chronological. Stateless callers omit conversation and history.
 */
struct ContextInput {
    ContextSettings settings;
    std::optional<ConversationId> conversation;
    quint64 revision = 0;
    assistant::AssistantId helper; ///< Smart only. Resolve under parent authority.
    InferenceRequest active;
    std::vector<ContextTurn> history;
    bool verify_files = false; ///< Validate only attachments selected for this request.
};

struct ContextPreview {
    enum class State { Ready, NeedsCompaction, Overflow, Unavailable };
    State state = State::Unavailable;
    ContextUsage usage; ///< Before any pending model work, after deterministic selection.
    std::size_t affected_turns = 0;
    QString detail; ///< Safe for display, no transcript or raw provider errors.
};

struct PreparedContext {
    InferenceRequest request; ///< Complete, measured, preserve_context=true.
    ContextUsage usage;
    std::size_t covered_turns = 0;
};

struct AnswerContext {
    ContextInput next; ///< Root, schema and settings snapshot, with no draft or history.
    ExecutionId interaction;
    ContextTurn latest;
    ContextUsage submitted; ///< Measurement of the dispatched initial request, including the latest prompt.
    std::function<QCoro::Task<Conversation>()> history;
    std::function<void()> reducing;
    bool retry = false; ///< Explicit maintenance; submitted already includes all completed turns.
    std::size_t covered_turns = 0; ///< Coverage represented in the submitted measurement.
};

struct ContextMaintenance {
    bool changed = false;
    QString detail;
};

/** @brief Backend-local context assembly. See specs/context-management.ai.
 *  Implementations never own or edit the canonical transcript.
 */
class IContextManager {
public:
    virtual ~IContextManager() = default;

    /** @brief Local estimate only. No inference, network, memory writes or billing. */
    virtual QCoro::Task<ContextPreview> preview(ContextInput input, ExecutionContext execution) = 0;

    /** @brief Prepare one dispatch or fail the task. Recheck authority, revision,
     *  budget and cancellation after asynchronous work. No implicit mode fallback.
     */
    virtual QCoro::Task<PreparedContext> prepare(ContextInput input, ExecutionContext execution) = 0;

    /** @brief Check the selected policy after publishing a final answer. */
    virtual QCoro::Task<ContextMaintenance> afterAnswer(AnswerContext input, ExecutionContext execution) = 0;

    /** @brief Invalidate derived state and pending work after source changes.
     *  The conversation owner cancels and joins its pending work.
     */
    virtual void invalidate(ConversationId conversation) = 0;
};

} // namespace gloriosus
