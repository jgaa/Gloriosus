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

    /** @brief Built-in help catalog, independent of execution permissions. */
    virtual std::vector<ToolDescriptor> builtInTools() const { return {}; }

    /** @brief Discover bounded descriptors for a configured provider instance. */
    virtual QCoro::Task<std::vector<ToolDescriptor>> discover(
        ExecutionContext context) = 0;

    /** @brief Prepare without I/O. Invalid arguments/configuration may throw. */
    virtual ToolTarget prepare(const ToolId &, const QJsonObject &) const { return {}; }

    /** @brief Prepare a boundary using cancellable platform discovery where needed. */
    virtual QCoro::Task<ToolTarget> prepareTarget(const ToolId &id, const QJsonObject &args,
                                                  ExecutionContext) const
    {
        co_return prepare(id, args);
    }

    /** @brief Execute exact canonical tool and revision after gateway validation. */
    virtual QCoro::Task<ToolResult> invoke(
        ToolId id, QString revision, ToolTarget target, ToolInvocation invocation,
        ExecutionContext context) = 0;
};

} // namespace gloriosus
