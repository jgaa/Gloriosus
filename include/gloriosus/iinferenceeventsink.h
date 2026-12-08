#pragma once

#include "inference.h"
#include <QCoroTask>
#include <stop_token>

namespace gloriosus {

/** @brief Backend-local, backpressured inference event consumer. */
class IInferenceEventSink {
public:
    virtual ~IInferenceEventSink() = default;

    /** @brief Await consumption or bounded enqueueing of an event.
     *  Implementations must wake on cancellation and not buffer without limit.
     *  Statistics updates are cumulative snapshots scoped to this invocation.
     *  The provider must not retain this sink after its task completes.
     */
    virtual QCoro::Task<void> publish(InferenceEvent event, std::stop_token cancellation) = 0;
};

} // namespace gloriosus
