#pragma once

#include <gloriosus/iinferenceservice.h>

#include "session_log.h"

#include <functional>
#include <memory>

namespace gloriosus {
class IModelService;
namespace execution { class Registry; }

namespace inference {
class Accounting;
using CatalogAuthorization = std::function<bool(ExecutionId, InferenceId, const std::vector<ToolDefinition> &)>;

/** @brief Backend-local gateway. Registry and accounting outlive all awaited invocations. */
std::unique_ptr<IInferenceService> make_service(QString database_path, execution::Registry &registry,
                                                Accounting &accounting, SessionLog session_log = {},
                                                CatalogAuthorization catalog = {}, IModelService *models = nullptr);
} // namespace inference
} // namespace gloriosus
