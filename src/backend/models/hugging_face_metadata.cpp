#include "hugging_face_metadata.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>

#include <cmath>
#include <limits>
#include <stdexcept>

namespace gloriosus::repositories::hugging_face {
namespace {

constexpr auto max_files = 4096;

std::optional<quint64> count(const QJsonValue &value)
{
    const auto number = value.toInteger(-1);
    if (number < 0)
        return {};
    return static_cast<quint64>(number);
}

std::optional<QDateTime> date(const QJsonValue &value)
{
    const auto text = value.toString();
    if (text.size() > 40)
        return {};
    auto result = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!result.isValid()) {
        const auto day = QDate::fromString(text, Qt::ISODate);
        if (day.isValid())
            result = QDateTime(day, QTime(0, 0), QTimeZone::utc());
    }
    if (result.isValid() && result.timeSpec() == Qt::LocalTime)
        result.setTimeZone(QTimeZone::utc());
    return result.isValid() ? std::optional{result} : std::nullopt;
}

QStringList tags(const QJsonObject &object)
{
    QStringList result;
    for (const auto tag : object.value("tags").toArray()) {
        if (result.size() == 256)
            break;
        const auto label = tag.toString();
        if (!label.isEmpty() && label.size() <= 160)
            result.append(label.toLower());
    }
    return result;
}

Support boolean_support(const QJsonValue &value)
{
    if (!value.isBool())
        return Support::Unknown;
    return value.toBool() ? Support::Supported : Support::Unsupported;
}

ModelClaim alignment(const QJsonObject &row, const QStringList &labels, const QString &entry,
    const QString &key)
{
    const auto config = row.value("config").toObject();
    const auto card = row.value("cardData").toObject();
    if (const auto support = boolean_support(config.value(key)); support != Support::Unknown)
        return {support, ModelClaimSource::RepositoryMetadata};
    if (const auto support = boolean_support(card.value(key)); support != Support::Unknown)
        return {support, ModelClaimSource::ModelCard};
    if (labels.contains(key))
        return {Support::Supported, ModelClaimSource::ModelCard};

    const auto words = entry.toLower().split(QRegularExpression{QStringLiteral("[^a-z0-9]+")},
        Qt::SkipEmptyParts);
    const auto index = words.lastIndexOf(key);
    if (index >= 0 && (index == 0 || !QStringList{"no", "non", "not"}.contains(words[index - 1])))
        return {Support::Supported, ModelClaimSource::NameHeuristic};
    return {};
}

ModelArchitecture declared_architecture(const QJsonObject &object)
{
    const auto label = object.value("architecture").toString().toLower();
    if (label == "dense")
        return ModelArchitecture::Dense;
    if (label == "moe" || label == "mixture-of-experts")
        return ModelArchitecture::MixtureOfExperts;
    for (const auto key : {"num_local_experts", "num_experts", "n_routed_experts", "moe_num_experts",
            "expert_count"}) {
        if (const auto experts = count(object.value(key)))
            return *experts > 1 ? ModelArchitecture::MixtureOfExperts : ModelArchitecture::Dense;
    }
    return ModelArchitecture::Unknown;
}

ModelArchitecture known_model_type(const QJsonObject &config, const QJsonObject &gguf)
{
    const auto model_type = config.value("model_type").toString().toLower();
    const auto gguf_type = gguf.value("architecture").toString().toLower();
    const QStringList moe{"mixtral", "qwen2_moe", "qwen2moe", "qwen3_moe", "qwen3moe",
        "qwen3_vl_moe", "qwen3vlmoe", "gpt_oss", "gpt-oss", "llama4"};
    const QStringList dense{"llama", "mistral", "qwen2", "qwen3", "gemma", "gemma2", "gemma3"};
    if (moe.contains(model_type) || moe.contains(gguf_type))
        return ModelArchitecture::MixtureOfExperts;
    if (dense.contains(model_type) || dense.contains(gguf_type))
        return ModelArchitecture::Dense;
    return ModelArchitecture::Unknown;
}

void read_architecture(RepositoryModel &model, const QJsonObject &row, const QStringList &labels)
{
    const auto config = row.value("config").toObject();
    const auto gguf = row.value("gguf").toObject();
    for (const auto &data : {config, config.value("text_config").toObject(), gguf}) {
        if (const auto architecture = declared_architecture(data); architecture != ModelArchitecture::Unknown) {
            model.architecture = architecture;
            model.architecture_source = ModelClaimSource::RepositoryMetadata;
            return;
        }
    }
    if (const auto architecture = known_model_type(config, gguf); architecture != ModelArchitecture::Unknown) {
        model.architecture = architecture;
        model.architecture_source = ModelClaimSource::RepositoryMetadata;
        return;
    }
    const auto architecture = declared_architecture(row.value("cardData").toObject());
    const bool moe = labels.contains("moe") || labels.contains("mixture-of-experts");
    const bool dense = labels.contains("dense");
    if (architecture != ModelArchitecture::Unknown || moe != dense) {
        model.architecture = architecture != ModelArchitecture::Unknown ? architecture :
            (moe ? ModelArchitecture::MixtureOfExperts : ModelArchitecture::Dense);
        model.architecture_source = ModelClaimSource::ModelCard;
    }
}

struct Pipeline {
    const char *tag;
    Operation operation;
    std::vector<Modality> inputs;
    Modality output;
};

using enum Operation;
using enum Modality;
const Pipeline pipelines[] {
    {"text-generation", Generate, {Text}, Text},
    {"text2text-generation", Generate, {Text}, Text},
    {"image-text-to-text", Generate, {Image, Text}, Text},
    {"fill-mask", Generate, {Text}, Text},
    {"text-to-image", Generate, {Text}, Image},
    {"image-to-image", Edit, {Image}, Image},
    {"text-to-video", Generate, {Text}, Video},
    {"image-to-video", Generate, {Image}, Video},
    {"text-to-audio", Generate, {Text}, Audio},
    {"text-to-speech", Generate, {Text}, Audio},
    {"automatic-speech-recognition", Transcribe, {Audio}, Text},
    {"translation", Translate, {Text}, Text},
    {"feature-extraction", Embed, {Text}, Vector},
    {"image-feature-extraction", Embed, {Image}, Vector},
    {"image-to-text", Analyze, {Image}, Text},
    {"visual-question-answering", Analyze, {Image, Text}, Text},
    {"document-question-answering", Analyze, {Document, Text}, Text},
    {"question-answering", Analyze, {Text}, Text},
    {"summarization", Analyze, {Text}, Text},
    {"text-classification", Classify, {Text}, Text},
    {"image-classification", Classify, {Image}, Text},
    {"audio-classification", Classify, {Audio}, Text},
    {"video-classification", Classify, {Video}, Text},
};

using Feature = OperationDescriptor::Feature;
constexpr std::pair<Feature, const char *> feature_keys[] {
    {Feature::ToolCalling, "tool_calling"}, {Feature::Reasoning, "reasoning"},
    {Feature::StructuredOutput, "structured_output"}, {Feature::StreamingOutput, "streaming_output"},
    {Feature::StreamingInput, "streaming_input"}, {Feature::BidirectionalStreaming, "bidirectional_streaming"},
    {Feature::PromptCaching, "prompt_caching"}, {Feature::WordTimestamps, "word_timestamps"},
    {Feature::SpeakerDiarization, "speaker_diarization"},
};

void read_operations(RepositoryModel &model, const QJsonObject &row, const QStringList &labels)
{
    const auto card = row.value("cardData").toObject();
    auto pipeline = row.value("pipeline_tag").toString();
    auto source = ModelClaimSource::RepositoryMetadata;
    if (pipeline.isEmpty()) {
        pipeline = card.value("pipeline_tag").toString();
        source = ModelClaimSource::ModelCard;
    }
    const auto known = std::ranges::find_if(pipelines, [&pipeline](const Pipeline &item) {
        return pipeline == QLatin1StringView(item.tag);
    });
    if (known == std::end(pipelines))
        return;

    OperationDescriptor operation;
    operation.operation = known->operation;
    if (!known->inputs.empty())
        operation.combinations.push_back({known->inputs, {}, {known->output}});
    // Card capabilities are publisher claims for the declared pipeline only.
    const auto features = card.value("capabilities").toObject();
    for (const auto &[feature, key] : feature_keys) {
        auto support = boolean_support(features.value(key));
        if (support == Support::Unknown && operation.operation == Operation::Generate &&
                (feature == Feature::ToolCalling || feature == Feature::Reasoning) &&
                labels.contains(QString::fromLatin1(key).replace(u'_', u'-')))
            support = Support::Supported;
        if (support != Support::Unknown)
            operation.features.push_back({feature, support});
    }
    model.advertised_operation_source = source;
    if (!operation.features.empty())
        model.advertised_feature_source = ModelClaimSource::ModelCard;
    model.advertised_operations.push_back(std::move(operation));
}

bool contains_modality(const std::vector<Modality> &choices, Modality modality)
{
    return std::ranges::find(choices, modality) != choices.end();
}

bool matches_modalities(const ModalityCombination &combination, const ModelCapabilityFilter &filter)
{
    if (filter.input_alone && (!filter.input || std::ranges::any_of(combination.requiredInput,
            [&](Modality input) { return input != *filter.input; })))
        return false;
    return (!filter.input || contains_modality(combination.requiredInput, *filter.input) ||
            contains_modality(combination.optionalInput, *filter.input)) &&
        (!filter.output || contains_modality(combination.output, *filter.output));
}

bool supports(const RepositoryModel &model, const ModelCapabilityFilter &filter)
{
    return std::ranges::any_of(model.advertised_operations, [&](const auto &operation) {
        if (!filter.any_operation && operation.operation != filter.operation)
            return false;
        if (filter.feature && !std::ranges::any_of(operation.features, [&](const auto &feature) {
                return feature.feature == filter.feature && feature.support == Support::Supported;
            }))
            return false;
        if (!filter.input && !filter.output)
            return true;
        return std::ranges::any_of(operation.combinations, [&](const auto &combination) {
            return matches_modalities(combination, filter);
        });
    });
}

bool matches_claim(ModelFilterMatch filter, bool supported)
{
    switch (filter) {
    case ModelFilterMatch::Any: return true;
    case ModelFilterMatch::Require: return supported;
    case ModelFilterMatch::Exclude: return !supported;
    }
    return false;
}

bool valid_path(const QString &path)
{
    if (path.isEmpty() || path.size() > 512 || path.contains(u'\\') || path.contains(u':') ||
        std::ranges::any_of(path, [](QChar c) { return c.category() == QChar::Other_Control; }))
        return false;
    const auto segments = path.split(u'/');
    return std::ranges::none_of(segments, [](const auto &part) {
        return part.isEmpty() || part == "." || part == "..";
    });
}

QString file_format(const QString &lower_path)
{
    for (const QString format : {QStringLiteral("gguf"), QStringLiteral("safetensors"),
            QStringLiteral("onnx"), QStringLiteral("tflite")})
        if (lower_path.endsWith(u'.' + format))
            return format;
    return {};
}

struct WeightFiles {
    QMap<int, ModelPackageFile> parts;
    int count = 0;
    bool invalid = false;
};

struct Projector {
    ModelPackageFile file;
    QString family; // Qualified by its repository directory.
};

QString quantization(const QString &stem)
{
    static const QRegularExpression quant{QStringLiteral(
        "(?:^|[. _-])(IQ[1-4]_[A-Z0-9_]+|Q[2-8]_[A-Z0-9_]+|BF16|F16|F32|FP16|FP32)$"),
        QRegularExpression::CaseInsensitiveOption};
    return quant.match(stem).captured(1).toUpper();
}

QString family(const QString &stem)
{
    const auto quant = quantization(stem);
    if (quant.isEmpty() || quant.size() == stem.size())
        return stem.toLower();
    return stem.left(stem.size() - quant.size() - 1).toLower();
}

QString directory(const QString &path)
{
    return path.left(path.lastIndexOf(u'/') + 1);
}

std::optional<QString> projector_family(const QString &stem)
{
    static const QRegularExpression pattern{QStringLiteral(
        "^(?:mmproj(?:[. _-](.+))?|(.+)[. _-]mmproj(?:[. _-](?:bf16|f16|f32|fp16|fp32))?)$"),
        QRegularExpression::CaseInsensitiveOption};
    const auto match = pattern.match(stem);
    if (!match.hasMatch())
        return std::nullopt;
    auto label = match.captured(1) + match.captured(2);
    if (label.isEmpty() || quantization(label).size() == label.size())
        return QStringLiteral(""); // A generic projector.
    return family(label);
}

const Projector *associated_projector(const QString &stem, const QSet<QString> &siblings,
    const std::vector<Projector> &projectors)
{
    const auto dir = directory(stem);
    const auto target = dir + family(stem.mid(dir.size()));
    const Projector *result = nullptr;
    for (const auto &projector : projectors) {
        if (projector.family != target && !(projector.family == dir && siblings.size() == 1))
            continue;
        if (result)
            return nullptr;
        result = &projector;
    }
    return result;
}

} // namespace

