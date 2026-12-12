#include "model_discovery.h"

#include "../../models/catalog_values.h"

#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QCoroNetworkReply>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <stdexcept>

namespace gloriosus::inference::openai {
namespace {

constexpr qsizetype max_body = 1024 * 1024;
constexpr qsizetype max_models = 4096;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Feature = OperationDescriptor::Feature;

std::optional<quint64> positive_integer(QJsonValue value)
{
    const auto number = value.toInteger();
    return number > 0 ? std::optional{static_cast<quint64>(number)} : std::nullopt;
}

QString display_text(const QJsonValue &value, qsizetype limit)
{
    auto text = value.toString().simplified();
    if (text.size() > limit || !text.isValidUtf16() || text.contains(QChar::Null))
        return {};
    return text;
}

std::vector<Modality> modalities(const QJsonValue &value)
{
    std::vector<Modality> result;
    for (const auto &item : value.toArray()) {
        const auto text = item.toString();
        for (const auto &[name, modality] : {
                std::pair{"text", Modality::Text}, {"image", Modality::Image},
                {"audio", Modality::Audio}, {"video", Modality::Video},
                {"document", Modality::Document}}) {
            if (text == QLatin1String(name) && std::ranges::find(result, modality) == result.end())
                result.push_back(modality);
        }
    }
    return result;
}

bool is_llama(const QJsonObject &item)
{
    const auto owner = item.value(QStringLiteral("owned_by")).toString();
    return owner == QStringLiteral("llamacpp") || owner == QStringLiteral("llama.cpp");
}

void read_parameters(OperationDescriptor &operation, const QJsonArray &supported,
                     const QJsonObject &constraints, const QJsonObject &defaults)
{
    using Parameter = InferenceParameter;
    struct Spec {
        const char *key;
        const char *label;
        const char *help;
        std::optional<Parameter> parameter;
        double minimum;
        double maximum;
        const char *type = "number";
    };
    static constexpr Spec specs[]{
        {"temperature", "Temperature", "Controls variation in the generated text.", Parameter::Temperature, 0, 100},
        {"top_p", "Top P", "Limits sampling to the most probable tokens up to this cumulative probability.", Parameter::TopP, 0, 1},
        {"top_k", "Top K", "Limits sampling to this many candidate tokens.", Parameter::TopK, 0, 4294967295.0, "integer"},
        {"repeat_penalty", "Repeat penalty", "Discourages reuse of recent tokens.", Parameter::RepetitionPenalty, 0, 100},
        {"max_tokens", "Maximum output tokens", "Sets the token allowance for the reply.", Parameter::MaxOutputTokens, 1, 1'000'000, "integer"},
        {"frequency_penalty", "Frequency penalty", "Discourages tokens in proportion to how often they appear.", Parameter::FrequencyPenalty, -2, 2},
        {"presence_penalty", "Presence penalty", "Discourages tokens that are already present.", Parameter::PresencePenalty, -2, 2},
        {"seed", "Seed", "Sets the sampling seed when the endpoint supports reproducibility.", Parameter::Seed, 0, 9'007'199'254'740'991.0, "integer"},
        {"min_p", "Min P", "Discards tokens that are unlikely relative to the most likely token.", {}, 0, 1},
        {"typical_p", "Typical P", "Prioritizes tokens near the expected information content.", {}, 0, 1},
        {"cache_prompt", "Cache prompt", "Lets the model server reuse compatible prompt processing.", {}, 0, 1, "boolean"},
        {"timings_per_token", "Per-token timings", "Requests provider timing statistics as the reply streams.", {}, 0, 1, "boolean"},
    };
    for (const auto &spec : specs) {
        const auto key = QString::fromLatin1(spec.key);
        if (!supported.contains(key) || std::ranges::find(operation.parameters, key, &ParameterDescriptor::key) != operation.parameters.end())
            continue;
        const auto type = QString::fromLatin1(spec.type);
        const auto limits = constraints.value(key).toObject();
        QJsonObject schema{{"type", type}};
        if (type != "boolean") {
            schema["minimum"] = std::max(spec.minimum, limits.value("minimum").toDouble(spec.minimum));
            schema["maximum"] = std::min(spec.maximum, limits.value("maximum").toDouble(spec.maximum));
            if (schema.value("minimum").toDouble() > schema.value("maximum").toDouble())
                continue;
            const auto step = limits.value("multipleOf").toDouble();
            if (step > 0)
                schema["multipleOf"] = step;
        }
        const auto value = defaults.value(key);
        operation.parameters.push_back({key, QCoreApplication::translate("ChatParameters", spec.label),
            QCoreApplication::translate("ChatParameters", spec.help), schema,
            value.isDouble() || value.isBool() ? std::optional{value} : std::nullopt, spec.parameter, Support::Supported});
    }
    const auto choices = constraints.value("reasoning_effort").toObject().value("enum").toArray();
    if (!choices.isEmpty() && std::ranges::find(operation.parameters, QStringLiteral("reasoning_effort"),
             &ParameterDescriptor::key) == operation.parameters.end()) {
        QJsonArray supported_choices;
        for (const auto &choice : choices)
            if (choice.isString() && choice.toString().size() <= 16 && !supported_choices.contains(choice))
                supported_choices.append(choice);
        if (supported_choices.isEmpty())
            return;
        const auto value = defaults.value("reasoning_effort");
        operation.parameters.push_back({QStringLiteral("reasoning_effort"), QCoreApplication::translate("ChatParameters", "Reasoning effort"),
            {}, QJsonObject{{"type", "string"}, {"enum", supported_choices}},
            supported_choices.contains(value) ? std::optional{value} : std::nullopt, Parameter::ReasoningEffort, Support::Supported});
    }
}

void read_capabilities(ModelDescriptor &model, const QJsonObject &item)
{
    const auto architecture = item.value(QStringLiteral("architecture")).toObject();
    auto input = modalities(architecture.value(QStringLiteral("input_modalities")));
    auto output = modalities(architecture.value(QStringLiteral("output_modalities")));
    ModalityCombination combination;
    for (const auto modality : input) {
        auto &target = modality == Modality::Text ? combination.requiredInput : combination.optionalInput;
        target.push_back(modality);
    }
    combination.output = std::move(output);

    OperationDescriptor operation;
    const auto capabilities = item.value(QStringLiteral("capabilities")).toObject();
    for (const auto &[name, feature] : {
            std::pair{"tool_calling", Feature::ToolCalling}, {"reasoning", Feature::Reasoning},
            {"structured_output", Feature::StructuredOutput}, {"streaming", Feature::StreamingOutput}}) {
        const auto value = capabilities.value(QLatin1String(name));
        if (value.isBool())
            operation.features.push_back({feature, value.toBool() ? Support::Supported : Support::Unsupported});
    }
    const auto parameters = item.value(QStringLiteral("supported_parameters")).toArray();
    for (const auto &[name, feature] : {std::pair{"tools", Feature::ToolCalling},
             {"structured_outputs", Feature::StructuredOutput}}) {
        if (parameters.contains(QString::fromLatin1(name)) &&
            std::ranges::find(operation.features, feature, &OperationDescriptor::FeatureSupport::feature) ==
                operation.features.end())
            operation.features.push_back({feature, Support::Supported});
    }
    auto constraints = item.value("parameter_constraints").toObject();
    if (item.value("reasoning_efforts").isArray() && !constraints.contains("reasoning_effort"))
        constraints["reasoning_effort"] = QJsonObject{{"enum", item.value("reasoning_efforts")}};
    read_parameters(operation, parameters, constraints, item.value("default_parameters").toObject());
    if (!input.empty() || !combination.output.empty())
        operation.combinations.push_back(std::move(combination));
    if (!operation.combinations.empty() || !operation.features.empty() || !operation.parameters.empty())
        model.operations.push_back(std::move(operation));
}

ModelDescriptor read_model(const QJsonObject &item)
{
    ModelDescriptor model;
    model.id.model = item.value(QStringLiteral("id")).toString();
    catalog::validate_native_id(model.id.model);
    model.name = display_text(item.value(QStringLiteral("name")), 1024);
    if (model.name.isEmpty())
        model.name = display_text(item.value(QStringLiteral("display_name")), 1024);
    if (model.name.isEmpty())
        model.name = model.id.model;
    model.group = display_text(item.value(QStringLiteral("family")), 256);
    model.description = display_text(item.value(QStringLiteral("description")), 4096);
    const auto meta = item.value(QStringLiteral("meta")).toObject();
    const auto listed_context = positive_integer(item.value(QStringLiteral("context_length")));
    const auto runtime_context = positive_integer(meta.value(QStringLiteral("n_ctx")));
    if (is_llama(item)) {
        // The router's context_length is GGUF training metadata, even on a loaded row.
        model.contextTokens = runtime_context;
        const auto trained = positive_integer(meta.value(QStringLiteral("n_ctx_train")));
        model.training_context_tokens = trained ? trained : listed_context;
    } else {
        model.contextTokens = listed_context ? listed_context : runtime_context;
    }
    model.max_input_tokens = positive_integer(item.value(QStringLiteral("max_input_tokens")));
    model.max_output_tokens = positive_integer(item.value(QStringLiteral("max_output_tokens")));
    if (!model.max_output_tokens)
        model.max_output_tokens = positive_integer(item.value(QStringLiteral("max_completion_tokens")));

    const auto status = item.value(QStringLiteral("status")).toObject();
    const auto state = status.value(QStringLiteral("value")).toString();
    using State = ModelDescriptor::LoadState;
    if (status.value(QStringLiteral("failed")).toBool())
        model.loadState = State::Failed;
    else if (state == QStringLiteral("loaded"))
        model.loadState = State::Loaded;
    else if (state == QStringLiteral("loading"))
        model.loadState = State::Loading;
    else if (state == QStringLiteral("unloaded") || state == QStringLiteral("sleeping"))
        model.loadState = State::Unloaded;

    const auto defaults = item.value(QStringLiteral("default_parameters")).toObject();
    const auto temperature = defaults.value(QStringLiteral("temperature")).toDouble(-1);
    const auto top_p = defaults.value(QStringLiteral("top_p")).toDouble(-1);
    if (temperature >= 0)
        model.defaults.temperature = temperature;
    if (top_p >= 0 && top_p <= 1)
        model.defaults.top_p = top_p;
    model.defaults.max_output_tokens = positive_integer(defaults.value(QStringLiteral("max_output_tokens")));
    if (!model.defaults.max_output_tokens)
        model.defaults.max_output_tokens = positive_integer(defaults.value(QStringLiteral("max_tokens")));
    read_capabilities(model, item);
    return model;
}

struct ModelList {
    std::vector<ModelDescriptor> models;
    std::vector<size_t> llama_rows;
};

ModelList parse_models(const QByteArray &body)
{
    QJsonParseError error;
    const auto object = QJsonDocument::fromJson(body, &error).object();
    const auto data = object.value(QStringLiteral("data"));
    if (!data.isArray() || data.toArray().size() > max_models ||
        object.contains(QStringLiteral("error")) || object.value(QStringLiteral("has_more")).toBool()) {
        LFLOG_TRACE << "Discover models: invalid or incomplete list, Qt JSON error " << error.error;
        throw std::runtime_error{"The server did not return a complete model list."};
    }

    QSet<QString> ids;
    ModelList result;
    const auto rows = data.toArray();
    result.models.reserve(rows.size());
    for (const auto &item : rows) {
        auto model = read_model(item.toObject());
        if (ids.contains(model.id.model)) {
            LFLOG_TRACE << "Discover models: duplicate model ID";
            throw std::runtime_error{"The server returned duplicate model IDs."};
        }
        ids.insert(model.id.model);
        if (is_llama(item.toObject()))
            result.llama_rows.push_back(result.models.size());
        result.models.push_back(std::move(model));
    }
    return result;
}

const char *bool_state(const QJsonValue &value)
{
    if (!value.isBool())
        return "unknown";
    return value.toBool() ? "true" : "false";
}

const char *load_state(ModelDescriptor::LoadState state)
{
    using enum ModelDescriptor::LoadState;
    switch (state) {
    case Loaded: return "loaded";
    case Unloaded: return "unloaded";
    case Loading: return "loading";
    case Failed: return "failed";
    case Unknown: return "unknown";
    }
    return "unknown";
}

const char *feature_state(const OperationDescriptor *operation, Feature feature)
{
    if (!operation)
        return "unknown";
    const auto item = std::ranges::find(operation->features, feature, &OperationDescriptor::FeatureSupport::feature);
    if (item == operation->features.end())
        return "unknown";
    switch (item->support) {
    case Support::Supported: return "supported";
    case Support::Unsupported: return "unsupported";
    case Support::Unknown: return "unknown";
    }
    return "unknown";
}

QString modality_names(const std::vector<Modality> &modalities)
{
    QStringList names;
    for (const auto modality : modalities) {
        switch (modality) {
        case Modality::Text: names.append(QStringLiteral("text")); break;
        case Modality::Image: names.append(QStringLiteral("image")); break;
        case Modality::Audio: names.append(QStringLiteral("audio")); break;
        case Modality::Video: names.append(QStringLiteral("video")); break;
        case Modality::Document: names.append(QStringLiteral("document")); break;
        case Modality::Vector: names.append(QStringLiteral("vector")); break;
        }
    }
    return names.empty() ? QStringLiteral("unknown") : names.join(u',');
}

std::string capabilities_summary(const ModelDescriptor &model)
{
    const auto generation = std::ranges::find(model.operations, Operation::Generate, &OperationDescriptor::operation);
    const auto *operation = generation == model.operations.end() ? nullptr : &*generation;
    QJsonArray modes;
    if (operation) {
        for (const auto &combination : operation->combinations) {
            modes.append(QJsonObject{
                {"required_input", modality_names(combination.requiredInput)},
                {"optional_input", modality_names(combination.optionalInput)},
                {"output", modality_names(combination.output)}
            });
        }
    }
    const QJsonObject summary{
        {"model", model.id.model}, {"load_state", load_state(model.loadState)},
        {"tool_calling", feature_state(operation, Feature::ToolCalling)},
        {"reasoning", feature_state(operation, Feature::Reasoning)},
        {"structured_output", feature_state(operation, Feature::StructuredOutput)},
        {"streaming", feature_state(operation, Feature::StreamingOutput)},
        {"modalities", modes},
        {"context_tokens", model.contextTokens ? QJsonValue(qint64(*model.contextTokens)) : QJsonValue("unknown")},
        {"training_context_tokens", model.training_context_tokens
            ? QJsonValue(qint64(*model.training_context_tokens)) : QJsonValue("unknown")},
        {"max_input_tokens", model.max_input_tokens ? QJsonValue(qint64(*model.max_input_tokens)) : QJsonValue("unknown")},
        {"max_output_tokens", model.max_output_tokens ? QJsonValue(qint64(*model.max_output_tokens)) : QJsonValue("unknown")}
    };
    return QJsonDocument(summary).toJson(QJsonDocument::Compact).toStdString();
}

void apply_llama_props(ModelDescriptor &model, const QJsonObject &props)
{
    const auto generation = props.value(QStringLiteral("default_generation_settings")).toObject();
    auto context = positive_integer(generation.value(QStringLiteral("n_ctx")));
    if (!context)
        context = positive_integer(props.value(QStringLiteral("n_ctx")));
    if (context)
        model.contextTokens = context;

    const auto sampling = generation.value(QStringLiteral("params")).toObject();
    const auto temperature = sampling.value(QStringLiteral("temperature")).toDouble(-1);
    const auto top_p = sampling.value(QStringLiteral("top_p")).toDouble(-1);
    if (!model.defaults.temperature && temperature >= 0)
        model.defaults.temperature = temperature;
    if (!model.defaults.top_p && top_p >= 0 && top_p <= 1)
        model.defaults.top_p = top_p;

    QJsonArray sampling_parameters;
    for (auto parameter = sampling.begin(); parameter != sampling.end(); ++parameter)
        sampling_parameters.append(parameter.key());
    if (!sampling_parameters.isEmpty()) {
        if (model.operations.empty())
            model.operations.emplace_back();
        read_parameters(model.operations.front(), sampling_parameters, props.value("parameter_constraints").toObject(), sampling);
    }

    const auto capabilities = props.value(QStringLiteral("chat_template_caps")).toObject();
    const auto tools = capabilities.value(QStringLiteral("supports_tools"));
    const auto calls = capabilities.value(QStringLiteral("supports_tool_calls"));
    const bool unsupported = (tools.isBool() && !tools.toBool()) || (calls.isBool() && !calls.toBool());
    if (unsupported || (tools.toBool() && calls.toBool())) {
        if (model.operations.empty())
            model.operations.emplace_back();
        auto &features = model.operations.front().features;
        const auto current = std::ranges::find(features, Feature::ToolCalling, &OperationDescriptor::FeatureSupport::feature);
        if (current == features.end())
            features.push_back({Feature::ToolCalling, unsupported ? Support::Unsupported : Support::Supported});
    }
    const auto modalities = props.value(QStringLiteral("modalities")).toObject();
    ModalityCombination combination;
    for (const auto &[name, modality] : {std::pair{"vision", Modality::Image},
            {"audio", Modality::Audio}, {"video", Modality::Video}}) {
        if (modalities.value(QLatin1String(name)).toBool())
            combination.optionalInput.push_back(modality);
    }
    if (!combination.optionalInput.empty()) {
        if (model.operations.empty())
            model.operations.emplace_back();
        if (model.operations.front().combinations.empty()) {
            combination.requiredInput.push_back(Modality::Text);
            model.operations.front().combinations.push_back(std::move(combination));
        }
    }

    const auto chat_template = props.value(QStringLiteral("chat_template")).toString();
    if (!chat_template.isEmpty()) {
        const auto hash = QCryptographicHash::hash(chat_template.toUtf8(), QCryptographicHash::Sha256);
        model.metadata.insert(QStringLiteral("chat_template_sha256"), QString::fromLatin1(hash.toHex()));
    }
}

QUrl append_path(QUrl url, const QString &path)
{
    auto prefix = url.path(QUrl::FullyEncoded);
    while (prefix.endsWith(u'/'))
        prefix.chop(1);
    url.setPath(prefix + path, QUrl::StrictMode);
    return url;
}

struct DiscoveryReply {
    QByteArray body;
    int status;
    QNetworkReply::NetworkError error;
    bool expired;
    bool too_large;

    bool ok() const
    {
        return status == 200 && error == QNetworkReply::NoError && !expired && !too_large;
    }
};

QCoro::Task<DiscoveryReply> get_metadata(QNetworkAccessManager &network, QUrl url, const QString &secret,
                                         std::stop_token cancellation, std::chrono::milliseconds timeout)
{
    if (cancellation.stop_requested())
        throw std::runtime_error{"Model refresh cancelled."};
    QNetworkRequest request{url};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Accept", "application/json");
    if (!secret.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + secret.toUtf8());

    auto *reply = network.get(request);
    reply->setReadBufferSize(64 * 1024);
    QByteArray body;
    bool too_large = false;
    const auto drain = [&] {
        if (too_large)
            return;
        body += reply->read(max_body + 1 - body.size());
        too_large = body.size() > max_body;
        if (too_large)
            QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    };
    const auto read_connection = QObject::connect(reply, &QNetworkReply::readyRead, reply, drain);
    QTimer deadline;
    deadline.setSingleShot(true);
    bool expired = false;
    QObject::connect(&deadline, &QTimer::timeout, reply, [&] {
        expired = true;
        reply->abort();
    });
    deadline.start(timeout);
    const std::stop_callback cancel{cancellation, [reply] {
        QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    }};
    co_await reply;
    if (!too_large && reply->isReadable())
        drain();
    QObject::disconnect(read_connection);
    reply->deleteLater();
    if (cancellation.stop_requested())
        throw std::runtime_error{"Model refresh cancelled."};
    co_return DiscoveryReply{std::move(body),
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), reply->error(), expired, too_large};
}

} // namespace

QUrl model_list_url(const ProviderConfig &provider)
{
    return append_path(provider.endpoint,
        provider.options.value(QStringLiteral("models_path")).toString(QStringLiteral("/v1/models")));
}

QCoro::Task<std::vector<ModelDescriptor>> discover_openai(ProviderConfig provider, QString secret,
                                                          std::stop_token cancellation)
{
    QNetworkAccessManager network;
    const auto reply = co_await get_metadata(network, model_list_url(provider), secret, cancellation, 15s);
    if (reply.expired)
        throw std::runtime_error{"The server did not return a model list in time."};
    if (reply.too_large)
        throw std::runtime_error{"The model list exceeds the response size limit."};
    if (!reply.ok()) {
        LFLOG_TRACE << "Discover models: expected HTTP 200, observed " << reply.status
                    << ", Qt Network error " << reply.error;
        if (reply.status == 401 || reply.status == 403)
            throw std::runtime_error{"The server rejected access to its model list. Check the API key."};
        throw std::runtime_error{"Could not retrieve the model list. Check the server URL and model listing path."};
    }

    auto [models, llama_rows] = parse_models(reply.body);
    const auto provider_id = provider.id.isValid()
        ? provider.id.value.toString(QUuid::WithoutBraces).toStdString() : std::string("[preview]");
    LFLOG_DEBUG << "Model discovery for provider " << provider_id << ": " << models.size()
                << " listed, " << llama_rows.size() << " identified as llama.cpp";
    if (llama_rows.empty())
        LFLOG_DEBUG << "Model discovery: skipped GET /props because the listing did not identify llama.cpp models";
    const auto enrichment_deadline = Clock::now() + 5s;
    for (const auto index : llama_rows) {
        auto &model = models[index];
        auto url = append_path(provider.endpoint, QStringLiteral("/props"));
        if (model.loadState == ModelDescriptor::LoadState::Loaded) {
            // Encode reserved characters in native IDs, including literal plus and percent signs.
            url.setQuery(QStringLiteral("model=") + QString::fromLatin1(QUrl::toPercentEncoding(model.id.model)) +
                QStringLiteral("&autoload=false"), QUrl::StrictMode);
        } else if (models.size() != 1 || model.loadState != ModelDescriptor::LoadState::Unknown) {
            LFLOG_DEBUG << "Model discovery: skipped GET /props for " << model.id.model.toStdString()
                        << " (load state=" << load_state(model.loadState) << ")";
            continue;
        }
        // Unqualified /props on a single-model server is passive. On routers it describes the
        // router itself, which apply_llama_props rejects.
        const auto remaining = std::chrono::floor<std::chrono::milliseconds>(enrichment_deadline - Clock::now());
        if (remaining <= 0ms) {
            LFLOG_DEBUG << "Model discovery: /props time budget exhausted for provider " << provider_id;
            break;
        }
        const auto model_id = model.id.model.toStdString();
        LFLOG_DEBUG << "Model discovery: querying GET /props for " << model_id
                    << (url.hasQuery() ? " (model-scoped, autoload disabled)" : " (single-model lookup)");
        const auto reply = co_await get_metadata(network, url, secret, cancellation, std::min(remaining, 2'000ms));
        if (!reply.ok()) {
            LFLOG_DEBUG << "Model discovery: GET /props unavailable for " << model_id << ", HTTP " << reply.status
                        << ", Qt Network error " << reply.error << ", timed out=" << reply.expired
                        << ", size limit exceeded=" << reply.too_large;
            continue;
        }
        QJsonParseError error;
        const auto props = QJsonDocument::fromJson(reply.body, &error);
        if (!props.isObject()) {
            LFLOG_DEBUG << "Model discovery: invalid /props response for " << model_id
                        << ", expected a JSON object, Qt JSON error " << error.error;
            continue;
        }
        const auto values = props.object();
        if (values.value(QStringLiteral("role")) == QStringLiteral("router") ||
            values.value(QStringLiteral("model_alias")) != model.id.model) {
            LFLOG_DEBUG << "Model discovery: ignored /props for " << model_id
                        << ", response did not identify the requested model";
            continue;
        }
        const auto caps = values.value(QStringLiteral("chat_template_caps"));
        LFLOG_DEBUG << "Model discovery: applied GET /props for " << model_id
                    << ", reported endpoint_props=" << bool_state(values.value(QStringLiteral("endpoint_props")))
                    << ", chat template capabilities present=" << (caps.isObject() && !caps.toObject().isEmpty());
        LFLOG_TRACE << "Model discovery: /props template flags for " << model_id
                    << ", supports_tools=" << bool_state(caps.toObject().value(QStringLiteral("supports_tools")))
                    << ", supports_tool_calls=" << bool_state(caps.toObject().value(QStringLiteral("supports_tool_calls")));
        apply_llama_props(model, values);
    }
    for (const auto &model : models)
        LFLOG_TRACE << "Model discovery capabilities for provider " << provider_id << ": " << capabilities_summary(model);
    co_return models;
}

} // namespace gloriosus::inference::openai
