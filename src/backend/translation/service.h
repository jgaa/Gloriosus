#pragma once

#include <gloriosus/itranslationservice.h>
#include <gloriosus/conversation.h>
#include <functional>
#include <memory>

namespace gloriosus {

class IInferenceService;
class IModelService;
namespace execution { class Registry; }

namespace translation {

std::unique_ptr<ITranslationService> make_service(IInferenceService &inference, IModelService &models,
    execution::Registry &registry, std::function<InferenceTimeouts()> timeouts);

} // namespace translation
} // namespace gloriosus
