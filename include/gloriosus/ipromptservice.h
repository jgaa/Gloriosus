#pragma once

#include "prompt.h"
#include "conversation.h"
#include <QCoroTask>

namespace gloriosus {

/** @brief User-facing prompt preview using backend-authorized chat settings.
 *  No external I/O or inference. Execution expansion uses the same rules.
 */
class IPromptService {
public:
    virtual ~IPromptService() = default;

    /** @brief Preview prospective options for an existing authorized chat. */
    virtual QCoro::Task<ExpandedPrompt> preview(
        ConversationId conversation, ConversationOptions options,
        std::optional<ModelId> fallback = {}) = 0;
};

} // namespace gloriosus
