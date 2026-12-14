#include "catalog_values.h"

#include <gloriosus/logging.h>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <type_traits>

#ifdef GLORIOSUS_LOCAL_LLAMA
#include "local_profile.h"
#endif

namespace gloriosus::catalog {
namespace {

constexpr int max_json_bytes = 128 * 1024;

void require(bool valid, const char *stage)
{
    if (!valid) {
        LFLOG_TRACE << "Validate model catalog: " << stage;
        throw std::invalid_argument{stage};
    }
}

bool valid_text(const QString &text, qsizetype max_length)
{
    return text.size() <= max_length && text.isValidUtf16() && !text.contains(QChar::Null);
}

bool valid_path(const QString &path)
{
    const auto url = QUrl::fromEncoded(path.toUtf8(), QUrl::StrictMode);
    const auto decoded = url.path(QUrl::FullyDecoded);
    return valid_text(path, 1024) && path.startsWith(u'/') && !decoded.startsWith(u"//") &&
           !path.contains(u'\\') && url.isValid() && url.isRelative() &&
           !url.hasFragment() && !url.hasQuery() && !decoded.contains(u'\\') &&
           std::ranges::none_of(decoded, [](QChar character) { return character.category() == QChar::Other_Control; }) &&
           !decoded.split(u'/').contains(QStringLiteral(".."));
}

// Versioned JSON field definitions for the typed values in the catalog.
template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, ReasoningOptions>
void fields(T &value, F field)
{
    field("enabled", value.enabled);
    field("effort", value.effort);
    field("token_budget", value.token_budget);
    field("provider_effort", value.provider_effort);
}

template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, InferenceOptions>
void fields(T &value, F field)
{
    field("temperature", value.temperature);
    field("top_p", value.top_p);
    field("top_k", value.top_k);
    field("max_output_tokens", value.max_output_tokens);
    field("frequency_penalty", value.frequency_penalty);
    field("presence_penalty", value.presence_penalty);
    field("repetition_penalty", value.repetition_penalty);
    field("seed", value.seed);
    field("reasoning", value.reasoning);
    field("streaming", value.streaming);
    field("parallel_tool_calls", value.parallel_tool_calls);
    field("extensions", value.extensions);
}

template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, ModalityCombination>
void fields(T &value, F field)
{
    field("required_input", value.requiredInput);
    field("optional_input", value.optionalInput);
    field("output", value.output);
}

template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, OperationDescriptor::FeatureSupport>
void fields(T &value, F field)
{
    field("feature", value.feature);
    field("support", value.support);
}

template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, ParameterDescriptor>
void fields(T &value, F field)
{
    field("key", value.key);
    field("label", value.label);
    field("description", value.description);
    field("schema", value.schema);
    field("default", value.defaultValue);
    field("parameter", value.parameter);
    field("support", value.support);
}

template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, OperationDescriptor>
void fields(T &value, F field)
{
    field("operation", value.operation);
    field("combinations", value.combinations);
    field("features", value.features);
    field("parameters", value.parameters);
    field("limits", value.limits);
}

template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, ModelOverrides>
void fields(T &value, F field)
{
    field("name", value.name);
    field("description", value.description);
    field("operations", value.operations);
    field("context_tokens", value.context_tokens);
    field("context_budget", value.context_budget);
    field("max_input_tokens", value.max_input_tokens);
    field("max_output_tokens", value.max_output_tokens);
    field("group", value.group);
    field("generation_features", value.generation_features);
    field("input_modalities", value.input_modalities);
    field("output_modalities", value.output_modalities);
}

template<class T, class F>
    requires std::is_same_v<std::remove_const_t<T>, ModelDescriptor>
void fields(T &value, F field)
{
    field("name", value.name);
    field("description", value.description);
    field("group", value.group);
    field("load_state", value.loadState);
    field("operations", value.operations);
    field("context_tokens", value.contextTokens);
    field("training_context_tokens", value.training_context_tokens);
    field("max_input_tokens", value.max_input_tokens);
    field("max_output_tokens", value.max_output_tokens);
    field("defaults", value.defaults);
    field("metadata", value.metadata);
}

constexpr auto last_value(Operation) { return Operation::Classify; }
constexpr auto last_value(ModelDescriptor::LoadState) { return ModelDescriptor::LoadState::Failed; }
constexpr auto last_value(Modality) { return Modality::Vector; }
constexpr auto last_value(Support) { return Support::Unsupported; }
constexpr auto last_value(OperationDescriptor::Feature) { return OperationDescriptor::Feature::SpeakerDiarization; }
constexpr auto last_value(InferenceParameter) { return InferenceParameter::ParallelToolCalls; }
constexpr auto last_value(ReasoningOptions::Effort) { return ReasoningOptions::Effort::Maximum; }

template<class T> QJsonValue to_json(const T &value);
template<class T> QJsonValue to_json(const std::vector<T> &values);
template<class T> void from_json(const QJsonValue &json, T &value);
template<class T> void from_json(const QJsonValue &json, std::vector<T> &values);

template<class T>
QJsonValue to_json(const std::optional<T> &value)
{
    return value ? to_json(*value) : QJsonValue{QJsonValue::Undefined};
}

template<class T>
QJsonValue to_json(const std::vector<T> &values)
{
    QJsonArray array;
    for (const auto &value : values)
        array.append(to_json(value));
    return array;
}

template<class T>
QJsonValue to_json(const T &value)
{
    if constexpr (std::is_enum_v<T>) {
        const auto ordinal = static_cast<int>(value);
        require(ordinal >= 0 && value <= last_value(value), "invalid catalog enum");
        return ordinal;
    } else if constexpr (std::is_unsigned_v<T> && !std::is_same_v<T, bool>) {
        return QString::number(static_cast<qulonglong>(value));
    } else if constexpr (std::is_same_v<T, double>) {
        require(std::isfinite(value), "non-finite inference option");
        return value;
    } else if constexpr (std::is_same_v<T, QString> || std::is_same_v<T, QJsonObject> ||
                         std::is_same_v<T, QJsonValue> || std::is_same_v<T, bool>) {
        return value;
    } else {
        QJsonObject object;
        fields(value, [&object](const char *name, const auto &member) {
            object.insert(QString::fromLatin1(name), to_json(member));
        });
        return object;
    }
}

template<class T>
void from_json(const QJsonValue &json, std::optional<T> &value)
{
    if (!json.isUndefined())
        from_json(json, value.emplace());
}

template<class T>
void from_json(const QJsonValue &json, std::vector<T> &values)
{
    require(json.isArray(), "expected catalog array");
    for (const auto &item : json.toArray())
        from_json(item, values.emplace_back());
}

template<class T>
void from_json(const QJsonValue &json, T &value)
{
    if constexpr (std::is_enum_v<T>) {
        const int ordinal = json.toInt(-1);
        require(ordinal >= 0 && ordinal <= static_cast<int>(last_value(T{})), "invalid stored catalog enum");
        value = static_cast<T>(ordinal);
    } else if constexpr (std::is_unsigned_v<T> && !std::is_same_v<T, bool>) {
        bool ok = false;
        const auto number = json.toString().toULongLong(&ok);
        require(ok && number <= std::numeric_limits<T>::max(), "invalid stored catalog integer");
        value = static_cast<T>(number);
    } else if constexpr (std::is_same_v<T, double>) {
        require(json.isDouble() && std::isfinite(json.toDouble()), "invalid stored inference option");
        value = json.toDouble();
    } else if constexpr (std::is_same_v<T, QString>) {
        require(json.isString(), "expected catalog string");
        value = json.toString();
    } else if constexpr (std::is_same_v<T, bool>) {
        require(json.isBool(), "expected catalog boolean");
        value = json.toBool();
    } else if constexpr (std::is_same_v<T, QJsonObject>) {
        require(json.isObject(), "expected catalog object");
        value = json.toObject();
    } else if constexpr (std::is_same_v<T, QJsonValue>) {
        value = json;
    } else {
        require(json.isObject(), "expected typed catalog object");
        const auto object = json.toObject();
        fields(value, [&object](const char *name, auto &member) {
            from_json(object.value(QString::fromLatin1(name)), member);
        });
    }
}

template<class T>
QString pack(const T &value)
{
    const auto bytes = QJsonDocument(QJsonObject{
        {QStringLiteral("version"), 1}, {QStringLiteral("data"), to_json(value)}
    }).toJson(QJsonDocument::Compact);
    require(bytes.size() <= max_json_bytes, "catalog JSON exceeds size limit");
    return QString::fromUtf8(bytes);
}

template<class T>
T unpack(const QString &json)
{
    const auto bytes = json.toUtf8();
    require(bytes.size() <= max_json_bytes, "stored catalog JSON exceeds size limit");
    const auto object = QJsonDocument::fromJson(bytes).object();
    const auto version = object.value(QStringLiteral("version"));
    if (version.toInt(-1) != 1) {
        LFLOG_TRACE << "Read model catalog: expected JSON version 1, observed " << version.toInt(-1);
        throw std::runtime_error{"Unsupported catalog data version."};
    }
    auto data = object.value(QStringLiteral("data"));
    if constexpr (std::is_same_v<T, ModelDescriptor>) {
        if (data.isObject() && !data.toObject().contains("metadata")) {
            auto legacy = data.toObject();
            legacy.insert("metadata", QJsonObject{});
            data = std::move(legacy);
        }
    }
    T value;
    from_json(data, value);
    require(to_json(value) == data, "unexpected fields or values in stored catalog JSON");
    return value;
}

QString normalized_key(const QString &key)
{
    auto normalized = key.toLower();
    normalized.remove(u'_');
    normalized.remove(u'-');
    return normalized;
}

void validate_extensions(const QJsonValue &value, int depth = 0)
{
    require(depth <= 32, "inference extensions exceed nesting limit");
    static const QSet<QString> credentials{
        QStringLiteral("authorization"), QStringLiteral("apikey"), QStringLiteral("accesstoken"),
        QStringLiteral("bearertoken"), QStringLiteral("credentials"), QStringLiteral("password"),
        QStringLiteral("secret"), QStringLiteral("cookie")
    };
    static const QSet<QString> request_fields{
        QStringLiteral("model"), QStringLiteral("messages"), QStringLiteral("input"),
        QStringLiteral("tools"), QStringLiteral("toolchoice"), QStringLiteral("functions"),
        QStringLiteral("functioncall"), QStringLiteral("stream"), QStringLiteral("streaming"),
        QStringLiteral("streamoptions"), QStringLiteral("endpoint"), QStringLiteral("baseurl"),
        QStringLiteral("url"), QStringLiteral("headers"), QStringLiteral("method"),
        QStringLiteral("body"), QStringLiteral("path"), QStringLiteral("host"),
        QStringLiteral("query"), QStringLiteral("extraheaders"), QStringLiteral("extrabody")
    };
    if (value.isArray()) {
        for (const auto &item : value.toArray())
            validate_extensions(item, depth + 1);
    } else if (value.isObject()) {
        const auto object = value.toObject();
        for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
            const auto key = normalized_key(it.key());
            require(!credentials.contains(key) && (depth > 0 || !request_fields.contains(key)),
                    "inference extensions contain a protected field");
            validate_extensions(it.value(), depth + 1);
        }
    }
}

void validate_defaults(const InferenceOptions &value)
{
    require(!value.temperature || *value.temperature >= 0, "temperature must be nonnegative");
    require(!value.top_p || (*value.top_p >= 0 && *value.top_p <= 1), "top-p must be between zero and one");
    require(!value.max_output_tokens || *value.max_output_tokens > 0, "output token default must be positive");
    validate_extensions(value.extensions);
}

QJsonObject discovery_metadata(const QJsonObject &metadata)
{
    QJsonObject result;
    for (const auto key : {"llama_cpp", "sleeping", "props_provisional"}) {
        const auto value = metadata.value(key);
        if (value.isBool())
            result.insert(key, value);
    }
    for (const auto key : {"listed_at", "props_observed_at"}) {
        const auto value = metadata.value(key).toInteger();
        if (value > 0)
            result.insert(key, value);
    }
    static const QRegularExpression sha256{QStringLiteral(R"(\A[0-9a-f]{64}\z)")};
    const auto hash = metadata.value("chat_template_sha256").toString();
    if (sha256.match(hash).hasMatch())
        result.insert("chat_template_sha256", hash);

    if (metadata.value("source") == QStringLiteral("GGUF metadata")) {
        result.insert("source", QStringLiteral("GGUF metadata"));
        const auto architecture = metadata.value("architecture").toString();
        static const QRegularExpression architecture_name{QStringLiteral(R"(\A[A-Za-z0-9._-]{1,64}\z)")};
        if (architecture_name.match(architecture).hasMatch())
            result.insert("architecture", architecture);
        const auto quantization = metadata.value("gguf_file_type").toInt(-1);
        if (quantization >= 0)
            result.insert("gguf_file_type", quantization);
        for (const auto *key : {"clip.has_vision_encoder", "clip.has_audio_encoder"}) {
            const auto value = metadata.value(QLatin1String(key));
            if (value.isBool())
                result.insert(QLatin1String(key), value);
        }
    }

    const auto normalize_observation = [](const QJsonObject &value) {
        QJsonObject observed;
        const auto source = value.value("source").toString();
        const auto timestamp = value.value("observed_at").toInteger();
        if (timestamp <= 0 || (source != "llama.cpp /props modalities" &&
            source != "llama.cpp /props chat_template_caps" && source != "model list architecture"))
            return observed;
        observed.insert("source", source);
        observed.insert("observed_at", timestamp);
        for (const auto key : {"supported", "provisional"}) {
            const auto flag = value.value(key);
            if (flag.isBool())
                observed.insert(key, flag);
        }
        return observed;
    };
    for (const auto key : {"template_tool_compatibility", "reasoning_effort_observation"}) {
        const auto observation = normalize_observation(metadata.value(key).toObject());
        if (!observation.isEmpty())
            result.insert(key, observation);
    }
    const auto inputs = metadata.value("native_inputs").toObject();
    QJsonObject observed_inputs;
    for (const auto type : {Modality::Image, Modality::Audio, Modality::Video}) {
        const auto key = QString::number(int(type));
        const auto observation = normalize_observation(inputs.value(key).toObject());
        if (observation.contains("supported"))
            observed_inputs.insert(key, observation);
    }
    if (!observed_inputs.isEmpty())
        result.insert("native_inputs", observed_inputs);
    return result;
}

void validate_descriptor(const ModelDescriptor &descriptor)
{
    require(valid_text(descriptor.name, 1024) && valid_text(descriptor.group, 256) &&
            valid_text(descriptor.description, 4096), "Invalid discovered model metadata.");
    for (const auto limit : {descriptor.contextTokens, descriptor.max_input_tokens, descriptor.max_output_tokens,
                             descriptor.training_context_tokens})
        require(!limit || *limit > 0, "Invalid discovered token limit.");
    validate_defaults(descriptor.defaults);
}

} // namespace

