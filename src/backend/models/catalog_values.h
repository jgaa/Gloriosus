#pragma once

#include <gloriosus/provider.h>

namespace gloriosus::catalog {

inline constexpr auto openai_compatible = "openai-compatible";

void validate(const ProviderConfig &config);
void validate(const CredentialUpdate &credential);
void validate(const ModelConfig &config);
void validate(const ModelId &id);
void validate_inference_defaults(const InferenceOptions &defaults);
void validate_native_id(const QString &id);

QString encode(const QJsonObject &options);
QString encode(const InferenceOptions &defaults);
QString encode(const ModelOverrides &overrides);
QString encode(const ModelDescriptor &descriptor);
QJsonObject decode_options(const QString &json);
InferenceOptions decode_defaults(const QString &json);
ModelOverrides decode_overrides(const QString &json);
ModelDescriptor decode_descriptor(const ModelId &id, const QString &json);
ModelRecord resolve_model(ModelConfig config, std::optional<ModelDescriptor> discovered);

} // namespace gloriosus::catalog
