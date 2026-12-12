#pragma once

#include <gloriosus/icontextmanager.h>
#include <gloriosus/iinferenceservice.h>

namespace gloriosus::context {

/** Backend implementation boundary for bounded, authorized model work.
 *  Smart must secure the archive before returning. Neither path may mutate history.
 */
class Compactor {
public:
    virtual ~Compactor() = default;
    virtual QCoro::Task<QString> summarize(ModelId model, std::vector<ContextTurn> source,
        quint64 budget, ExecutionContext execution) = 0;
    virtual QCoro::Task<QString> remember(ConversationId chat, quint64 revision,
        assistant::AssistantId helper, std::vector<ContextTurn> source,
        quint64 budget, ExecutionContext execution) = 0;
    virtual QCoro::Task<void> invalidate(ConversationId chat) = 0;
};

/** Dependencies must outlive the manager and its outstanding tasks. */
class Manager final : public IContextManager {
public:
    explicit Manager(IInferenceService &inference, Compactor *compactor = nullptr)
        : inference_{inference}, compactor_{compactor} {}

    QCoro::Task<ContextPreview> preview(ContextInput input, ExecutionContext execution) override;
    QCoro::Task<PreparedContext> prepare(ContextInput input, ExecutionContext execution) override;
    QCoro::Task<void> invalidate(ConversationId chat) override;

private:
    QCoro::Task<ContextPreview> plan(ContextInput &input, ExecutionContext execution);
    IInferenceService &inference_;
    Compactor *compactor_;
};

} // namespace gloriosus::context
