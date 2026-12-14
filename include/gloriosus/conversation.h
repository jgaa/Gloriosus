#pragma once

#include "assistant.h"
#include "content.h"
#include "inference.h"
#include "prompt.h"
#include "tools.h"

#include <QMap>
#include <chrono>

namespace gloriosus {

inline constexpr std::chrono::seconds default_http_timeout{300};
inline constexpr std::chrono::seconds max_inference_timeout{3600};
inline constexpr qsizetype max_conversation_prompt_characters = 16 * 1024;

/** Missing values inherit the profile. A zero answer timeout disables the overall deadline. */
struct InferenceTimeouts {
    std::optional<std::chrono::seconds> http;
    std::optional<std::chrono::seconds> answer;
};

enum ChatTool : quint32 { WebSearch = 1, WebFetch = 2, Math = 4, Clock = 8, Compute = 16, Mcp = 32 };
inline constexpr quint32 web_tools = WebSearch | WebFetch;
inline constexpr quint32 safe_chat_tools = Math | Clock;
inline constexpr quint32 all_chat_tools = web_tools | safe_chat_tools | Compute | Mcp;

struct ComposerState {
    std::optional<ModelId> model;
    std::vector<ParameterDescriptor> parameters;
    QJsonObject inherited;
    QJsonObject overrides;
    bool managing_context = false;
    QString context_error;
    ContextUsage usage;
    ContextMode context_mode = ContextMode::FullHistory;
    ContextMode assistant_context_mode = ContextMode::FullHistory;
    quint32 available_tools = 0;
    std::vector<Modality> attachment_types;
    QString attachment_error;
    quint32 enabled_tools = 0;
    quint32 web_subset = web_tools;
    bool input_checked = false; ///< The measured request still matches the conversation revision.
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
    std::optional<ModelId> effort_model;
    quint32 enabled_tools = safe_chat_tools;
    quint32 web_subset = web_tools;
    assistant::AssistantId context_helper;
    assistant::AssistantId translation_helper;
    std::optional<ContextMode> context_mode; ///< An override selected before the first turn.
    assistant::AssistantId assistant; ///< Unset on creation selects the profile default.
    std::optional<QString> workflow_instructions; ///< Present for a workflow, even when its instructions are empty.
};

struct ConversationSummary {
    ConversationId id;
    ConversationOptions options;
    qint64 updated_at = 0; ///< UTC Unix milliseconds.
    std::optional<ModelId> last_model; ///< Model resolved for the most recently accepted turn.
    std::optional<ContextMode> locked_context_mode; ///< Snapshotted when the first prompt is accepted.

    /** @brief Explicit choice, or the remembered model for a saved chat. */
    [[nodiscard]] std::optional<ModelId> selectedModel() const
    {
        if (options.model)
            return options.model;
        return options.storage == StoragePolicy::Persistent ? last_model : std::nullopt;
    }
};

/** Application metadata only. Never encoded as model context. */
struct RetentionMarker {
    QStringList providers;
    ToolResult::Status status;
    ContentRetention retention;
    bool derived_answer = false;
};

struct ConversationExecution {
    ExecutionId id;
    MessageId reply;
    std::optional<Outcome> outcome; ///< Absent while the backend owns active work.
    bool cancellation_requested = false;
    QString detail; ///< Safe status or diagnostic for the transcript.
    std::vector<ToolRound> tool_rounds;
    ContentPolicy reply_policy;
    std::vector<RetentionMarker> retention_markers;
    std::optional<ModelId> model;
    InferenceOptions chat_defaults;
    InferenceOptions assistant_defaults;
    std::optional<std::array<InferenceOptions, 3>> model_defaults;
    std::optional<QString> root_snapshot; ///< Composed template, including an explicit empty template.
    InferenceTimeouts timeouts;
    std::optional<quint64> context_limit;
    bool deleted = false;
};

struct Conversation {
    ConversationSummary summary;
    std::vector<Message> messages;
    std::vector<ConversationExecution> executions;
    struct Alternative {
        MessageId prompt;
        Message message;
        ConversationExecution execution;
    };
    std::vector<Alternative> alternatives;
};

struct AnswerText {
    Message::Role role;
    QString markdown;
    std::optional<ModelId> model;
};

struct AnswerExport {
    QString title;
    std::vector<AnswerText> messages;
};

struct Note {
    DocumentId id;
    QString title;
    QString markdown;
    ConversationId private_session;
};

/** @brief User message submission, optionally selecting a different model. */
struct SubmitMessage {
    std::vector<Content> content;
    std::optional<ModelId> model;
    InferenceOptions options;
    std::optional<ModelId> fallback_model; ///< Last-used model, only when no explicit or preferred model exists.
    std::optional<QString> workflow_instructions; ///< Save these instructions as part of accepting the run.
};

} // namespace gloriosus
