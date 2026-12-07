#pragma once

#include <gloriosus/iinferenceservice.h>

#include <memory>

namespace gloriosus {
namespace execution { class Registry; }

namespace inference {
class Accounting;

/** @brief Backend-local gateway. Registry and accounting outlive all awaited invocations. */
std::unique_ptr<IInferenceService> make_service(QString database_path, execution::Registry &registry,
                                                Accounting &accounting);
} // namespace inference
} // namespace gloriosus
