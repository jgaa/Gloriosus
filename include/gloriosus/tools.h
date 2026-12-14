#pragma once

#include "inference.h"

namespace gloriosus {

/** @brief Stable backend identity, independent of provider aliases. */
struct ToolId {
    QString name_space;
    QString name;
    bool operator==(const ToolId&) const = default;
};

/** @brief Independent effect bits; external annotations never grant authority. */
enum class ToolEffect : quint32 {
    None = 0, ReadMemory = 1u << 0, WriteMemory = 1u << 1,
    ReadFilesystem = 1u << 2, WriteFilesystem = 1u << 3,
    NetworkAccess = 1u << 4, ExecuteCode = 1u << 5,
    ExternalMutation = 1u << 6, FinancialCost = 1u << 7,
    PersistentAction = 1u << 8, RestrictedComputation = 1u << 9,
    Unknown = 1u << 31
};

/** @brief Catalog entry; revision changes with schema/configuration. */
struct ToolDescriptor {
    ToolId id;
    QString description;
    QJsonObject input_schema;
    QString revision;
    quint32 effects = static_cast<quint32>(ToolEffect::Unknown);
    QString user_description = {}; ///< Plain-language help for the built-in tools page.
};

/** @brief Execution-scoped alias mapping; never resolve by display name. */
struct AdvertisedTool {
    ToolDescriptor descriptor;
    ToolDefinition definition;
};

enum class NetworkRoute : quint32 { Direct = 1, Http = 2, Socks5 = 4 };

/** @brief Prepared boundary information, derived by a trusted provider from validated arguments.
 *  Disclosure contains every byte of user data sent across the boundary, excluding scoped secrets.
 *  The provider must dispatch the same request and enforce policy again at its actual boundary.
 */
struct ToolTarget {
    QString destination;
    QString payload_disclosure;
    QString route_description;
    QString route_binding;
    std::optional<NetworkRoute> route;
    QString cost_notice; ///< Trusted provider disclosure. A metered call is always one-shot.
    bool configured_local_service = false;
    bool plain_http_fetch = false;
    QString unavailable; ///< Fixed diagnostic from the trusted provider.
    bool operator==(const ToolTarget &) const = default;
};

/** @brief A validated call candidate, not an authorization grant. */
struct ToolInvocation {
    InferenceId inference;
    ToolCallContent call;
};

/** @brief Correlated result with sanitized failure status. */
struct ToolResult {
    enum class Status { Completed, Invalid, Denied, Unavailable, Failed, Cancelled, LimitExceeded };
    ToolResultContent result;
    Status status = Status::Failed;
    QString detail;
    std::optional<ToolId> tool; ///< Gateway-assigned audit identity.
};

/** @brief A whole correlated tool exchange, retained under the conversation's storage policy. */
struct ToolExchange {
    ToolCallContent call;
    ToolResult result;
};

struct ToolRound {
    std::vector<Content> assistant; ///< Readable context before calls. Opaque continuation is never stored here.
    std::vector<ToolExchange> exchanges;
    ContentPolicy policy; ///< Strictest policy of the full correlated round.
};

inline ContentPolicy roundContentPolicy(const ToolRound &round)
{
    auto policy = round.policy;
    for (const auto &exchange : round.exchanges)
        policy.restrictWith(exchange.result.result.policy);
    return policy;
}

} // namespace gloriosus
