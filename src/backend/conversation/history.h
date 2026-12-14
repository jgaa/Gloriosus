#pragma once

#include <gloriosus/conversation.h>
#include <QCoroTask>

namespace gloriosus::chat {

/** SQLite history for persistent chats only. All I/O uses the profile database worker. */
class History {
public:
    explicit History(QString path) : path_{std::move(path)} {}
    bool available() const { return !path_.isEmpty(); }

    QCoro::Task<std::vector<ConversationSummary>> list() const;
    QCoro::Task<Conversation> load(ConversationId id) const;
    QCoro::Task<void> create(ConversationSummary summary) const;
    QCoro::Task<void> update(ConversationSummary summary) const;
    QCoro::Task<void> setTools(ConversationId id, quint32 enabled, quint32 subset) const;
    QCoro::Task<void> begin(ConversationSummary summary, int position, Message prompt,
                            ConversationExecution execution) const;
    QCoro::Task<void> checkpointRounds(ConversationId id, int position, const ConversationExecution &execution) const;
    QCoro::Task<void> finish(ConversationSummary summary, int position, const Message &reply,
                             const ConversationExecution &execution) const;
    QCoro::Task<void> rewrite(Conversation conversation, bool create = false) const;
    QCoro::Task<std::vector<Note>> notes() const;
    QCoro::Task<void> saveNote(Note note, bool create) const;
    QCoro::Task<void> removeNote(DocumentId id) const;
    QCoro::Task<void> remove(ConversationId id) const;

private:
    QString path_;
};

} // namespace gloriosus::chat
