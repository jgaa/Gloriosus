#pragma once

#include <gloriosus/imcpservice.h>

#include "../../execution/execution_registry.h"

#include <memory>

namespace gloriosus {
class IEventSource;
namespace tools { class Gateway; }

namespace mcp {

class Service : public IMcpService {
public:
    virtual QCoro::Task<void> restore() = 0;
    virtual std::vector<execution::ToolPermission> permissions() const = 0;
};

std::unique_ptr<Service> make_service(QString database_path, IEventSource &events, tools::Gateway &gateway);

} // namespace mcp
} // namespace gloriosus
