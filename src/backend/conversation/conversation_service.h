#pragma once

#include <gloriosus/iconversationservice.h>

#include "../inference/session_log.h"

#include <memory>

namespace gloriosus {

class IEventSource;
class IInferenceService;
namespace execution { class Registry; }

namespace chat {

/** Backend-local owner of session conversations and their inference tasks. */
class Service : public IConversationService {
public:
    /** Cancel and join active turns before the service or its dependencies are destroyed. */
    virtual QCoro::Task<void> shutdown() = 0;
};

std::unique_ptr<Service> make_service(IInferenceService &inference, execution::Registry &registry,
                                      IEventSource &events, std::function<InferenceTimeouts()> profile_timeouts = {},
                                      inference::SessionLog session_log = {});

} // namespace chat
} // namespace gloriosus