bool accepts_prefix_response(int status, const QByteArray &range, const QByteArray &encoding,
    quint64 declared_size, quint64 requested_size, quint64 content_length, bool small_document)
{
    if (!requested_size || requested_size > declared_size || (!encoding.isEmpty() && encoding != "identity"))
        return false;
    if (status == 206)
        return range == "bytes 0-" + QByteArray::number(requested_size - 1) + '/' + QByteArray::number(declared_size);
    return status == 200 && small_document && requested_size == declared_size && content_length == requested_size;
}

CardFacts read_card_facts(const QByteArray &data, bool has_modification_files)
{
    using Requirement = ModelPackageLayout::RuntimeRequirement;
    CardFacts result;
    if (data.isEmpty()) {
        if (has_modification_files)
            result.requirement = Requirement::Unresolved;
        return result;
    }
    static const QRegularExpression modification{QStringLiteral(
        "\\b(?:requires?|required|must|only works|needs?)\\b.{0,220}"
        "\\b(?:patch(?:ed)?|fork|unmerged|custom (?:op|operator))\\b"
        "|\\b(?:patch|fork|custom operator)\\b.{0,100}\\b(?:required|mandatory)\\b")};
    static const QRegularExpression runtime_version{QStringLiteral(
        "\\b(?:requires?|required|must|only works|needs?)\\b.{0,220}"
        "\\b(?:newer|nightly|latest|commit)\\b")};
    static const QRegularExpression exception{QStringLiteral(
        "\\b(?:optional|already (?:integrated|merged|included)|no patch (?:is )?(?:needed|required))\\b")};
    static const QRegularExpression projector_type{QStringLiteral(
        "unknown projector type:\\s*([a-z0-9_.-]{1,48})")};
    for (const auto &raw : data.split('\n')) {
        const auto line = QString::fromUtf8(raw.left(1024)).toLower();
        if (line.contains(u"optional") && line.contains(u"projector"))
            result.optional_projector = true;
        const bool version_requirement = (line.contains(u"llama.cpp") || line.contains(u"ggml")) &&
            runtime_version.match(line).hasMatch();
        if (exception.match(line).hasMatch() || (!version_requirement && !modification.match(line).hasMatch()))
            continue;
        if (line.contains(u"fork") && !line.contains(u"upstream"))
            result.requirement = Requirement::ExternalModification;
        else if (result.requirement == Requirement::None)
            result.requirement = Requirement::Unresolved;
        const auto match = projector_type.match(line);
        if (match.hasMatch())
            result.projector_type = match.captured(1);
    }
    return result;
}

