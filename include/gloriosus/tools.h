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
};

/** @brief Execution-scoped alias mapping; never resolve by display name. */
struct AdvertisedTool {
    ToolDescriptor descriptor;
    ToolDefinition definition;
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
};

} // namespace gloriosus
