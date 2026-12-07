#pragma once

#include "inference.h"
#include <QCoroTask>

namespace gloriosus {

/** @brief Backend-local, backpressured inference event consumer. */
class IInferenceEventSink {
public:
    virtual ~IInferenceEventSink() = default;

    /** @brief Await consumption or bounded enqueueing of an event.
     *  Implementations must propagate failures/cancellation and not buffer without limit.
     */
    virtual QCoro::Task<void> publish(InferenceEvent event) = 0;
};

} // namespace gloriosus
