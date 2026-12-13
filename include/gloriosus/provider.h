#pragma once

#include "model.h"

#include <QUrl>

namespace gloriosus {

/** @brief A supported provider implementation, offered in the Add Provider UI.
 *  The stable type key is independent of the provider instance ID.
 *  Examples: openai-compatible, openai, anthropic, whisper-local.
 */
struct ProviderType {
    QString key;
    QString name;
    QString description;
    std::vector<ParameterDescriptor> parameters;
    bool supports_discovery = false;
};

/** @brief A user-configured provider instance.
 *  Multiple instances may share a type, endpoint or model names.
 *  Credentials are managed by the backend, never returned as plaintext here.
 */
struct ProviderConfig {
    enum class Deployment { LocalLibrary, LocalServer, RemoteServer, Cloud };
    ProviderId id;
    QString type;
    QString name;
    bool enabled = true;
    Deployment deployment = Deployment::RemoteServer; ///< LocalServer explicitly designates private inference infrastructure.
    QUrl endpoint;
    QJsonObject options; ///< Non-secret, validated type-specific settings (including endpoint paths).
    bool discovery_enabled = true;
    InferenceOptions defaults;
};

inline constexpr auto embedded_llama_type = "local-llama";
inline constexpr auto embedded_llama_model = "model";

inline bool private_inference_provider(ProviderConfig::Deployment deployment)
{
    return deployment == ProviderConfig::Deployment::LocalLibrary ||
           deployment == ProviderConfig::Deployment::LocalServer;
}

/** @brief Credential update; write-only, never included in events or queries. */
struct CredentialUpdate {
    enum class Action { Keep, Replace, Clear };
    Action action = Action::Keep;
    QString secret;
};

} // namespace gloriosus
