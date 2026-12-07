#pragma once

#include <gloriosus/provider.h>

namespace gloriosus::catalog {

inline constexpr auto openai_compatible = "openai-compatible";

void validate(const ProviderConfig &config);
void validate(const CredentialUpdate &credential);
void validate(const ModelConfig &config);
void validate(const ModelId &id);

QString encode(const QJsonObject &options);
QString encode(const InferenceOptions &defaults);
QString encode(const ModelOverrides &overrides);
QJsonObject decode_options(const QString &json);
InferenceOptions decode_defaults(const QString &json);
ModelOverrides decode_overrides(const QString &json);
ModelDescriptor effective_model(const ModelConfig &config);

} // namespace gloriosus::catalog
