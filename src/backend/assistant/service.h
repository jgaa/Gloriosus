#pragma once

#include <gloriosus/iassistantservice.h>
#include <gloriosus/iassistantinvoker.h>
#include <gloriosus/ieventsource.h>
#include <gloriosus/imodelservice.h>

#include <functional>
#include <memory>

namespace gloriosus::assistant {

class Service : public IAssistantService, public IAssistantInvoker {
public:
    /** @brief Pin a resolved definition for a RAM chat or an active execution. */
    virtual std::shared_ptr<void> reference(AssistantId id, PersonalityId personality = {}) = 0;
};

std::unique_ptr<Service> make_service(QString path, IEventSource &events, IModelService *models,
    std::function<RootTemplate()> profile, IInferenceService *inference = nullptr);

QString compose_root(const RootTemplate &profile, const Resolved &assistant, const RootTemplate &local);
QCoro::Task<std::optional<ModelDescriptor>> select_model(IModelService *models,
    std::optional<ModelId> explicit_model, std::optional<ModelId> preferred_model);

} // namespace gloriosus::assistant