bool valid_artifact_path(const QString &path)
{
    return valid_path(path);
}

bool valid_entry(const QString &entry)
{
    static const QRegularExpression pattern{QStringLiteral(
        "\\A[A-Za-z0-9_][A-Za-z0-9._-]{0,95}(?:/[A-Za-z0-9_][A-Za-z0-9._-]{0,95})?\\z")};
    return entry.size() <= 193 && !entry.contains("..") && pattern.match(entry).hasMatch();
}

bool valid_revision(const QString &revision)
{
    static const QRegularExpression pattern{QStringLiteral("^[0-9a-f]{40}$")};
    return revision.size() == 40 && pattern.match(revision).hasMatch();
}

RepositoryModel read_model(const QJsonObject &row, ModelRepositoryId repository)
{
    RepositoryModel result;
    auto entry = row.value("id").toString();
    if (entry.isEmpty())
        entry = row.value("modelId").toString();
    if (!valid_entry(entry))
        return result;
    result.id = {repository, entry};
    QByteArray page{"https://huggingface.co"};
    bool safe = !entry.startsWith("api/") && !entry.contains("--") && !entry.endsWith(".git");
    for (const auto &part : entry.split(u'/')) {
        safe &= !part.endsWith(u'.') && !part.endsWith(u'-');
        page += "/" + QUrl::toPercentEncoding(part);
    }
    if (safe)
        result.web_page = QUrl::fromEncoded(page, QUrl::StrictMode);
    result.name = entry.section(u'/', -1);
    result.publisher = row.value("author").toString().left(160);
    if (result.publisher.isEmpty() && entry.contains(u'/'))
        result.publisher = entry.section(u'/', 0, 0);

    const auto card = row.value("cardData").toObject();
    result.description = card.value("description").toString().left(1600);
    result.created = date(row.value("createdAt"));
    result.updated = date(row.value("lastModified"));
    result.released = date(card.value("release_date"));
    if (const auto downloads = count(row.value("downloads")))
        result.downloads = ModelDownloadCount{*downloads, 30, false};
    result.lifetime_downloads = count(row.value("downloadsAllTime"));
    result.likes = count(row.value("likes"));
    const auto trending = row.value("trendingScore");
    if (trending.isDouble() && std::isfinite(trending.toDouble()))
        result.trending_score = trending.toDouble();

    const auto gated = row.value("gated");
    if (row.value("private").toBool())
        result.access = RepositoryModel::Access::Private;
    else if (gated.toBool() || gated == QStringLiteral("auto") || gated == QStringLiteral("manual"))
        result.access = RepositoryModel::Access::Gated;
    else if (gated.isBool() && row.value("private").isBool())
        result.access = RepositoryModel::Access::Public;

    const auto labels = tags(row);
    result.uncensored = alignment(row, labels, entry, "uncensored");
    result.abliterated = alignment(row, labels, entry, "abliterated");
    read_architecture(result, row, labels);
    read_operations(result, row, labels);
    const auto gguf = row.value("gguf").toObject();
    result.total_parameters = count(gguf.value("total"));
    if (!result.total_parameters)
        result.total_parameters = count(row.value("safetensors").toObject().value("total"));
    result.active_parameters = count(gguf.value("active"));
    return result;
}