void validate(const ProviderConfig &config)
{
    require(valid_text(config.name, 256) && !config.name.trimmed().isEmpty(), "Enter a provider name.");
    if (config.type == QLatin1String(embedded_llama_type)) {
        require(config.deployment == ProviderConfig::Deployment::LocalLibrary && config.endpoint.isEmpty(),
                "Embedded llama requires a local deployment without a server URL.");
#ifdef GLORIOSUS_LOCAL_LLAMA
        local_llama::resolve_load_options(config.options, {}, {});
#else
        require(config.options.isEmpty(), "This build does not support embedded model loading options.");
#endif
        validate_defaults(config.defaults);
        return;
    }
    require(config.type == QLatin1String(openai_compatible), "Unsupported provider type.");
    const auto &url = config.endpoint;
    require(url.isValid() && !url.host().isEmpty() && valid_text(url.toString(), 2048) &&
            (url.scheme() == QStringLiteral("http") || url.scheme() == QStringLiteral("https")) &&
            url.authority().indexOf(u'@') < 0 && !url.hasQuery() && !url.hasFragment() &&
            !url.path().contains(u'\\') && url.port() != 0,
            "Enter an HTTP or HTTPS base URL without credentials, query, or fragment.");
    require(config.deployment >= ProviderConfig::Deployment::LocalServer &&
            config.deployment <= ProviderConfig::Deployment::Cloud, "Unsupported server deployment.");
    for (auto it = config.options.constBegin(); it != config.options.constEnd(); ++it) {
        require((it.key() == QStringLiteral("chat_path") || it.key() == QStringLiteral("models_path")) &&
                it.value().isString() && valid_path(it.value().toString()), "Invalid provider endpoint path.");
    }
    validate_defaults(config.defaults);
}

