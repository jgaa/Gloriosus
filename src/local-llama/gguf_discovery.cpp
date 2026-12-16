#include "gguf_discovery.h"
#include "llama_runtime.h"
#include <gloriosus/logging.h>

#include <gguf.h>
#include <llama-arch.h>
#include <common.h>

#include <QCoroFuture>
#include <QCryptographicHash>
#include <QDir>
#include <QDirListing>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QPromise>
#include <QHash>
#include <QtConcurrentRun>
#include <QtEndian>

#include <cstring>
#include <stdexcept>
#include <limits>
#include <regex>

namespace gloriosus::local_llama {
namespace {

constexpr quint64 max_header = 32 * 1024 * 1024;
constexpr auto max_tensors = 32768;
constexpr auto max_shards = 128;
constexpr auto max_models = 256;

void require(bool valid, const char *reason)
{
    if (!valid)
        throw std::invalid_argument{reason};
}

bool stopped(const ExecutionContext &context)
{
    return context.cancellation.stop_requested() ||
        (context.deadline && std::chrono::steady_clock::now() >= *context.deadline);
}

void check_interrupted(const ExecutionContext &context)
{
    if (stopped(context))
        throw std::runtime_error{"GGUF discovery was interrupted."};
}

using Gguf = std::unique_ptr<gguf_context, decltype(&gguf_free)>;

Gguf inspect_header(size_t (*reader)(void *, void *, uint64_t, size_t), void *source, quint64 limit,
    quint64 file_size, const ExecutionContext &context, const bool *prefix_exhausted = nullptr)
{
    check_interrupted(context);
    char header[24];
    require(reader(source, header, 0, sizeof(header)) == sizeof(header) &&
            QByteArrayView{header, 4} == "GGUF" &&
            qFromLittleEndian<quint64>(header + 8) <= max_tensors &&
            qFromLittleEndian<quint64>(header + 16) <= 4096,
            "A GGUF file has an invalid or oversized header.");
    Gguf result{gguf_init_from_callback(reader, source, 64 * 1024, limit,
        {.no_alloc = true, .ctx = nullptr}), gguf_free};
    check_interrupted(context);
    if (!prefix_exhausted || !*prefix_exhausted)
        require(result != nullptr, "A GGUF file has invalid or oversized metadata.");
    if (!result)
        return result;
    const auto tensors = gguf_get_n_tensors(result.get());
    const auto data_start = gguf_get_data_offset(result.get());
    require(tensors > 0 && data_start <= file_size, "A GGUF file contains no tensor data.");
    const auto last_offset = gguf_get_tensor_offset(result.get(), tensors - 1);
    const auto last_size = gguf_get_tensor_size(result.get(), tensors - 1);
    require(last_offset <= file_size - data_start && last_size <= file_size - data_start - last_offset,
            "A GGUF file has truncated tensor data.");
    return result;
}

Gguf inspect_file(const QString &path, const ExecutionContext &context)
{
    check_interrupted(context);
    const QFileInfo info(path);
    require(info.isAbsolute() && info.isFile() && info.suffix().compare(u"gguf", Qt::CaseInsensitive) == 0,
            "A registered GGUF file is unavailable or unsupported.");
    QFile file{path};
    require(file.open(QIODevice::ReadOnly), "A registered GGUF file could not be opened.");
    const auto file_size = static_cast<quint64>(file.size());
    struct Input {
        QFile &file;
        const ExecutionContext &context;
    } input{file, context};
    const auto reader = [](void *user, void *target, uint64_t offset, size_t count) -> size_t {
        const auto &source = *static_cast<const Input *>(user);
        if (stopped(source.context) ||
            (source.file.pos() != static_cast<qint64>(offset) && !source.file.seek(static_cast<qint64>(offset))))
            return 0;
        return static_cast<size_t>(std::max<qint64>(0, source.file.read(static_cast<char *>(target), count)));
    };
    return inspect_header(reader, &input, std::min(file_size, max_header), file_size, context);
}

QByteArrayView string_value(const gguf_context *metadata, const char *key)
{
    const auto id = gguf_find_key(metadata, key);
    return id >= 0 && gguf_get_kv_type(metadata, id) == GGUF_TYPE_STRING
        ? QByteArrayView(gguf_get_val_str(metadata, id)) : QByteArrayView{};
}

std::optional<quint64> unsigned_value(const gguf_context *metadata, const char *key)
{
    const auto id = gguf_find_key(metadata, key);
    if (id < 0)
        return std::nullopt;
    switch (gguf_get_kv_type(metadata, id)) {
    case GGUF_TYPE_UINT16: return gguf_get_val_u16(metadata, id);
    case GGUF_TYPE_UINT32: return gguf_get_val_u32(metadata, id);
    case GGUF_TYPE_UINT64: return gguf_get_val_u64(metadata, id);
    case GGUF_TYPE_INT32: {
        const auto value = gguf_get_val_i32(metadata, id);
        if (value >= 0)
            return static_cast<quint64>(value);
        break;
    }
    default: break;
    }
    throw std::invalid_argument{"A registered GGUF file has malformed numeric metadata."};
}

bool projector(const gguf_context *metadata)
{
    return string_value(metadata, "general.architecture") == "clip";
}

const QRegularExpression &shard_pattern()
{
    static const QRegularExpression expression{QStringLiteral(R"(^(.+)-(\d{5})-of-(\d{5})\.gguf$)"),
                                               QRegularExpression::CaseInsensitiveOption};
    return expression;
}

void resolve_directory(LocalModelConfig &model, const ExecutionContext &context)
{
    if (model.files.size() != 1)
        return;
    const QFileInfo directory{model.files.front()};
    if (!directory.isAbsolute() || !directory.isDir())
        return;
    constexpr int max_entries = 512;
    int entries = 0;
    QString primary;
    for (const auto &entry : QDirListing(directory.absoluteFilePath())) {
        check_interrupted(context);
        require(++entries <= max_entries, "Too many entries in the registered GGUF directory.");
        if (!entry.isFile() || entry.suffix().compare(u"gguf", Qt::CaseInsensitive) != 0)
            continue;
        const auto split = shard_pattern().match(entry.fileName());
        if (split.hasMatch() && split.captured(2).toInt() != 1)
            continue;
        if (projector(inspect_file(entry.filePath(), context).get()))
            continue;
        require(primary.isEmpty(), "Multiple models were found. Register a specific GGUF file from this directory.");
        primary = entry.filePath();
    }
    require(!primary.isEmpty(), "No GGUF model was found in the registered directory.");
    model.files = {std::move(primary)};
}

QStringList ordered_files(QStringList files, quint64 declared_count)
{
    if (declared_count == 1) {
        require(files.size() == 1, "A single-file GGUF model has multiple registered parts.");
        const auto match = shard_pattern().match(QFileInfo(files.front()).fileName());
        require(!match.hasMatch() || match.captured(3).toInt() == 1,
                "A split GGUF filename does not agree with the file metadata.");
        return files;
    }
    require(declared_count > 1 && declared_count <= max_shards,
            "A GGUF model exceeds the supported number of parts.");
    const QFileInfo primary{files.front()};
    const auto match = shard_pattern().match(primary.fileName());
    require(match.hasMatch() && match.captured(2).toInt() == 1 && match.captured(3).toULongLong() == declared_count,
            "Register the first part of the split GGUF model.");
    QStringList expected;
    for (quint64 index = 1; index <= declared_count; ++index) {
        const auto filename = QStringLiteral("%1-%2-of-%3.%4").arg(match.captured(1))
            .arg(index, 5, 10, QLatin1Char('0')).arg(match.captured(3), primary.suffix());
        expected.append(primary.dir().filePath(filename));
    }
    if (files.size() == 1)
        return expected;
    require(files.size() == expected.size(), "Registered GGUF model parts are missing.");
    for (qsizetype i = 0; i < files.size(); ++i)
        require(QFileInfo(files[i]).fileName() == QFileInfo(expected[i]).fileName(),
                "Registered GGUF model parts are out of order.");
    return files;
}

quint64 scalar(const gguf_context *metadata, const QByteArray &key, quint64 fallback = 0)
{
    const auto id = gguf_find_key(metadata, key.constData());
    if (id < 0)
        return fallback;
    if (gguf_get_kv_type(metadata, id) == GGUF_TYPE_ARRAY)
        return 0; // Per-layer geometry requires a separate estimator.
    return unsigned_value(metadata, key.constData()).value_or(0);
}

bool read_qwen_recurrent_geometry(const gguf_context *metadata, const QByteArray &prefix, GgufMemoryInfo &model)
{
    const auto kernel = scalar(metadata, prefix + "ssm.conv_kernel");
    const auto inner = scalar(metadata, prefix + "ssm.inner_size");
    const auto state = scalar(metadata, prefix + "ssm.state_size");
    const auto groups = scalar(metadata, prefix + "ssm.group_count");
    const auto heads = scalar(metadata, prefix + "ssm.time_step_rank");
    if (!kernel || kernel > 64 || !inner || inner > 65536 || !state || state > 1024 ||
        !groups || groups > 1024 || !heads || heads > 1024 || state * heads != inner)
        return false;
    const auto extra = scalar(metadata, prefix + "nextn_predict_layers");
    if (extra >= model.layers.size())
        return false;
    const auto cache_layers = model.layers.size() - extra;
    for (size_t layer = cache_layers; layer < model.layers.size(); ++layer)
        model.layers[layer].uses_cache = false;

    // Match the loader's hybrid cache layout: explicit recurrent layer flags
    // when present, otherwise the periodic dense-attention schedule.
    const auto flags_key = prefix + "attention.recurrent_layers";
    const auto flags = gguf_find_key(metadata, flags_key.constData());
    if (flags >= 0) {
        const auto type = gguf_get_kv_type(metadata, flags);
        if (type == GGUF_TYPE_BOOL) {
            for (auto &layer : model.layers)
                layer.recurrent = gguf_get_val_bool(metadata, flags);
        } else {
            if (type != GGUF_TYPE_ARRAY || gguf_get_arr_type(metadata, flags) != GGUF_TYPE_BOOL ||
                gguf_get_arr_n(metadata, flags) != model.layers.size())
                return false;
            const auto *values = static_cast<const quint8 *>(gguf_get_arr_data(metadata, flags));
            for (size_t layer = 0; layer < model.layers.size(); ++layer)
                model.layers[layer].recurrent = values[layer] != 0;
        }
    } else {
        const auto interval = scalar(metadata, prefix + "full_attention_interval", 4);
        if (!interval)
            return false;
        for (size_t layer = 0; layer < cache_layers; ++layer)
            model.layers[layer].recurrent = (layer + 1) % interval != 0;
    }

    model.recurrent_channels = inner + 2 * groups * state;
    model.recurrent_state = (kernel - 1) * model.recurrent_channels + state * inner;
    model.recurrent_heads = heads;
    return true;
}

void add_bytes(quint64 &total, quint64 bytes)
{
    require(bytes <= std::numeric_limits<quint64>::max() - total, "GGUF tensor sizes overflow.");
    total += bytes;
}

GgufModel inspect_model(LocalModelConfig model, LoadOptions options, const ExecutionContext &context,
    GgufMemoryInfo *memory = nullptr, const std::vector<GgufPrefix> *prefixes = nullptr)
{
    require(!model.files.empty() && model.files.size() <= max_shards, "Register a GGUF model file first.");
    if (!prefixes)
        resolve_directory(model, context);
    const auto read = [&](const QString &path) {
        if (!prefixes)
            return inspect_file(path, context);
        const auto found = std::ranges::find(*prefixes, path, &GgufPrefix::path);
        require(found != prefixes->end(), "A GGUF part is missing from the inspected manifest.");
        struct Input {
            const QByteArray &data;
            const ExecutionContext &context;
            bool exhausted = false;
        } input{found->data, context};
        const auto reader = [](void *user, void *target, uint64_t offset, size_t count) -> size_t {
            auto &source = *static_cast<Input *>(user);
            const auto size = quint64(source.data.size());
            if (stopped(source.context))
                return 0;
            if (offset > size || count > size - offset) {
                source.exhausted = true;
                return 0;
            }
            std::memcpy(target, source.data.constData() + offset, count);
            return count;
        };
        // Give the parser a bounded logical size so an exhausted range can
        // be distinguished from malformed fields before reading any weights.
        auto header = inspect_header(reader, &input, std::min(found->size, max_header), found->size,
            context, &input.exhausted);
        if (!header)
            throw GgufPrefixTooShort{path};
        return header;
    };
    const auto first = read(model.files.front());
    const auto architecture = string_value(first.get(), "general.architecture");
    const auto type = string_value(first.get(), "general.type");
    if (projector(first.get()) || (!type.empty() && type != "model")) {
        if (memory) {
            memory->incompatible = true;
            return {};
        }
        throw std::invalid_argument{"The primary GGUF file does not describe a supported model."};
    }
    if (architecture.empty() || architecture.size() > 64) {
        if (memory) {
            memory->incompatible = true;
            return {};
        }
        throw std::invalid_argument{"The primary GGUF file is missing its model architecture."};
    }
    const auto count = unsigned_value(first.get(), "split.count").value_or(1);
    model.files = ordered_files(std::move(model.files), count);
    if (memory) {
        memory->architecture = QString::fromUtf8(architecture);
        const auto prefix = architecture.toByteArray() + '.';
        memory->context = scalar(first.get(), prefix + "context_length");
        memory->embedding = scalar(first.get(), prefix + "embedding_length");
        memory->feed_forward = std::max({scalar(first.get(), prefix + "feed_forward_length"),
            scalar(first.get(), prefix + "expert_feed_forward_length"),
            scalar(first.get(), prefix + "expert_shared_feed_forward_length")});
        memory->heads = scalar(first.get(), prefix + "attention.head_count");
        memory->kv_heads = scalar(first.get(), prefix + "attention.head_count_kv", memory->heads);
        const auto head_width = memory->heads ? memory->embedding / memory->heads : 0;
        memory->key_length = scalar(first.get(), prefix + "attention.key_length", head_width);
        memory->value_length = scalar(first.get(), prefix + "attention.value_length", head_width);
        const auto tokens = gguf_find_key(first.get(), "tokenizer.ggml.tokens");
        if (tokens >= 0 && gguf_get_kv_type(first.get(), tokens) == GGUF_TYPE_ARRAY)
            memory->vocabulary = gguf_get_arr_n(first.get(), tokens);
        const auto layers = scalar(first.get(), prefix + "block_count");
        if (layers > 0 && layers <= 1024) {
            memory->layers.resize(layers);
            memory->complete = true;
            if (architecture == "qwen35" || architecture == "qwen35moe")
                memory->complete = read_qwen_recurrent_geometry(first.get(), prefix, *memory);
        }
    }

    quint64 token_embedding = 0;
    bool has_output = false;
    // llama.cpp accepts standalone NextN weights, but its main graph requires the trunk.
    const auto nextn_key = architecture.toByteArray() + ".nextn_predict_layers";
    bool needs_trunk = architecture == "qwen4exp" || unsigned_value(first.get(), nextn_key.constData()).value_or(0) > 0;
    const auto account_tensors = [&](const gguf_context *metadata) {
        if (needs_trunk && architecture == "qwen4exp") {
            needs_trunk = gguf_find_tensor(metadata, "blk.0.hc_attn_norm.weight") < 0;
        } else if (needs_trunk) {
            for (qint64 i = 0; i < gguf_get_n_tensors(metadata); ++i) {
                if (QByteArrayView{gguf_get_tensor_name(metadata, i)}.startsWith("blk.0.")) {
                    needs_trunk = false;
                    break;
                }
            }
        }
        if (!memory)
            return;
        static const std::regex expert{LLM_FFN_EXPS_REGEX};
        for (qint64 index = 0; index < gguf_get_n_tensors(metadata); ++index) {
            check_interrupted(context);
            const QByteArrayView name{gguf_get_tensor_name(metadata, index)};
            const auto bytes = gguf_get_tensor_size(metadata, index);
            add_bytes(memory->tensor_bytes, bytes);
            if (name.startsWith("blk.")) {
                const auto separator = name.indexOf('.', 4);
                bool ok = false;
                const auto layer = separator > 4 ? name.sliced(4, separator - 4).toByteArray().toUInt(&ok) : 0;
                if (ok && layer < memory->layers.size()) {
                    auto &row = memory->layers[layer];
                    add_bytes(row.weights, bytes);
                    if (std::regex_search(name.begin(), name.end(), expert))
                        add_bytes(row.experts, bytes);
                    continue;
                }
                memory->complete = false;
            }
            if (name.startsWith("output.") || name.startsWith("output_norm.")) {
                add_bytes(memory->output_weights, bytes);
                has_output |= name == "output.weight";
            } else {
                add_bytes(memory->host_weights, bytes);
                if (name == "token_embd.weight")
                    token_embedding = bytes;
            }
        }
    };
    account_tensors(first.get());
    if (count > 1) {
        const auto total = unsigned_value(first.get(), "split.tensors.count");
        require(unsigned_value(first.get(), "split.no") == 0 && total && *total <= max_tensors,
                "The first GGUF part is missing split metadata.");
        QSet<QByteArray> tensor_names;
        const auto add_tensors = [&](const gguf_context *metadata) {
            const auto count = gguf_get_n_tensors(metadata);
            require(count <= static_cast<qint64>(*total) - tensor_names.size(),
                    "The GGUF parts exceed the total tensor count.");
            for (qint64 index = 0; index < count; ++index) {
                check_interrupted(context);
                const QByteArray name{gguf_get_tensor_name(metadata, index)};
                require(!tensor_names.contains(name), "The GGUF parts contain a duplicate tensor.");
                tensor_names.insert(name);
            }
        };
        add_tensors(first.get());
        for (qsizetype index = 1; index < model.files.size(); ++index) {
            const auto part = read(model.files[index]);
            const auto part_architecture = string_value(part.get(), "general.architecture");
            require((part_architecture.empty() || part_architecture == architecture) &&
                    unsigned_value(part.get(), "split.count") == count &&
                    unsigned_value(part.get(), "split.no") == static_cast<quint64>(index) &&
                    unsigned_value(part.get(), "split.tensors.count") == total,
                    "The registered GGUF parts do not belong to one ordered split model.");
            add_tensors(part.get());
            account_tensors(part.get());
        }
        require(static_cast<quint64>(tensor_names.size()) == *total, "The GGUF parts disagree with the total tensor count.");
    }
    if (needs_trunk) {
        constexpr auto reason = "GGUF lacks base model weights. Select the full model instead of an MTP companion.";
        LFLOG_ERROR << reason << " Model=" << model.id.model.toStdString();
        if (memory) {
            memory->incompatible = true;
            return {};
        }
        throw std::invalid_argument{reason};
    }
    if (memory) {
        memory->complete &= token_embedding > 0;
        if (!has_output)
            memory->tied_output = token_embedding;
    }

    ModelDescriptor descriptor;
    descriptor.id = model.id;
    descriptor.loadState = ModelDescriptor::LoadState::Unloaded;
    const auto name = string_value(first.get(), "general.name");
    descriptor.name = QString::fromUtf8(name.first(std::min<qsizetype>(256, name.size())));
    if (descriptor.name.isEmpty())
        descriptor.name = QFileInfo(model.files.front()).completeBaseName().left(256);
    descriptor.metadata.insert("architecture", QString::fromUtf8(architecture));
    descriptor.metadata.insert("source", "GGUF metadata");
    OperationDescriptor generation;
    generation.operation = Operation::Generate;
    generation.combinations.push_back({{Modality::Text}, {}, {Modality::Text}});
    generation.features.push_back({OperationDescriptor::Feature::StreamingOutput, Support::Supported});
    descriptor.operations.push_back(std::move(generation));
    if (const auto file_type = unsigned_value(first.get(), "general.file_type"); file_type && *file_type <= INT_MAX)
        descriptor.metadata.insert("gguf_file_type", static_cast<int>(*file_type));
    const auto context_key = architecture.toByteArray() + ".context_length";
    if (const auto training = unsigned_value(first.get(), context_key.constData()); training && *training > 0)
        descriptor.training_context_tokens = training;
    if (const auto text = string_value(first.get(), "tokenizer.chat_template"); !text.empty())
        descriptor.metadata.insert("chat_template_sha256", QString::fromLatin1(
            QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex()));
    if (model.projector) {
        const auto projection = read(*model.projector);
        require(projector(projection.get()), "The registered projector is not a GGUF projector.");
        if (memory) {
            for (const auto key : {"clip.projector_type", "clip.vision.projector_type", "clip.audio.projector_type",
                    "clip.gen.audio.projector_type"}) {
                const auto type = string_value(projection.get(), key);
                if (!type.empty() && type.size() <= 48)
                    memory->projector_types.append(QString::fromUtf8(type));
            }
            memory->projector_bytes = prefixes
                ? std::ranges::find(*prefixes, *model.projector, &GgufPrefix::path)->size
                : static_cast<quint64>(QFileInfo(*model.projector).size());
        }
        for (const auto *key : {"clip.has_vision_encoder", "clip.has_audio_encoder"}) {
            const auto id = gguf_find_key(projection.get(), key);
            if (id >= 0 && gguf_get_kv_type(projection.get(), id) == GGUF_TYPE_BOOL) {
                const auto enabled = gguf_get_val_bool(projection.get(), id);
                descriptor.metadata.insert(QLatin1String(key), enabled);
                if (memory && enabled)
                    memory->projector_inputs.push_back(QByteArrayView(key) == "clip.has_vision_encoder"
                        ? Modality::Image : Modality::Audio);
            }
        }
    }
    return {std::move(model), std::move(descriptor), options};
}

} // namespace

bool supports_projector_type(const QString &name)
{
    static const auto projectors = QStringLiteral(GLORIOSUS_LLAMA_PROJECTORS).split(u'|', Qt::SkipEmptyParts);
    return projectors.contains(name);
}

void validate_model_for_load(const LocalModelConfig &model, const ExecutionContext &context)
{
    inspect_model(model, {}, context);
}

bool is_projector_file(const QString &path, const ExecutionContext &context)
{
    initialize_logging();
    return projector(inspect_file(path, context).get());
}

GgufMemoryInfo inspect_memory(LocalModelConfig model, const ExecutionContext &context)
{
    initialize_logging();
    GgufMemoryInfo result;
    inspect_model(std::move(model), {}, context, &result);
    return result;
}

GgufMemoryInfo inspect_memory(LocalModelConfig model, const std::vector<GgufPrefix> &prefixes,
    const ExecutionContext &context)
{
    initialize_logging();
    GgufMemoryInfo result;
    inspect_model(std::move(model), {}, context, &result, &prefixes);
    return result;
}

QCoro::Task<std::vector<GgufModel>> inspect_models(Profile profile, ExecutionContext context)
{
    require(profile.models.size() <= max_models, "Too many GGUF models are registered with this provider.");
    const auto future = QtConcurrent::run([profile = std::move(profile), context](QPromise<std::vector<GgufModel>> &promise) {
        try {
            initialize_logging();
            check_interrupted(context);
            validate_profile(profile);
            QHash<QUuid, QJsonObject> defaults;
            for (const auto &group : profile.groups)
                defaults.insert(group.id.value, group.load_defaults);
            std::vector<GgufModel> result;
            result.reserve(profile.models.size());
            for (auto &model : profile.models) {
                const auto options = resolve_load_options(profile.load_defaults, defaults.value(model.residency_group.value),
                                                          model.load_overrides);
                const bool managed = model.origin == LocalModelConfig::Origin::ManagedDownload;
                GgufMemoryInfo memory;
                auto inspected = inspect_model(std::move(model), options, context, managed ? &memory : nullptr);
                if (managed && (memory.incompatible ||
                    llm_arch_from_string(memory.architecture.toStdString()) == LLM_ARCH_UNKNOWN ||
                    std::ranges::any_of(memory.projector_types, [](const auto &type) {
                        return !supports_projector_type(type);
                    }))) {
                    LFLOG_DEBUG << "Managed package kept in inventory after local GGUF binding validation failed";
                    throw std::invalid_argument{"The installed GGUF package cannot bind to the embedded runtime."};
                }
                result.push_back(std::move(inspected));
            }
            check_interrupted(context);
            promise.addResult(std::move(result));
        } catch (...) {
            promise.setException(std::current_exception());
        }
    });
    co_return co_await future;
}

} // namespace gloriosus::local_llama
