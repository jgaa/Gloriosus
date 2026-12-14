#pragma once

#include <gloriosus/imodelservice.h>
#include <gloriosus/localmodel.h>
#include <gloriosus/ieventsource.h>

#include <memory>

namespace gloriosus {

namespace local_llama { class ResidencyManager; }
local_llama::ResidencyManager *local_residency_manager(IModelService *service);

/** @brief Backend-only catalog snapshot including credentials for one enabled model. */
struct InferenceTarget {
    ProviderConfig provider;
    ModelRecord model;
    QString secret;
    std::optional<LocalModelConfig> local;
    std::optional<ResidencyGroup> residency_group;
};
QCoro::Task<InferenceTarget> load_inference_target(QString database_path, ModelId model,
    bool include_credentials = true, bool verify_local_references = false);

/** @brief Open the local model catalog through the shared in-process contract.
 *  The database must be initialized and the event source must outlive the service.
 */
std::unique_ptr<IModelService> make_model_service(QString database_path, IEventSource &events);

} // namespace gloriosus