void validate(const CredentialUpdate &credential)
{
    switch (credential.action) {
    case CredentialUpdate::Action::Keep:
    case CredentialUpdate::Action::Clear:
        require(credential.secret.isEmpty(), "Unexpected credential contents.");
        return;
    case CredentialUpdate::Action::Replace:
        require(valid_text(credential.secret, 8192) && !credential.secret.trimmed().isEmpty() &&
                std::ranges::none_of(credential.secret, [](QChar c) { return c.category() == QChar::Other_Control; }),
                "Invalid API key.");
        return;
    }
    require(false, "Invalid credential action.");
}

void validate(const ModelId &id)
{
    require(id.provider.isValid(), "Select a configured provider.");
    validate_native_id(id.model);
}

void validate_native_id(const QString &id)
{
    require(valid_text(id, 1024) && !id.trimmed().isEmpty() &&
            std::ranges::none_of(id, [](QChar c) { return c.category() == QChar::Other_Control; }),
            "Enter a valid model ID.");
}

void validate_inference_defaults(const InferenceOptions &defaults)
{
    validate_defaults(defaults);
}

void validate(const ModelConfig &config)
{
    validate(config.id);
    const auto &value = config.overrides;
    require((!value.name || (valid_text(*value.name, 256) && !value.name->trimmed().isEmpty())) &&
            (!value.description || valid_text(*value.description, 4096)), "Invalid model name or description.");
    require(!value.group || (valid_text(*value.group, 256) && !value.group->trimmed().isEmpty()),
            "Invalid model group name.");
    for (const auto limit : {value.context_tokens, value.context_budget,
                            value.max_input_tokens, value.max_output_tokens})
        require(!limit || *limit > 0, "Model token limits must be positive.");
    require(!value.context_tokens || !value.context_budget || *value.context_budget <= *value.context_tokens,
            "Context budget exceeds the context window.");
    validate_defaults(config.defaults);
}

