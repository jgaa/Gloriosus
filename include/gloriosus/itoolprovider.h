#pragma once

#include "tools.h"
#include "executioncontext.h"
#include <QCoroTask>

namespace gloriosus {

/** @brief Backend implementation of native or external tools.
 *  Only the authorized gateway may dispatch. External I/O still enforces
 *  policy at its actual boundary; this interface is not a sandbox.
 */
class IToolProvider {
public:
    virtual ~IToolProvider() = default;

    /** @brief Discover bounded descriptors for a configured provider instance. */
    virtual QCoro::Task<std::vector<ToolDescriptor>> discover(
        ExecutionContext context) = 0;

    /** @brief Execute exact canonical tool and revision after gateway validation. */
    virtual QCoro::Task<ToolResult> invoke(
        ToolId id, QString revision, ToolInvocation invocation,
        ExecutionContext context) = 0;
};

} // namespace gloriosus
