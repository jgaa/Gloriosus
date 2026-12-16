#pragma once

#include "conversation.h"
#include "inference.h"
#include "modelpackage.h"

namespace gloriosus {

/** @brief Typed notification from authoritative backend state.
 *  No credentials, native handles or backend-local paths in payloads.
 */
struct BackendEvent {
    struct ConversationChanged { ConversationId id; };
    struct ConversationRemoved { ConversationId id; };
    struct ProvidersChanged { ProviderId provider; };
    struct ModelsChanged {
        ProviderId provider;
        std::optional<ModelId> model; ///< Absent when the provider's catalog was invalidated.
        bool configuration_changed = true; ///< Discovery observations do not change provider authority.
    };
    struct ModelDownloadChanged { ModelDownloadId job; };
    struct InstalledPackagesChanged { InstalledPackageId package; };
    struct ModelAvailabilityChanged { ModelId model; bool enabled; };
    struct ExecutionStarted { ExecutionId id; std::optional<ConversationId> conversation; };
    struct MessageChanged { ConversationId conversation; MessageId message; };
    struct Output {
        ExecutionId execution;
        std::optional<ConversationId> conversation;
        std::optional<MessageId> message;
        InferenceEvent event;
        InferenceId invocation; ///< Distinguishes calls within one execution.
        ModelId model;
    };
    /** @brief Query current pending approvals after this notification. */
    struct ApprovalsChanged { ExecutionId execution; };
    struct McpChanged {};
    struct AssistantChanged { assistant::AssistantId id; };
    struct PersonalityChanged { assistant::PersonalityId id; };
    struct DefaultAssistantChanged { assistant::AssistantId id; };
    struct ExecutionFinished {
        ExecutionId id;
        Outcome outcome;
        QString error; ///< Sanitized diagnostic, not raw provider response.
    };
    using Payload = std::variant<ConversationChanged, ConversationRemoved,
        ProvidersChanged, ModelsChanged, ExecutionStarted, MessageChanged,
        Output, ExecutionFinished, ModelAvailabilityChanged, ApprovalsChanged, McpChanged, AssistantChanged, PersonalityChanged,
        DefaultAssistantChanged, ModelDownloadChanged, InstalledPackagesChanged>;
    Payload payload;
};

} // namespace gloriosus
