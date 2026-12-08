#pragma once

#include <gloriosus/itoolprovider.h>
#include "../execution/execution_registry.h"

namespace gloriosus::tools {

std::shared_ptr<IToolProvider> calculator();
std::shared_ptr<IToolProvider> timeTools(const execution::Registry &executions);

} // namespace gloriosus::tools
