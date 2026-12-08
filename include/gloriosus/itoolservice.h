#pragma once

#include "tools.h"
#include "executioncontext.h"
#include <QCoroTask>

namespace gloriosus {

/** @brief Backend-local gateway for catalog, validation, approval and dispatch. */
class IToolService {
public:
    virtual ~IToolService() = default;

    /** @brief Snapshot selected authorized declarations for an invocation.
     *  Gateway retains the alias mapping scoped to context and invocation.
     */
    virtual QCoro::Task<std::vector<AdvertisedTool>> advertise(
        InferenceId invocation, ExecutionContext context) = 0;

    /** @brief Resolve only advertised calls; enforce current policy and approval. */
    virtual QCoro::Task<ToolResult> invoke(
        ToolInvocation invocation, ExecutionContext context) = 0;
};

} // namespace gloriosus
