#pragma once

#include "localmodel.h"
#include "modelpackage.h"

#include <QCoroTask>
#include <stop_token>
#include <stdexcept>
#include <vector>

namespace gloriosus {

/** @brief Local inference bindings, imports and residency controls.
 *  Existing callers can use these through IModelService. Runtime bindings
 *  refer to the profile inventory by installed package ID.
 */
class ILocalModelService {
public:
    virtual ~ILocalModelService() = default;

    /** @brief Bind local GGUF files to a provider-scoped inference model.
     *  Trusted callers supply backend-resolved paths. Managed packages use
     *  this bridge after installation. The package inventory owns the files.
     */
    virtual QCoro::Task<ModelId> registerLocalModel(ProviderId, LocalModelConfig,
        std::optional<ModelId> = {}, std::stop_token = {})
    {
        throw std::invalid_argument{"Local model registration is unavailable."};
        co_return ModelId{};
    }

    /** Offer one published package to the embedded runtime. */
    virtual QCoro::Task<ModelId> bindInstalledPackage(ProviderId, InstalledPackageId, std::stop_token = {})
    {
        co_return ModelId{};
    }

    /** Register selected GGUF models or one directory by reference. */
    virtual QCoro::Task<void> importLocalModels(ProviderId, QStringList, bool,
        std::optional<ModelId> = {}, std::stop_token = {})
    {
        throw std::invalid_argument{"Local model registration is unavailable."};
        co_return;
    }

    virtual QCoro::Task<std::vector<ResidencyGroup>> residencyGroups(ProviderId)
    {
        co_return std::vector<ResidencyGroup>{};
    }

    /** Save a group or assign a model and its load overrides. */
    virtual QCoro::Task<void> configureLocalGroup(ResidencyGroup)
    {
        throw std::invalid_argument{"Embedded inference is unavailable."};
        co_return;
    }
    virtual QCoro::Task<void> configureLocalModel(ModelId, ResidencyGroupId, QJsonObject)
    {
        throw std::invalid_argument{"Embedded inference is unavailable."};
        co_return;
    }
    virtual QCoro::Task<void> setLocalModelLoaded(ModelId, bool, std::stop_token = {})
    {
        throw std::invalid_argument{"Embedded inference is unavailable."};
        co_return;
    }
    virtual QCoro::Task<void> shutdownLocalModels() { co_return; }
    virtual QString localModelState(const ModelId &) const { return {}; }

};

} // namespace gloriosus
