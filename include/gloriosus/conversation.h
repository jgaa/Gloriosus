#pragma once

#include "content.h"
#include "inferenceoptions.h"
#include "prompt.h"
#include "tools.h"

#include <chrono>

namespace gloriosus {

inline constexpr std::chrono::seconds default_http_timeout{300};
inline constexpr std::chrono::seconds max_inference_timeout{3600};

/** Missing values inherit the profile. A zero answer timeout disables the overall deadline. */
struct InferenceTimeouts {
    std::optional<std::chrono::seconds> http;
    std::optional<std::chrono::seconds> answer;
};

/** @brief Backend-authorized conversation defaults. */
struct ConversationOptions {
    QString title;
    std::optional<ModelId> model;
    StoragePolicy storage = StoragePolicy::Persistent;
    bool allowExternalTransfer = false; ///< A request, not an authorization grant.
    InferenceOptions defaults;
    InferenceTimeouts timeouts;
    QString root_prompt; ///< User template, never expanded runtime text.
    PromptMode prompt_mode = PromptMode::Inherit;
    std::optional<quint64> context_tokens;
};

struct ConversationSummary {
    ConversationId id;
    ConversationOptions options;
    qint64 updated_at = 0; ///< UTC Unix milliseconds.
};

struct ConversationExecution {
    ExecutionId id;
    MessageId reply;
    std::optional<Outcome> outcome; ///< Absent while the backend owns active work.
    bool cancellation_requested = false;
    QString detail; ///< Safe status or diagnostic for the transcript.
    std::vector<ToolRound> tool_rounds;
};

struct Conversation {
    ConversationSummary summary;
    std::vector<Message> messages;
    std::vector<ConversationExecution> executions;
};

/** @brief User message submission, optionally selecting a different model. */
struct SubmitMessage {
    std::vector<Content> content;
    std::optional<ModelId> model;
    InferenceOptions options;
};

} // namespace gloriosus
