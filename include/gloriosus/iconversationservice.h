#pragma once

#include "conversation.h"
#include <QCoroTask>
#include <QUrl>
#include <stdexcept>
#include <stop_token>

namespace gloriosus {

/** @brief Authoritative conversation history and chat execution commands. */
class IConversationService {
public:
    virtual ~IConversationService() = default;

    virtual QCoro::Task<std::vector<ConversationSummary>> list() = 0;
    virtual QCoro::Task<Conversation> get(ConversationId id) = 0;
    virtual QCoro::Task<ConversationId> create(ConversationOptions options) = 0;
    /** @brief Change settings; forget the prior turn model when returning to default selection. */
    virtual QCoro::Task<void> update(ConversationId id, ConversationOptions options, bool forget_last_model = false) = 0;

    /** @brief Accept a user message and start a backend-owned execution.
     *  Subscribe to events first; execution survives changing the current view.
     */
    virtual QCoro::Task<ExecutionId> submit(ConversationId id, SubmitMessage message) = 0;

    virtual QCoro::Task<ComposerState> composer(ConversationId, QString, std::optional<ModelId>, std::vector<AttachmentContent> = {},
        bool = false, std::optional<QString> = {})
    {
        co_return ComposerState{};
    }

    /** @brief Remove a workflow's run history without deleting its settings. */
    virtual QCoro::Task<void> clearWorkflowHistory(ConversationId)
    {
        throw std::invalid_argument{"Clearing workflow history is unavailable."};
        co_return;
    }
    /** @brief Select an override or inherit the assistant default before the first turn. */
    virtual QCoro::Task<void> setContextMode(ConversationId, std::optional<ContextMode>)
    {
        throw std::invalid_argument{"Changing the context policy is unavailable."};
        co_return;
    }

    /** @brief Retry the active policy against completed history only. */
    virtual QCoro::Task<void> requestContextMaintenance(ConversationId, std::optional<ModelId>)
    {
        throw std::invalid_argument{"Context maintenance is unavailable."};
        co_return;
    }
    /** @brief Authorize one file explicitly selected through a trusted application control. */
    virtual QCoro::Task<AttachmentContent> authorizeAttachment(ConversationId, QUrl, Modality, std::optional<ModelId>)
    {
        throw std::invalid_argument{"Media attachments are unavailable."};
    }
    virtual QCoro::Task<void> setTools(ConversationId, quint32, quint32)
    {
        throw std::invalid_argument{"Chat tool controls are unavailable."};
        co_return;
    }

    virtual QCoro::Task<void> setParameter(ConversationId, QString, QJsonValue, std::optional<ModelId>)
    {
        throw std::invalid_argument{"Chat model controls are unavailable."};
        co_return;
    }

    virtual QCoro::Task<AnswerExport> answerExport(ConversationId, MessageId, bool)
    {
        throw std::invalid_argument{"Answer export is unavailable."};
        co_return AnswerExport{};
    }
    virtual QCoro::Task<AnswerInfo> answerInfo(ConversationId, MessageId)
    {
        co_return AnswerInfo{};
    }
    virtual QCoro::Task<void> deleteAnswer(ConversationId, MessageId)
    {
        throw std::invalid_argument{"Deleting answers is unavailable."};
        co_return;
    }
    virtual QCoro::Task<ConversationId> branch(ConversationId, MessageId)
    {
        throw std::invalid_argument{"Branching is unavailable."};
        co_return ConversationId{};
    }
    virtual QCoro::Task<ConversationId> selectAnswer(ConversationId, MessageId, MessageId)
    {
        throw std::invalid_argument{"Switching answers is unavailable."};
        co_return ConversationId{};
    }
    virtual QCoro::Task<ConversationId> regenerate(ConversationId, MessageId, std::optional<ModelId>)
    {
        throw std::invalid_argument{"Regeneration is unavailable."};
        co_return ConversationId{};
    }
    virtual QCoro::Task<QString> translate(ConversationId, MessageId, QString, std::stop_token = {})
    {
        throw std::invalid_argument{"Configure a translation assistant for this chat."};
        co_return QString{};
    }
    virtual QCoro::Task<std::vector<Note>> notes() { co_return std::vector<Note>{}; }
    virtual QCoro::Task<DocumentId> saveNote(Note, ConversationId, MessageId)
    {
        throw std::invalid_argument{"Notes are unavailable."};
        co_return DocumentId{};
    }
    virtual QCoro::Task<void> removeNote(DocumentId)
    {
        throw std::invalid_argument{"Notes are unavailable."};
        co_return;
    }

    /** @brief Request cancellation; the terminal event reports the outcome. */
    virtual QCoro::Task<void> cancel(ExecutionId id) = 0;

    /** @brief Remove conversation subject to storage policy and active task safety. */
    virtual QCoro::Task<void> remove(ConversationId id) = 0;
};

} // namespace gloriosus