bool matches(const RepositoryModel &model, const ModelSearchQuery &query)
{
    if (query.architecture && model.architecture != *query.architecture)
        return false;
    if (query.minimum_downloads && (!model.downloads || model.downloads->count < *query.minimum_downloads))
        return false;
    return matches_claim(query.uncensored, model.uncensored.support == Support::Supported) &&
        matches_claim(query.abliterated, model.abliterated.support == Support::Supported) &&
        std::ranges::all_of(query.capabilities, [&](const auto &filter) {
            return filter.match == ModelFilterMatch::Any || matches_claim(filter.match, supports(model, filter));
        });
}

QString remote_pipeline(const std::vector<ModelCapabilityFilter> &capabilities)
{
    for (const auto &filter : capabilities) {
        if (filter.match != ModelFilterMatch::Require || filter.any_operation || filter.input_alone)
            continue;
        const Pipeline *only = nullptr;
        for (const auto &pipeline : pipelines) {
            if (pipeline.operation != filter.operation ||
                !matches_modalities({pipeline.inputs, {}, {pipeline.output}}, filter))
                continue;
            if (only) {
                only = nullptr;
                break;
            }
            only = &pipeline;
        }
        if (only)
            return QString::fromLatin1(only->tag);
    }
    return {};
}

ListingDetails read_details(const QJsonObject &object, const RepositoryModelId &id,
    const QString &expected_revision)
{
    ListingDetails result;
    auto &details = result.details;
    details.model = read_model(object, id.repository);
    details.revision = object.value("sha").toString();
    if (details.model.id != id || !valid_revision(details.revision) ||
        (!expected_revision.isEmpty() && details.revision != expected_revision))
        throw std::runtime_error{"Hugging Face returned metadata for a different model or revision."};

    const auto siblings = object.value("siblings");
    if (!siblings.isArray() || siblings.toArray().size() > max_files)
        throw std::runtime_error{"Hugging Face file metadata is invalid or exceeds the file limit."};

    static const QRegularExpression shards{QStringLiteral("^(.*)-([0-9]{5})-of-([0-9]{5})$"),
        QRegularExpression::CaseInsensitiveOption};
    static const QRegularExpression auxiliary{QStringLiteral(
        "(?:^|[/._ -])(adapter|adapters|lora|loras|mmproj|projector|tokenizer|vocab|imatrix|"
        "controlnet|control[._ -]vector|vae|unet|text[._ -]encoder|draft|dspark|mtp|nextn|embedding|clip|output[._ -]tensor)(?:$|[/._ -])"),
        QRegularExpression::CaseInsensitiveOption};
    static const QRegularExpression malformed_shard{QStringLiteral("-[0-9]+-of-[0-9]+$"),
        QRegularExpression::CaseInsensitiveOption};
    static const QRegularExpression sha256{QStringLiteral("^[0-9a-fA-F]{64}$")};
    static const QRegularExpression sha1{QStringLiteral("^[0-9a-fA-F]{40}$")};
    QMap<QString, WeightFiles> weights;
    QSet<QString> seen;
    std::vector<Projector> projectors;
    const auto library = object.value("library_name").toString();
    for (const auto item : siblings.toArray()) {
        const auto file = item.toObject();
        const auto path = file.value("rfilename").toString();
        if (!valid_path(path) || seen.contains(path))
            throw std::runtime_error{"Hugging Face returned invalid or duplicate repository file paths."};
        seen.insert(path);
        const auto lower = path.toLower();
        const auto format = file_format(lower);
        const auto lfs = file.value("lfs").toObject();
        auto bytes = count(file.value("size"));
        if (!bytes)
            bytes = count(lfs.value("size"));
        if (lower == u"readme.md" && bytes)
            result.card = ModelPackageFile{path, "card", bytes};
        if (lower.endsWith(u".patch") || lower.endsWith(u".diff"))
            result.runtime_modification_files = true;
        if (format.isEmpty()) {
            details.other_format_files.push_back({QStringLiteral("repository file"), path, bytes});
            continue;
        }
        if (format != "gguf" || library == "diffusers") {
            details.other_format_files.push_back({format, path, bytes});
            continue;
        }
        if (library == "peft" || bytes == 0) {
            details.other_format_files.push_back({"auxiliary GGUF", path, bytes});
            continue;
        }
        const auto hash = lfs.value("sha256").toString();
        if (hash.size() == 64 && sha256.match(hash).hasMatch()) {
            result.digests.insert(path, QByteArray::fromHex(hash.toLatin1()));
        } else if (file.value("lfs").isUndefined() || file.value("lfs").isNull()) {
            // For an LFS entry the Git object is the pointer, not the artifact.
            const auto blob = file.value("blobId").toString();
            if (blob.size() == 40 && sha1.match(blob).hasMatch())
                result.git_blob_ids.insert(path, QByteArray::fromHex(blob.toLatin1()));
        }

        const auto stem = path.chopped(5);
        const auto dir = directory(stem);
        const auto projector = projector_family(stem.mid(dir.size()));
        if (projector) {
            projectors.push_back({{path, "projector", bytes}, dir + *projector});
            details.other_format_files.push_back({"projector", path, bytes});
            continue;
        }
        if (auxiliary.match(stem).hasMatch()) {
            details.other_format_files.push_back({"auxiliary GGUF", path, bytes});
            continue;
        }

        const auto split = shards.match(stem);
        if (!split.hasMatch() && malformed_shard.match(stem).hasMatch())
            continue;
        const auto key = split.hasMatch() ? split.captured(1) : stem;
        const int index = split.hasMatch() ? split.captured(2).toInt() : 1;
        const int total = split.hasMatch() ? split.captured(3).toInt() : 1;
        auto &group = weights[key];
        if (total < 1 || total > max_files || index < 1 || index > total ||
            (group.count && group.count != total) || group.parts.contains(index)) {
            group.invalid = true;
            continue;
        }
        group.count = total;
        group.parts.insert(index, {path, "weights", bytes});
    }

    QMap<QString, QSet<QString>> families;
    for (auto it = weights.cbegin(); it != weights.cend(); ++it) {
        const auto dir = directory(it.key());
        families[dir].insert(family(it.key().mid(dir.size())));
    }
    const auto gguf = object.value("gguf").toObject();
    const auto architecture = gguf.value("architecture").toString().toLower().left(80);
    for (auto it = weights.cbegin(); it != weights.cend(); ++it) {
        const auto &group = it.value();
        quint64 size = 0;
        bool complete = !group.invalid && group.parts.size() == group.count;
        for (const auto &part : group.parts) {
            if (!part.bytes || !*part.bytes || *part.bytes > std::numeric_limits<quint64>::max() - size) {
                complete = false;
                break;
            }
            size += *part.bytes;
        }
        if (!complete) {
            for (const auto &part : group.parts)
                details.other_format_files.push_back({"incomplete GGUF", part.relative_path, part.bytes});
            continue;
        }
        const auto dir = directory(it.key());
        const auto stem = it.key().mid(dir.size());
        ModelPackage package{{id, details.revision, group.parts.first().relative_path}, stem,
            {"gguf", architecture, quantization(stem), {}}};
        for (const auto &part : group.parts)
            package.layout.files.push_back(part);
        if (const auto *projector = associated_projector(it.key(), families.value(dir), projectors)) {
            if (projector->file.bytes && *projector->file.bytes &&
                *projector->file.bytes <= std::numeric_limits<quint64>::max() - size)
                package.layout.files.push_back(projector->file);
            else
                package.layout.runtime_requirement = ModelPackageLayout::RuntimeRequirement::Unresolved;
        } else if (!projectors.empty()) {
            package.layout.runtime_requirement = ModelPackageLayout::RuntimeRequirement::Unresolved;
        }
        details.packages.push_back(std::move(package));
    }
    return result;
}

} // namespace gloriosus::repositories::hugging_face