QString encode(const QJsonObject &options) { return pack(options); }
QString encode(const InferenceOptions &defaults) { return pack(defaults); }
QString encode(const ModelOverrides &overrides) { return pack(overrides); }
QJsonObject decode_options(const QString &json) { return unpack<QJsonObject>(json); }
InferenceOptions decode_defaults(const QString &json) { return unpack<InferenceOptions>(json); }
ModelOverrides decode_overrides(const QString &json) { return unpack<ModelOverrides>(json); }

QString encode(const ModelDescriptor &descriptor)
{
    validate_descriptor(descriptor);
    auto stored = descriptor;
    stored.metadata = discovery_metadata(descriptor.metadata);
    return pack(stored);
}

ModelDescriptor decode_descriptor(const ModelId &id, const QString &json)
{
    auto descriptor = unpack<ModelDescriptor>(json);
    descriptor.id = id;
    descriptor.metadata = discovery_metadata(descriptor.metadata);
    validate_descriptor(descriptor);
    return descriptor;
}

namespace {

QString infer_model_group(QStringView name)
{
    const auto separator = std::max(name.lastIndexOf(u'/'), name.lastIndexOf(u'\\'));
    const auto label = name.mid(separator + 1).trimmed();
    // Keep an attached generation (Qwen3-VL), or a separate version (Llama-3.1).
    // A separate number with a unit, such as 7B or 1.5B, describes model size.
    static const QRegularExpression base{
        QStringLiteral(R"(^[^\p{L}\d]*(?:Meta[\s_-]+(?=Llama))?(\d*\p{L}[\p{L}\p{M}]*))"
                       R"((?:(\d+)|[\s_-]+(\d+)(?:\.\d+)*(?![\d.\p{L}]))?)"),
        QRegularExpression::CaseInsensitiveOption
    };
    const auto match = base.matchView(label);
    if (!match.hasMatch())
        return label.isEmpty() ? name.toString() : label.toString();

    auto family = match.captured(1);
    if (family.compare(QLatin1String("qwen"), Qt::CaseInsensitive) == 0)
        family = QStringLiteral("Qwen");
    else if (family.compare(QLatin1String("rvn"), Qt::CaseInsensitive) == 0)
        family = QStringLiteral("RVN");
    return family + (match.hasCaptured(2) ? match.captured(2) : match.captured(3));
}

} // namespace

