#pragma once

#include <gloriosus/iconversationservice.h>
#include <gloriosus/context.h>
#include <gloriosus/ipromptservice.h>
#include <gloriosus/imodelservice.h>

#include "../inference/session_log.h"

#include <memory>

namespace gloriosus {

class IEventSource;
class IInferenceService;
namespace execution { class Registry; }
namespace tools { class Gateway; }
namespace mcp { class Service; }
namespace assistant { class Service; }

namespace chat {

/** Backend-local owner of session conversations and their inference tasks. */
class Service : public IConversationService, public IPromptService {
public:
    /** Restore the persistent chat index before accepting commands. */
    virtual QCoro::Task<void> restore() = 0;

    /** Cancel and join active turns before the service or its dependencies are destroyed. */
    virtual QCoro::Task<void> shutdown() = 0;
};

std::unique_ptr<Service> make_service(IInferenceService &inference, execution::Registry &registry,
                                      IEventSource &events, std::function<InferenceTimeouts()> profile_timeouts = {},
                                      inference::SessionLog session_log = {}, QString database_path = {},
                                      std::function<RootTemplate()> profile_prompt = {}, IModelService *models = nullptr,
                                      tools::Gateway *tools = nullptr, std::function<bool()> web_enabled = {}, mcp::Service *mcp = nullptr,
                                      assistant::Service *assistants = nullptr);

} // namespace chat
} // namespace gloriosus
