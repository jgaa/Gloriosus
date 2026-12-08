#pragma once

#include <gloriosus/executioncontext.h>
#include <gloriosus/inferenceoptions.h>

#include <QSet>
#include <QUrl>

#include <map>
#include <memory>
#include <vector>

namespace gloriosus::execution {

enum class Purpose { Chat, Helper };

struct Budget {
    std::optional<std::chrono::milliseconds> duration{std::chrono::seconds{120}};
    std::chrono::milliseconds inactivity{60'000};
    quint64 output_tokens = 4096; ///< Total output allowance, reserved at dispatch.
    qsizetype request_bytes = 256 * 1024;
    qsizetype response_bytes = 1024 * 1024;
    unsigned attempts = 1;
};

struct Policy {
    StoragePolicy storage = StoragePolicy::MemoryOnly;
    std::vector<ModelId> models;
    std::vector<QUrl> external_endpoints; ///< Exact authorized HTTPS inference URLs.
    Budget budget;
    InferenceOptions task_defaults;
    InferenceOptions conversation_defaults;
    std::optional<quint64> chat_context_tokens;
    Purpose purpose = Purpose::Chat;
    std::optional<ConversationId> conversation;
};

/** @brief Backend-owned authority, used on its owning event-loop thread.
 *  Trusted backend code owns registration and retires executions after joining
 *  their work. ExecutionContext and caller-provided stop tokens can only narrow policy.
 */
class Registry {
    struct State;

public:
    class Lease {
    public:
        Lease(Lease &&) = default;
        ~Lease();

        const Policy &policy() const;
        std::stop_token cancellation() const;
        std::optional<std::chrono::steady_clock::time_point> deadline() const;
        quint64 remainingOutputTokens() const;

        /** @brief Reserve one attempt and its output allowance immediately before dispatch.
         *  Charge the full reservation even when the provider fails or reports no usage.
         */
        void charge(InferenceId id, quint64 output_tokens);

    private:
        friend class Registry;
        explicit Lease(std::shared_ptr<State> state);
        std::shared_ptr<State> state_;
    };

    ExecutionId registerExecution(Policy policy);
    Lease acquire(ExecutionId id, const ModelId &model);
    void cancel(ExecutionId id);
    void retire(ExecutionId id);

private:
    struct State {
        const Policy policy;
        const std::optional<std::chrono::steady_clock::time_point> deadline;
        std::stop_source stop{};
        QSet<QUuid> attempts{};
        quint64 remaining_tokens = policy.budget.output_tokens;
        bool in_use = false;
    };

    std::map<QUuid, std::shared_ptr<State>> active_;
};

} // namespace gloriosus::execution
