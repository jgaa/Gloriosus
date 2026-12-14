#pragma once

#include "provider.h"
#include "localmodel.h"
#include <QCoroTask>
#include <stop_token>
#include <stdexcept>

namespace gloriosus {

/** @brief Frontend-facing model catalog and provider configuration service. */
class IModelService {
public:
    virtual ~IModelService() = default;

    /** @brief Available implementation types, for Add Provider only. */
    virtual QCoro::Task<std::vector<ProviderType>> providerTypes() = 0;

    /** @brief Configured instances, including disabled ones; secrets excluded. */
    virtual QCoro::Task<std::vector<ProviderConfig>> providers() = 0;

    /** @brief Create an instance with a backend-assigned stable ID.
     *  A type can be instantiated repeatedly. Input ID must be invalid.
     */
    virtual QCoro::Task<ProviderId> addProvider(ProviderConfig config,
        CredentialUpdate credential) = 0;

    /** @brief Discover a draft without persisting it. The draft must have no assigned ID. */
    virtual QCoro::Task<std::vector<ModelDescriptor>> previewModels(ProviderConfig config,
        CredentialUpdate credential, std::stop_token cancellation = {}) = 0;

    /** @brief Save a draft and its preview from the same connection settings atomically. */
    virtual QCoro::Task<ProviderId> addProviderWithCatalog(ProviderConfig config,
        CredentialUpdate credential, std::vector<ModelDescriptor> preview) = 0;

    /** @brief Atomically create a new provider and its first manual model.
     *  Both input provider IDs must be invalid. Returns the assigned provider ID.
     */
    virtual QCoro::Task<ProviderId> addProviderWithModel(ProviderConfig config,
        CredentialUpdate credential, ModelConfig model) = 0;

    /** @brief Replace settings of an existing instance, preserving its ID/type.
     *  Credentials are write-only. Validate before persisting.
     */
    virtual QCoro::Task<void> updateProvider(ProviderConfig config,
        CredentialUpdate credential) = 0;

    /** @brief Remove an instance; invalidate its catalog, not historical messages.
     *  Active executions must be safely resolved or removal rejected.
     */
    virtual QCoro::Task<void> removeProvider(ProviderId id) = 0;

    /** @brief Cached catalog for enabled configured instances, for model selection.
     *  Never populate the picker with unconfigured provider types.
     */
    virtual QCoro::Task<std::vector<ModelDescriptor>> models() = 0;

    /** @brief All records for advanced settings, including disabled/manual models. */
    virtual QCoro::Task<std::vector<ModelRecord>> modelRecords(ProviderId provider) = 0;

    /** @brief Insert a manual model, rejecting an existing native ID on this instance. */
    virtual QCoro::Task<void> addModel(ModelConfig config) = 0;

    /** @brief Add or replace model settings without overwriting discovered metadata.
     *  A new record may be manually configured even without discovery.
     *  Validate options, capability overrides and protected request fields.
     */
    virtual QCoro::Task<void> configureModel(ModelConfig config) = 0;

    /** @brief Change whether an active model may appear in the model picker. */
    virtual QCoro::Task<void> setModelEnabled(ModelId id, bool enabled) = 0;

    /** @brief Remove a manual record or reset user configuration of a discovered model.
     *  Preserve history and statistics; resolve active invocations safely.
     */
    virtual QCoro::Task<void> removeModelConfig(ModelId id) = 0;

    /** Register a logical model. Managed downloads use the same path after completion. */
    virtual QCoro::Task<ModelId> registerLocalModel(ProviderId, LocalModelConfig,
        std::optional<ModelId> = {}, std::stop_token = {})
    {
        throw std::invalid_argument{"Local model registration is unavailable."};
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

    /** @brief Refresh stale passive metadata for the exact deployment.
     *  Private observations may only be retained in memory.
     */
    virtual QCoro::Task<std::optional<ModelDescriptor>> refreshCapabilities(
        ModelId, StoragePolicy, bool = false, std::stop_token = {})
    {
        co_return std::nullopt;
    }

    /** @brief Await discovery and an atomic catalog update for one configured instance.
     *  Publish catalog/status events and a terminal execution outcome.
     *  Reject disabled or unsupported discovery before assigning an execution ID.
     */
    virtual QCoro::Task<ExecutionId> refreshModels(ProviderId id, std::stop_token cancellation = {}) = 0;
};

} // namespace gloriosus