ModelRecord resolve_model(ModelConfig config, std::optional<ModelDescriptor> discovered)
{
    const auto &overrides = config.overrides;
    auto value = discovered.value_or(ModelDescriptor{});
    value.id = config.id;
    if (value.name.isEmpty())
        value.name = config.id.model;
    auto default_group = value.group.isEmpty() ? infer_model_group(value.name) : value.group;
    if (overrides.name)
        value.name = *overrides.name;
    value.group = overrides.group.value_or(default_group);
    if (overrides.description)
        value.description = *overrides.description;
    if (overrides.context_tokens)
        value.contextTokens = overrides.context_tokens;
    value.context_budget = overrides.context_budget;
    if (value.contextTokens && value.context_budget)
        value.context_budget = std::min(*value.contextTokens, *value.context_budget);
    if (overrides.max_input_tokens)
        value.max_input_tokens = overrides.max_input_tokens;
    if (overrides.max_output_tokens)
        value.max_output_tokens = overrides.max_output_tokens;
    if (overrides.operations)
        value.operations = *overrides.operations;
    if (overrides.generation_features || overrides.input_modalities || overrides.output_modalities) {
        auto operation = std::ranges::find(value.operations, Operation::Generate, &OperationDescriptor::operation);
        if (operation == value.operations.end()) {
            value.operations.emplace_back();
            operation = std::prev(value.operations.end());
        }
        if (overrides.generation_features) {
            for (const auto &feature : *overrides.generation_features) {
                std::erase_if(operation->features, [&](const auto &existing) {
                    return existing.feature == feature.feature;
                });
                operation->features.push_back(feature);
            }
        }

        if (overrides.input_modalities || overrides.output_modalities) {
            if (operation->combinations.empty())
                operation->combinations.emplace_back();
            auto &combinations = operation->combinations;
            if (overrides.input_modalities) {
                for (auto &combination : combinations) {
                    for (auto *input : {&combination.requiredInput, &combination.optionalInput})
                        std::erase_if(*input, [&](Modality modality) {
                            return std::ranges::find(*overrides.input_modalities, modality) ==
                                overrides.input_modalities->end();
                        });
                }
                for (const auto modality : *overrides.input_modalities) {
                    const auto contains = [modality](const auto &list) {
                        return std::ranges::find(list, modality) != list.end();
                    };
                    if (std::ranges::none_of(combinations, [&](const ModalityCombination &combination) {
                            return contains(combination.requiredInput) || contains(combination.optionalInput);
                        }))
                        combinations.front().optionalInput.push_back(modality);
                }
            }
            if (overrides.output_modalities) {
                for (auto &combination : combinations)
                    combination.output = *overrides.output_modalities;
            }
        }
    }
    return {std::move(config), std::move(discovered), std::move(value), std::move(default_group)};
}

} // namespace gloriosus::catalog
