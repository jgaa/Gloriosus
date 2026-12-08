#include "model_discovery.h"

#include "../../models/catalog_values.h"

#include <gloriosus/logging.h>

#include <QCoroNetworkReply>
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
    if (!input.empty() || !combination.output.empty())
        operation.combinations.push_back(std::move(combination));
    if (!operation.combinations.empty() || !operation.features.empty())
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
    model.contextTokens = positive_integer(item.value(QStringLiteral("context_length")));
    if (!model.contextTokens)
        model.contextTokens = positive_integer(item.value(QStringLiteral("meta")).toObject().value(QStringLiteral("n_ctx")));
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

std::vector<ModelDescriptor> parse_models(const QByteArray &body)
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
    std::vector<ModelDescriptor> result;
    const auto rows = data.toArray();
    result.reserve(rows.size());
    for (const auto &item : rows) {
        auto model = read_model(item.toObject());
        if (ids.contains(model.id.model)) {
            LFLOG_TRACE << "Discover models: duplicate model ID";
            throw std::runtime_error{"The server returned duplicate model IDs."};
        }
        ids.insert(model.id.model);
        result.push_back(std::move(model));
    }
    return result;
}

} // namespace

QUrl model_list_url(const ProviderConfig &provider)
{
    auto url = provider.endpoint;
    auto prefix = url.path(QUrl::FullyEncoded);
    while (prefix.endsWith(u'/'))
        prefix.chop(1);
    const auto path = provider.options.value(QStringLiteral("models_path")).toString(QStringLiteral("/v1/models"));
    url.setPath(prefix + path, QUrl::StrictMode);
    return url;
}

QCoro::Task<std::vector<ModelDescriptor>> discover_openai(ProviderConfig provider, QString secret,
                                                          std::stop_token cancellation)
{
    if (cancellation.stop_requested())
        throw std::runtime_error{"Model refresh cancelled."};
    QNetworkAccessManager network;
    QNetworkRequest request{model_list_url(provider)};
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
    QObject::connect(reply, &QNetworkReply::readyRead, reply, drain);
    QTimer deadline;
    deadline.setSingleShot(true);
    bool expired = false;
    QObject::connect(&deadline, &QTimer::timeout, reply, [&] {
        expired = true;
        reply->abort();
    });
    deadline.start(std::chrono::seconds{15});
    const std::stop_callback cancel{cancellation, [reply] {
        QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    }};
    co_await reply;
    if (cancellation.stop_requested())
        throw std::runtime_error{"Model refresh cancelled."};
    if (expired)
        throw std::runtime_error{"The server did not return a model list in time."};
    if (!too_large && reply->isReadable())
        drain();
    if (too_large)
        throw std::runtime_error{"The model list exceeds the response size limit."};

    const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200 || reply->error() != QNetworkReply::NoError) {
        LFLOG_TRACE << "Discover models: expected HTTP 200, observed " << status
                    << ", Qt Network error " << reply->error();
        if (status == 401 || status == 403)
            throw std::runtime_error{"The server rejected access to its model list. Check the API key."};
        throw std::runtime_error{"Could not retrieve the model list. Check the server URL and model listing path."};
    }
    auto models = parse_models(body);
    LFLOG_DEBUG << "Discovered " << models.size() << " models";
    co_return models;
}

} // namespace gloriosus::inference::openai
