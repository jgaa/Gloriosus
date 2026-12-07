#pragma once

#include "gloriosus.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <optional>
#include <vector>

namespace gloriosus {

/** @brief Metadata for a configurable parameter, not a provider wire field.
 *  Schema describes the allowed JSON value (type, enum, range, etc.).
 */
struct ParameterDescriptor {
    QString key;
    QString label;
    QString description;
    QJsonObject schema;
    std::optional<QJsonValue> defaultValue;
};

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
    std::vector<Feature> features;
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
    QJsonObject metadata;
};

} // namespace gloriosus
