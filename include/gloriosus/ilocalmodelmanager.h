#pragma once

#include "ilocalmodellease.h"
#include "localmodel.h"

#include <memory>

namespace gloriosus {

/** @brief Backend-local residency manager shared across invocations of one provider.
 *  Group membership comes from trusted configuration. Callers cannot override it.
 */
class ILocalModelManager {
public:
    virtual ~ILocalModelManager() = default;

    /** @brief Pin the requested model until the returned lease is destroyed.
     *  Coalesce concurrent loads. Honour each waiter's cancellation and deadline.
     *  Return a non-null lease or propagate failure through the task.
     */
    virtual QCoro::Task<std::unique_ptr<ILocalModelLease>> acquire(
        ModelId model, ExecutionContext context) = 0;

    /** @brief Evict an idle model. Return false when pinned or transitioning.
     *  Already unloaded counts as success. Never interrupt an active invocation.
     */
    virtual QCoro::Task<bool> unload(ModelId model) = 0;

    /** @brief Close admission, cancel pending work, drain pins and join workers.
     *  Idempotent. Complete before destroying the provider runtime or unloading code.
     */
    virtual QCoro::Task<void> shutdown() = 0;
};

} // namespace gloriosus
