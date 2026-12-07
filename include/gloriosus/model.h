#pragma once

#include "gloriosus.h"
#include "parameter.h"
#include "inferenceoptions.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <optional>
#include <vector>

namespace gloriosus {

/** @brief One supported combination of modalities.
 *  All required inputs must be present; optional inputs may be supplied.
 *  Outputs are the modalities available together in this combination.
 */
struct ModalityCombination {
    std::vector<Modality> requiredInput;
    std::vector<Modality> optionalInput;
    std::vector<Modality> output;
};

/** @brief Capabilities of one operation on this particular deployment. */
struct OperationDescriptor {
    enum class Feature {
        ToolCalling, Reasoning, StructuredOutput, StreamingOutput,
        StreamingInput, BidirectionalStreaming, PromptCaching,
        WordTimestamps, SpeakerDiarization
    };
    Operation operation = Operation::Generate;
    std::vector<ModalityCombination> combinations;
    struct FeatureSupport {
        Feature feature;
        Support support = Support::Unknown;
    };
    std::vector<FeatureSupport> features;
    std::vector<ParameterDescriptor> parameters;
    QJsonObject limits; ///< Validated operation-specific constraints.
};

/** @brief Discovered or configured model; absent capabilities are unknown.
 *  Do not assume that another deployment of the same model behaves identically.
 */
struct ModelDescriptor {
    enum class LoadState { Unknown, Unloaded, Loading, Loaded, Failed };
    ModelId id;
    QString name;
    QString description;
    LoadState loadState = LoadState::Unknown;
    std::vector<OperationDescriptor> operations;
    std::optional<quint64> contextTokens;
    std::optional<quint64> context_budget; ///< User's effective context budget.
    std::optional<quint64> max_input_tokens;
    std::optional<quint64> max_output_tokens;
    QJsonObject metadata;
    QString group;
    InferenceOptions defaults; ///< Defaults advertised by the model deployment.
};

/** @brief Explicit user overrides; absent fields inherit discovered/default values.
 *  An operations override replaces the capability description as a whole.
 *  The UI may edit individual entries by copying the effective description first.
 *  A context budget can narrow but never enlarge a known deployment limit.
 */
struct ModelOverrides {
    std::optional<QString> name;
    std::optional<QString> description;
    std::optional<std::vector<OperationDescriptor>> operations;
    std::optional<quint64> context_tokens;
    std::optional<quint64> max_input_tokens;
    std::optional<quint64> max_output_tokens;
    std::optional<quint64> context_budget;
    std::optional<QString> group;
    std::optional<std::vector<OperationDescriptor::FeatureSupport>> generation_features;
    std::optional<std::vector<Modality>> input_modalities;
    std::optional<std::vector<Modality>> output_modalities;
};

/** @brief Persistent model configuration, independent of discovery refreshes. */
struct ModelConfig {
    ModelId id;
    bool enabled = true;
    bool manual = false; ///< Retain as selectable when discovery omits it.
    ModelOverrides overrides;
    InferenceOptions defaults;
};

/** @brief Catalog record for advanced settings; effective values are resolved by backend. */
struct ModelRecord {
    ModelConfig config;
    std::optional<ModelDescriptor> discovered;
    ModelDescriptor effective;
    QString defaultGroup; ///< Advertised or inferred group before the user override.
};

} // namespace gloriosus
