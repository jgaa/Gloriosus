#pragma once

#include "iconversationservice.h"
#include "iassistantservice.h"
#include "imodelservice.h"
#include "imediaservice.h"
#include "ieventsource.h"

namespace gloriosus {

/** @brief Frontend-facing service boundary.
 *  Initial implementation is direct C++; future proxy may use gRPC.
 *  Services and event source are borrowed and outlive frontend consumers.
 *  The composition root owns the backend and coordinates shutdown.
 */
class IBackend {
public:
    virtual ~IBackend() = default;

    virtual IConversationService& conversations() = 0;
    virtual assistant::IAssistantService& assistants() = 0;
    virtual IModelService& models() = 0;
    virtual IMediaService& media() = 0;
    virtual IEventSource& events() = 0;

    /** @brief Request cancellation of any backend-owned execution.
     *  Completion is reported by the terminal event, not this acknowledgement.
     */
    virtual QCoro::Task<void> cancel(ExecutionId id) = 0;

    /** @brief Stop accepting work, cancel and join owned operations. */
    virtual QCoro::Task<void> shutdown() = 0;
};

} // namespace gloriosus
