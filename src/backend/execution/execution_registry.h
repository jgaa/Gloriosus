#pragma once

#include <gloriosus/executioncontext.h>
#include <gloriosus/inferenceoptions.h>
#include <gloriosus/tools.h>

#include <QTimeZone>
#include <QStringList>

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
    quint64 per_attempt_output_tokens = 1'000'000;
    qsizetype request_bytes = 256 * 1024;
    qsizetype response_bytes = 1024 * 1024;
    unsigned attempts = 1;
    unsigned tool_calls = 0;
    qsizetype tool_bytes = 128 * 1024; ///< Cumulative conservative cost of arguments and results.
    std::chrono::milliseconds tool_duration{2000};
};

struct ToolPermission {
    ToolId id;
    quint32 effects = 0; ///< Allowed effect bits, assigned by trusted orchestration.
    QStringList destinations; ///< Exact allowed destinations for this execution.
    bool approval_required = false;
    bool public_https = false; ///< Native web tools only; still requires approval of the concrete request.
    quint32 network_routes = static_cast<quint32>(NetworkRoute::Direct); ///< Opt in to proxy kinds in backend policy.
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
    std::vector<ToolPermission> tools;
    QTimeZone tool_clock; ///< Invalid unless exact clock/time-zone information is allowed.
    bool context_maintenance = false; ///< Scoped event tools and private diagnostics.
    std::optional<ExecutionId> interaction; ///< Account an auxiliary execution under its originating interaction.
    bool suppress_content_logging = false; ///< Disable payload diagnostics regardless of profile log preferences.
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

    struct ToolAccess {
        std::vector<ToolPermission> permissions;
        std::stop_token cancellation;
        std::optional<std::chrono::steady_clock::time_point> deadline;
        std::chrono::milliseconds tool_duration;
        QTimeZone clock;
        StoragePolicy storage;
        std::optional<ConversationId> conversation;
        bool context_maintenance;
    };

    ExecutionId registerExecution(Policy policy);
    std::optional<ToolAccess> toolAccess(ExecutionId id) const;
    bool chargeTool(ExecutionId id, qsizetype bytes, bool begin);
    Lease acquire(ExecutionId id, const ModelId &model);
    void cancel(ExecutionId id);
    bool cancelled(ExecutionId id) const;
    void retire(ExecutionId id);

private:
    struct State {
        const Policy policy;
        const std::optional<std::chrono::steady_clock::time_point> deadline;
        std::stop_source stop{};
        QSet<QUuid> attempts{};
        quint64 remaining_tokens = policy.budget.output_tokens;
        bool in_use = false;
        unsigned remaining_tool_calls = policy.budget.tool_calls;
        qsizetype remaining_tool_bytes = policy.budget.tool_bytes;
    };

    std::map<QUuid, std::shared_ptr<State>> active_;
};

} // namespace gloriosus::execution
