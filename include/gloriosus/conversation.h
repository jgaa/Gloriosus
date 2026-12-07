#pragma once

#include "content.h"
#include "inferenceoptions.h"

namespace gloriosus {

/** @brief Backend-authorized conversation defaults. */
struct ConversationOptions {
    QString title;
    std::optional<ModelId> model;
    StoragePolicy storage = StoragePolicy::Persistent;
    bool allowExternalTransfer = false; ///< A request, not an authorization grant.
    InferenceOptions defaults;
};

struct ConversationSummary {
    ConversationId id;
    ConversationOptions options;
};

struct Conversation {
    ConversationSummary summary;
    std::vector<Message> messages;
};

/** @brief User message submission, optionally selecting a different model. */
struct SubmitMessage {
    std::vector<Content> content;
    std::optional<ModelId> model;
    InferenceOptions options;
};

} // namespace gloriosus
