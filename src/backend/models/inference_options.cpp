#include "inference_options.h"

#include <QJsonArray>

#include <cmath>
#include <limits>
#include <stdexcept>

namespace gloriosus::catalog {
namespace {

using Parameter = InferenceParameter;
using Effort = ReasoningOptions::Effort;
constexpr std::array effort_names{"none", "minimal", "low", "medium", "high", "xhigh", "max"};

const auto numeric_limits = [](Parameter parameter) -> std::pair<double, double> {
    switch (parameter) {
    case Parameter::Temperature: return {0, 100};
    case Parameter::TopP: return {0, 1};
    case Parameter::TopK: return {0, std::numeric_limits<quint32>::max()};
    case Parameter::MaxOutputTokens: return {1, 1'000'000};
    case Parameter::FrequencyPenalty:
    case Parameter::PresencePenalty: return {-2, 2};
    case Parameter::RepetitionPenalty: return {0, 100};
    case Parameter::Seed: return {0, 9'007'199'254'740'991.0};
    default: return {0, 1};
    }
};

bool integer(Parameter type)
{
    return type == Parameter::TopK || type == Parameter::MaxOutputTokens || type == Parameter::Seed;
}

template<class Options, class Apply>
bool numeric_field(Options &options, Parameter type, Apply apply)
{
    switch (type) {
    case Parameter::Temperature: apply(options.temperature); break;
    case Parameter::TopP: apply(options.top_p); break;
    case Parameter::TopK: apply(options.top_k); break;
    case Parameter::MaxOutputTokens: apply(options.max_output_tokens); break;
    case Parameter::FrequencyPenalty: apply(options.frequency_penalty); break;
    case Parameter::PresencePenalty: apply(options.presence_penalty); break;
    case Parameter::RepetitionPenalty: apply(options.repetition_penalty); break;
    case Parameter::Seed: apply(options.seed); break;
    default: return false;
    }
    return true;
}

bool supported_extension(const QString &key)
{
    return key == "min_p" || key == "typical_p" || key == "cache_prompt" || key == "timings_per_token";
}

} // namespace

std::vector<ParameterDescriptor> composer_parameters(const ModelDescriptor &model)
{
    std::vector<ParameterDescriptor> result;
    const auto generation = std::ranges::find(model.operations, Operation::Generate, &OperationDescriptor::operation);
    if (generation == model.operations.end())
        return result;
    const bool no_reasoning = std::ranges::any_of(generation->features, [](const auto &feature) {
        return feature.feature == OperationDescriptor::Feature::Reasoning && feature.support == Support::Unsupported;
    });
    for (auto parameter : generation->parameters) {
        if (parameter.support != Support::Supported || parameter.key.isEmpty())
            continue;
        if (parameter.parameter == Parameter::ReasoningEffort) {
            if (no_reasoning)
                continue;
            QJsonArray allowed;
            for (const auto &choice : parameter.schema.value("enum").toArray())
                if (choice.isString() && !choice.toString().isEmpty() && choice.toString().size() <= 64 && !allowed.contains(choice))
                    allowed.append(choice);
            if (allowed.isEmpty())
                continue;
            parameter.schema["enum"] = allowed;
            parameter.schema["type"] = "string";
        } else if (parameter.parameter) {
            InferenceOptions unused;
            if (!numeric_field(unused, *parameter.parameter, [](auto &) {}))
                continue;
            const auto [low, high] = numeric_limits(*parameter.parameter);
            parameter.schema["minimum"] = std::max(low, parameter.schema.value("minimum").toDouble(low));
            const auto maximum = *parameter.parameter == Parameter::MaxOutputTokens && model.max_output_tokens
                ? std::min(high, double(*model.max_output_tokens)) : high;
            parameter.schema["maximum"] = std::min(maximum, parameter.schema.value("maximum").toDouble(maximum));
            if (parameter.schema.value("minimum").toDouble() > parameter.schema.value("maximum").toDouble())
                continue;
            parameter.schema["type"] = integer(*parameter.parameter) ? "integer" : "number";
        } else if (!supported_extension(parameter.key)) {
            continue;
        }
        if (std::ranges::none_of(result, [&](const auto &existing) {
                return parameter.key == existing.key || (parameter.parameter && parameter.parameter == existing.parameter);
            }))
            result.push_back(std::move(parameter));
    }
    return result;
}

QJsonValue parameter_value(const InferenceOptions &values, const ParameterDescriptor &parameter)
{
    if (!parameter.parameter)
        return values.extensions.value(parameter.key);
    if (parameter.parameter == Parameter::ReasoningEffort) {
        if (values.reasoning && values.reasoning->provider_effort)
            return *values.reasoning->provider_effort;
        if (values.reasoning && values.reasoning->effort)
            return QLatin1String(effort_names.at(std::size_t(*values.reasoning->effort)));
        return {};
    }
    QJsonValue result;
    numeric_field(values, *parameter.parameter, [&](const auto &field) {
        if (field)
            result = QJsonValue(double(*field));
    });
    return result;
}

void set_parameter(InferenceOptions &options, const ParameterDescriptor &parameter, const QJsonValue &value)
{
    const bool reset = value.isNull() || value.isUndefined();
    const auto invalid = [] { return std::invalid_argument{"Select a supported parameter value within the model’s range."}; };
    if (parameter.parameter == Parameter::ReasoningEffort) {
        if (reset) {
            if (options.reasoning) {
                options.reasoning->effort.reset();
                options.reasoning->provider_effort.reset();
                if (!options.reasoning->enabled && !options.reasoning->token_budget)
                    options.reasoning.reset();
            }
        } else {
            if (!value.isString() || !parameter.schema.value("enum").toArray().contains(value))
                throw invalid();
            if (!options.reasoning)
                options.reasoning.emplace();
            options.reasoning->effort.reset();
            options.reasoning->provider_effort = value.toString();
        }
        return;
    }
    const auto kind = parameter.schema.value("type").toString();
    const auto numeric = value.toDouble();
    if (!reset) {
        if (kind == "boolean") {
            if (!value.isBool())
                throw invalid();
        } else {
            const auto minimum = parameter.schema.value("minimum").toDouble(0);
            const auto maximum = parameter.schema.value("maximum").toDouble(1);
            const auto step = parameter.schema.value("multipleOf").toDouble();
            if (!value.isDouble() || !std::isfinite(numeric) || numeric < minimum || numeric > maximum ||
                (kind == "integer" && std::floor(numeric) != numeric) ||
                (step > 0 && std::abs(numeric / step - std::round(numeric / step)) > 1e-7))
                throw invalid();
        }
    }
    if (parameter.parameter) {
        numeric_field(options, *parameter.parameter, [&](auto &field) {
            using Value = typename std::remove_reference_t<decltype(field)>::value_type;
            if (reset)
                field.reset();
            else
                field = static_cast<Value>(numeric);
        });
    } else if (reset) {
        options.extensions.remove(parameter.key);
    } else {
        options.extensions.insert(parameter.key, value);
    }
}

void merge_options(InferenceOptions &current, const InferenceOptions &next)
{
    auto apply = [](auto &current, const auto &next) {
        if (next)
            current = next;
    };
    apply(current.temperature, next.temperature);
    apply(current.top_p, next.top_p);
    apply(current.top_k, next.top_k);
    apply(current.max_output_tokens, next.max_output_tokens);
    apply(current.frequency_penalty, next.frequency_penalty);
    apply(current.presence_penalty, next.presence_penalty);
    apply(current.repetition_penalty, next.repetition_penalty);
    apply(current.seed, next.seed);
    apply(current.streaming, next.streaming);
    apply(current.parallel_tool_calls, next.parallel_tool_calls);
    if (next.reasoning) {
        if (!current.reasoning)
            current.reasoning.emplace();
        apply(current.reasoning->enabled, next.reasoning->enabled);
        if (next.reasoning->effort || next.reasoning->provider_effort) {
            current.reasoning->effort = next.reasoning->effort;
            current.reasoning->provider_effort = next.reasoning->provider_effort;
        }
        apply(current.reasoning->token_budget, next.reasoning->token_budget);
    }
    for (auto it = next.extensions.begin(); it != next.extensions.end(); ++it)
        current.extensions.insert(it.key(), it.value());
}

} // namespace gloriosus::catalog
