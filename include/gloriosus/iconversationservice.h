#pragma once

#include "conversation.h"
#include <QCoroTask>

namespace gloriosus {

/** @brief Authoritative conversation history and chat execution commands. */
class IConversationService {
public:
    virtual ~IConversationService() = default;

    virtual QCoro::Task<std::vector<ConversationSummary>> list() = 0;
    virtual QCoro::Task<Conversation> get(ConversationId id) = 0;
    virtual QCoro::Task<ConversationId> create(ConversationOptions options) = 0;
    virtual QCoro::Task<void> update(ConversationId id, ConversationOptions options) = 0;

    /** @brief Accept a user message and start a backend-owned execution.
     *  Subscribe to events first; execution survives changing the current view.
     */
    virtual QCoro::Task<ExecutionId> submit(ConversationId id, SubmitMessage message) = 0;

    /** @brief Request cancellation; the terminal event reports the outcome. */
    virtual QCoro::Task<void> cancel(ExecutionId id) = 0;

    /** @brief Remove conversation subject to storage policy and active task safety. */
    virtual QCoro::Task<void> remove(ConversationId id) = 0;
};

} // namespace gloriosus
