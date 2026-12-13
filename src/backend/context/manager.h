#pragma once

#include <gloriosus/icontextmanager.h>
#include <gloriosus/iinferenceservice.h>

#include <QSet>

#include <map>
#include <memory>

namespace gloriosus::context {

class Overflow final : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

struct Replacement {
    QString text;
    QStringList sources;
    ContentPolicy policy;
};

struct Reduction {
    ContextMode mode;
    ModelId main_model;
    assistant::AssistantId helper;
    ExecutionId interaction;
    Conversation snapshot;
    std::vector<MessageId> displaced;
    std::vector<MessageId> covered;
    Replacement previous;
    quint64 target_tokens;
};

class Compactor {
public:
    virtual ~Compactor() = default;
    virtual QCoro::Task<Replacement> reduce(Reduction input, ExecutionContext execution) = 0;
};

/** Project the selected branch into eligible whole turns. */
std::vector<ContextTurn> turns(const Conversation &conversation, std::size_t end = SIZE_MAX, std::size_t begin = 0);
bool reduces(ContextMode mode);

/** Dependencies outlive outstanding tasks. State is local to the backend event loop. */
class Manager final : public IContextManager {
public:
    explicit Manager(IInferenceService &inference, Compactor *compactor = nullptr)
        : inference_{inference}, compactor_{compactor} {}

    QCoro::Task<ContextPreview> preview(ContextInput input, ExecutionContext execution) override;
    QCoro::Task<PreparedContext> prepare(ContextInput input, ExecutionContext execution) override;
    QCoro::Task<ContextMaintenance> afterAnswer(AnswerContext input, ExecutionContext execution) override;
    void invalidate(ConversationId chat) override;
    void resetPressure(ConversationId chat);

private:
    struct Prefix {
        std::size_t count = 0;
        MessageId last;
        Replacement replacement;
    };
    struct State {
        ContextMode mode;
        ModelId model;
        assistant::AssistantId helper;
        Prefix prefix;
        quint64 revision = 0;
        QSet<QUuid> completed;
        std::optional<quint64> attempted_at;
        quint64 limit = 0;
        bool running = false;
    };

    std::shared_ptr<State> state(const ContextInput &input) const;
    std::size_t assemble(ContextInput &input, const Prefix &prefix);
    QCoro::Task<ContextUsage> measure(ContextInput &input, ExecutionContext execution);
    IInferenceService &inference_;
    Compactor *compactor_;
    std::map<QUuid, std::shared_ptr<State>> states_;
};

} // namespace gloriosus::context
