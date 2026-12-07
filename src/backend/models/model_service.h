#pragma once

#include <gloriosus/imodelservice.h>
#include <gloriosus/ieventsource.h>

#include <memory>

namespace gloriosus {

/** @brief Open the local model catalog through the shared in-process contract.
 *  The database must be initialized and the event source must outlive the service.
 */
std::unique_ptr<IModelService> make_model_service(QString database_path, IEventSource &events);

} // namespace gloriosus
