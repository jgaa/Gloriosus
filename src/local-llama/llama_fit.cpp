#include "llama_fit.h"
#include "gguf_discovery.h"
#include "llama_load_parameters.h"

#include <gloriosus/logging.h>

#include <ggml-backend.h>
#include <llama-arch.h>

#include <QCoreApplication>
#include <QFileInfo>
#include <QFile>
#include <QJsonArray>
#include <QPromise>
#include <QCoroFuture>
#include <QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <stdexcept>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include <mach/mach.h>
#include <sys/sysctl.h>
#elif defined(Q_OS_UNIX)
#include <unistd.h>
#endif

namespace gloriosus::local_llama {
namespace {

using Bytes = std::optional<quint64>;
constexpr quint64 mib = 1024 * 1024;
constexpr auto cpu_key = "cpu";

quint64 add(quint64 left, quint64 right)
{
    return left + std::min(right, std::numeric_limits<quint64>::max() - left);
}

quint64 multiply(quint64 left, quint64 right)
{
    return right && left > std::numeric_limits<quint64>::max() / right
        ? std::numeric_limits<quint64>::max() : left * right;
}

Bytes machine_memory()
{
#if defined(Q_OS_WIN)
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory) && memory.ullTotalPhys)
        return memory.ullTotalPhys;
#elif defined(Q_OS_MACOS)
    quint64 memory = 0;
    size_t size = sizeof(memory);
    if (sysctlbyname("hw.memsize", &memory, &size, nullptr, 0) == 0 && memory)
        return memory;
#elif defined(Q_OS_UNIX) && defined(_SC_PHYS_PAGES)
    const auto pages = sysconf(_SC_PHYS_PAGES);
    const auto page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0)
        return multiply(pages, page_size);
#endif
    return std::nullopt;
}

FitHardware read_hardware()
{
    FitHardware result{machine_memory(), {}};
    // Enumerate the registered backends. Do not initialize a device context.
    // GGML's property API returns both total and live free memory. Only the
    // total is used, including Metal's recommended maximum working set.
    for (size_t index = 0; index < ggml_backend_dev_count(); ++index) {
        const auto device = ggml_backend_dev_get(index);
        const auto type = ggml_backend_dev_type(device);
        if (type != GGML_BACKEND_DEVICE_TYPE_GPU && type != GGML_BACKEND_DEVICE_TYPE_IGPU)
            continue;
        const auto backend = QByteArrayView(ggml_backend_reg_name(ggml_backend_dev_backend_reg(device)));
        if (backend == "RPC")
            continue;
        struct ggml_backend_dev_props properties{};
        ggml_backend_dev_get_props(device, &properties);
        bool shared = type == GGML_BACKEND_DEVICE_TYPE_IGPU;
#if defined(Q_OS_MACOS) && defined(Q_PROCESSOR_ARM)
        // The pinned Metal backend reports Apple Silicon as GPU.
        shared |= backend == "Metal";
#endif
        auto key = QString::fromUtf8(backend) + u':' + QString::fromUtf8(properties.name);
        // The pinned WebGPU backend reports a maximum allocation, and OpenCL
        // does not distinguish shared from dedicated memory in its properties.
        const bool has_budget = backend != "WebGPU" && backend != "OpenCL" && properties.memory_total;
        result.gpus.push_back({{std::move(key), QString::fromUtf8(properties.description), shared},
            has_budget ? Bytes{properties.memory_total} : std::nullopt});
    }
    return result;
}

constexpr quint64 gib = 1024 * mib;
constexpr double max_budget_gib = double(std::numeric_limits<quint64>::max() / gib);

Bytes budget(Bytes total, quint64 headroom, const QJsonValue &override_gib)
{
    // An override is already a usable budget. Do not reserve headroom twice.
    if (!override_gib.isUndefined()) {
        const auto value = override_gib.toDouble();
        if (!std::isfinite(value) || value < 1.0 / gib || value > max_budget_gib)
            throw std::invalid_argument{"Invalid memory budget."};
        const auto bytes = quint64(value * gib);
        return total ? std::min(bytes, *total) : bytes;
    }
    if (!total)
        return std::nullopt;
    return *total - std::min(*total, headroom);
}

ModelMemoryFit classify(Bytes required, Bytes limit, Bytes known = {})
{
    ModelMemoryFit result{ModelFitStatus::Unknown, required, limit, known};
    if (required && limit) {
        result.status = *required > *limit ? ModelFitStatus::Exceeds
            : *required > *limit - *limit / 10 ? ModelFitStatus::Tight
            : ModelFitStatus::Fits;
    }
    return result;
}

QString label(const char *text)
{
    return QCoreApplication::translate("LlamaFitRuntime", text);
}

bool known_attention(QStringView architecture)
{
    // These are the standard decoder and hybrid cache layouts accounted
    // for below. Architectures with other per-layer shapes remain unknown.
    return architecture == u"llama" || architecture == u"qwen2" || architecture == u"qwen2moe" ||
        architecture == u"qwen3" || architecture == u"qwen3moe" ||
        architecture == u"qwen35" || architecture == u"qwen35moe";
}

bool compatible_layout(const ModelPackageLayout &layout)
{
    if (layout.files.empty())
        return true;
    return std::ranges::all_of(layout.files, [](const auto &file) {
        return (file.role == u"weights" || file.role == u"projector") &&
            file.relative_path.endsWith(u".gguf", Qt::CaseInsensitive);
    }) && std::ranges::any_of(layout.files, [](const auto &file) { return file.role == u"weights"; }) &&
        std::ranges::count_if(layout.files, [](const auto &file) { return file.role == u"projector"; }) <= 1;
}

Bytes manifest_size(const ModelPackageLayout &layout)
{
    if (layout.files.empty())
        return std::nullopt;
    quint64 total = 0;
    for (const auto &file : layout.files) {
        if (!file.bytes || !*file.bytes || *file.bytes > std::numeric_limits<quint64>::max() - total)
            return std::nullopt;
        total += *file.bytes;
    }
    return total;
}

std::optional<GgufMemoryInfo> inspect(const ModelFitPackage &package, std::stop_token cancellation)
{
    if (!package.installed || package.local_paths.size() != std::ssize(package.layout.files))
        return std::nullopt;
    LocalModelConfig model;
    for (qsizetype i = 0; i < package.local_paths.size(); ++i) {
        const auto &path = package.local_paths[i];
        if (!QFileInfo(path).isFile())
            return std::nullopt;
        if (package.layout.files[i].role == u"weights")
            model.files.append(path);
        else
            model.projector = path;
    }
    try {
        return inspect_memory(std::move(model), {{}, cancellation});
    } catch (const std::invalid_argument &) {
        LFLOG_TRACE << "Fit assessment: installed GGUF failed passive header or shard validation";
        return std::nullopt;
    }
}

struct Placement {
    quint64 ram = 0;
    quint64 vram = 0;
    quint64 minimum_ram = 0;
    quint64 minimum_vram = 0;
};

struct MemoryModel {
    const GgufMemoryInfo &model;
    quint64 layer_cache;
    quint64 recurrent_cache;
    quint64 scratch;
    quint64 host_output;

    Placement place(size_t gpu_layers, bool cpu_experts) const
    {
        const bool gpu = gpu_layers > 0;
        quint64 host = model.host_weights;
        quint64 device = 0;
        for (size_t index = 0; index < model.layers.size(); ++index) {
            const auto &layer = model.layers[index];
            const auto cache = layer.recurrent ? recurrent_cache : layer_cache;
            const auto bytes = add(layer.weights, layer.uses_cache ? cache : 0);
            if (index + gpu_layers > model.layers.size()) {
                const auto moved = cpu_experts ? layer.experts : 0;
                host = add(host, moved);
                device = add(device, bytes - moved);
            } else {
                host = add(host, bytes);
            }
        }
        // llama.cpp keeps input weights on the host. A tied output tensor can
        // need a second copy when its output layer is offloaded.
        auto minimum_host = host;
        auto minimum_device = device;
        if (gpu_layers > model.layers.size()) {
            minimum_device = add(device, model.output_weights);
            device = add(minimum_device, model.tied_output);
        } else {
            host = minimum_host = add(host, model.output_weights);
        }
        // Reserve host memory for ancillary weights even if the projector can
        // offload. For GPU scenarios also budget a device copy and workspace.
        host = add(host, model.projector_bytes);
        if (gpu)
            device = add(device, model.projector_bytes);
        const auto projector_workspace = model.projector_bytes ? 256 * mib : 0;
        const auto host_workspace = gpu && !cpu_experts && gpu_layers > model.layers.size() ? 128 * mib : scratch;
        // The loader may keep staging buffers alive while constructing the
        // device graph. Reserve a bounded allowance in addition to steady state.
        const auto staging = std::min(model.tensor_bytes, 64 * mib);
        host = add(host, add(staging, add(host_output, add(host_workspace, projector_workspace))));
        if (gpu)
            device = add(device, add(scratch, projector_workspace));
        return {host, device, minimum_host, minimum_device};
    }
};

std::optional<MemoryModel> memory_model(const GgufMemoryInfo &model, quint64 context, int slot_count,
    const common_params &params)
{
    if (!model.complete || !known_attention(model.architecture) || !context || !model.embedding ||
        !model.feed_forward || !model.vocabulary || !model.heads || !model.kv_heads ||
        !model.key_length || !model.value_length ||
        std::ranges::any_of(model.layers, [](const auto &layer) { return layer.weights == 0; }))
        return std::nullopt;

    // Mirror the pinned context's 256-token alignment, including per-slot
    // rounding. Context is total capacity across slots, as in load settings.
    const auto pad = [](quint64 value) { return (value + 255) / 256 * 256; };
    const auto tokens = pad(pad(context) / slot_count) * slot_count;
    const auto width_k = multiply(model.kv_heads, model.key_length);
    const auto width_v = multiply(model.kv_heads, model.value_length);
    const auto cache_row = [](quint64 width, ggml_type type) {
        const auto block = quint64(ggml_blck_size(type));
        return multiply(width / block + (width % block != 0), ggml_type_size(type));
    };
    const auto cache = multiply(tokens, add(cache_row(width_k, params.cache_type_k),
                                            cache_row(width_v, params.cache_type_v)));
    // Bound ordinary activations, FFN intermediates and the non-flash score
    // matrices. Flash Auto can fall back to ordinary attention at runtime.
    const auto microbatch = std::min(tokens, quint64(params.n_ubatch));
    const auto activations = add(multiply(model.embedding, 96), multiply(model.feed_forward, 32));
    const auto scores = params.flash_attn_type == LLAMA_FLASH_ATTN_TYPE_ENABLED ? 0
        : multiply(multiply(tokens, model.heads), 2 * sizeof(float));
    auto scratch = add(128 * mib, multiply(microbatch, add(activations, scores)));
    const auto recurrent_cache = multiply(multiply(model.recurrent_state, slot_count), sizeof(float));
    if (recurrent_cache) {
        // Cover copies of the live state, convolution and gated delta
        // intermediates. Budget the recurrent workspace on top of attention.
        const auto recurrent_activations = add(multiply(model.recurrent_channels, 16),
            multiply(model.recurrent_heads, 8 * 64));
        scratch = add(scratch, add(multiply(recurrent_cache, 4),
            multiply(multiply(microbatch, recurrent_activations), sizeof(float))));
    }
    const auto output = add(32 * mib, multiply(multiply(model.vocabulary,
        std::max(quint64(slot_count), microbatch)), sizeof(float)));
    return MemoryModel{model, cache, recurrent_cache, scratch, output};
}

double utilization(quint64 bytes, Bytes limit)
{
    return limit && *limit ? double(bytes) / double(*limit) : std::numeric_limits<double>::infinity();
}

bool over(quint64 bytes, Bytes limit)
{
    return limit && bytes > *limit;
}

ModelFitEstimate estimate(const ModelFitPackage &package, ModelFitRequest request,
    const FitLoadDefaults &defaults, const FitHardware &hardware, std::stop_token cancellation,
    const std::vector<GgufPrefix> &prefixes, QString &short_prefix)
{
    ModelFitEstimate result;
    result.device = request.device;
    const auto unavailable = [&result](Support compatibility) {
        result.compatibility = compatibility;
        result.ram.status = result.vram.status = ModelFitStatus::Unavailable;
        result.out_of_scope = compatibility == Support::Unsupported;
        return result;
    };
    if (!defaults.enabled)
        return unavailable(Support::Unknown);
    if ((!package.layout.format.isEmpty() && package.layout.format != u"gguf") ||
        !compatible_layout(package.layout))
        return unavailable(Support::Unsupported);

    using Requirement = ModelPackageLayout::RuntimeRequirement;
    if (package.layout.runtime_requirement == Requirement::ExternalModification ||
        (!package.layout.required_projector_type.isEmpty() &&
         !supports_projector_type(package.layout.required_projector_type))) {
        LFLOG_DEBUG << "Fit assessment: mandatory runtime change unavailable in llama.cpp "
                    << GLORIOSUS_LLAMA_REVISION;
        result.compatibility_reason = label("This package requires unavailable runtime modifications.");
        return unavailable(Support::Unsupported);
    }
    const bool needs_projector = std::ranges::any_of(request.required_inputs, [](Modality input) {
        return input == Modality::Image || input == Modality::Audio;
    });
    if (needs_projector && std::ranges::none_of(package.layout.files, [](const auto &file) {
            return file.role == u"projector";
        })) {
        result.compatibility_reason = label("This variant lacks a required multimodal component.");
        return unavailable(Support::Unsupported);
    }
    const bool unresolved = package.layout.runtime_requirement == Requirement::Unresolved;
    result.compatibility_reason = unresolved ? label("The repository’s runtime requirements could not be confirmed.")
        : label("More GGUF metadata is needed to assess runtime compatibility.");

    // Fit-only options must never reach the model loader.
    const auto ram_override = request.workload.take("ram_budget_gib");
    const auto vram_override = request.workload.take("vram_budget_gib");
    auto overrides = defaults.model;
    for (auto it = request.workload.begin(); it != request.workload.end(); ++it)
        overrides.insert(it.key(), it.value());
    const auto options = resolve_load_options(defaults.provider, {}, overrides);
    const auto params = load_parameters(options);
    const auto slot_count = params.n_parallel;
    result.workload = {{"slots", slot_count}, {"gpu_layers", options.gpu_layers.value_or(params.n_gpu_layers)},
        {"cache_type_k", QString::fromLatin1(ggml_type_name(params.cache_type_k))},
        {"cache_type_v", QString::fromLatin1(ggml_type_name(params.cache_type_v))},
        {"flash_attention", params.flash_attn_type == LLAMA_FLASH_ATTN_TYPE_ENABLED ? "on"
            : params.flash_attn_type == LLAMA_FLASH_ATTN_TYPE_DISABLED ? "off" : "auto"}};
    if (options.threads)
        result.workload.insert("threads", *options.threads);

    const auto gpu = request.device.isEmpty() ? hardware.gpus.begin() :
        std::ranges::find_if(hardware.gpus, [&request](const auto &entry) { return entry.device.key == request.device; });
    const bool gpu_available = gpu != hardware.gpus.end();
    result.device = gpu_available ? gpu->device.key
        : request.device.isEmpty() ? QString::fromLatin1(cpu_key) : request.device;

    const auto ram_budget = budget(hardware.ram_bytes, 2048 * mib, ram_override);
    auto vram_budget = gpu_available ? budget(gpu->total_bytes, 512 * mib, vram_override) : std::nullopt;
    const bool shared = gpu_available && gpu->device.shared_memory;
    if (shared && ram_budget && vram_budget)
        vram_budget = std::min(*ram_budget, *vram_budget);

    if (!ram_override.isUndefined() && ram_budget)
        result.workload.insert("ram_budget_gib", double(*ram_budget) / gib);
    if (!vram_override.isUndefined() && vram_budget)
        result.workload.insert("vram_budget_gib", double(*vram_budget) / gib);

    const auto size = manifest_size(package.layout);
    if (!package.installed && size && ram_budget && (!gpu_available || shared || vram_budget)) {
        // The passive reader allows up to 32 MiB of non-tensor header per file.
        // Leave that space unaccounted for when using the manifest as a lower bound.
        const auto headers = multiply(package.layout.files.size(), 32 * mib);
        const auto capacity = shared || !gpu_available ? *ram_budget : add(*ram_budget, *vram_budget);
        if (*size > add(capacity, headers)) {
            result.ram = classify(*size - headers, ram_budget, *size);
            result.vram.status = gpu_available ? ModelFitStatus::Unknown : ModelFitStatus::Unavailable;
            result.out_of_scope = true;
            LFLOG_DEBUG << "Fit assessment: manifest lower bound exceeds memory budget, model bytes="
                        << *size << ", usable memory bytes=" << capacity << ", GPU available=" << gpu_available;
            return result;
        }
    }

    auto metadata = inspect(package, cancellation);
    if (!prefixes.empty()) {
        LocalModelConfig model;
        for (const auto &file : package.layout.files) {
            if (file.role == u"weights")
                model.files.append(file.relative_path);
            else
                model.projector = file.relative_path;
        }
        try {
            metadata = inspect_memory(std::move(model), prefixes, {{}, cancellation});
        } catch (const GgufPrefixTooShort &error) {
            short_prefix = error.path;
            result.memory_reason = label("The remote GGUF metadata exceeds the inspection limit. Cache and working memory could not be estimated.");
        } catch (const std::invalid_argument &error) {
            LFLOG_DEBUG << "Fit assessment: remote GGUF metadata rejected, parts=" << prefixes.size()
                        << ", primary prefix bytes=" << prefixes.front().data.size() << ", reason=" << error.what();
            result.memory_reason = label("The bundled GGUF reader rejected the metadata. Cache and working memory could not be estimated.");
        }
    }
    if (cancellation.stop_requested())
        throw std::runtime_error{"Model fit assessment was cancelled."};
    if (metadata && (metadata->incompatible ||
        llm_arch_from_string(metadata->architecture.toStdString()) == LLM_ARCH_UNKNOWN ||
        std::ranges::any_of(metadata->projector_types, [](const auto &name) { return !supports_projector_type(name); }))) {
        result.compatibility_reason = label("The inspected GGUF is not supported by the bundled runtime.");
        return unavailable(Support::Unsupported);
    }
    if (metadata) {
        const bool input_evidence = std::ranges::all_of(request.required_inputs, [&](Modality input) {
            return input == Modality::Text || std::ranges::find(metadata->projector_inputs, input) !=
                metadata->projector_inputs.end();
        });
        if (!unresolved && input_evidence && (!metadata->projector_bytes || !metadata->projector_types.isEmpty())) {
            result.compatibility = Support::Supported;
            result.compatibility_reason = label("Likely compatible based on inspected GGUF metadata.");
        } else if (metadata->projector_bytes && !unresolved) {
            result.compatibility_reason = label("The projector configuration has not been validated for this runtime.");
        }
    }
    const auto context = params.n_ctx > 0 ? quint64(params.n_ctx) : metadata ? metadata->context : 0;
    if (context > 0 && context <= 1'048'576)
        result.workload.insert("context", int(context));
    const auto memory = metadata && context <= 1'048'576
        ? memory_model(*metadata, context, slot_count, params) : std::nullopt;
    if (!memory) {
        const auto known = metadata ? Bytes{add(metadata->tensor_bytes, metadata->projector_bytes)} : size;
        result.ram = classify({}, ram_budget, known);
        result.vram = classify({}, vram_budget);
        if (!gpu_available)
            result.vram.status = ModelFitStatus::Unavailable;
        else if (shared)
            result.gpu_shared_memory = classify({}, ram_budget);
        if (result.memory_reason.isEmpty()) {
            if (!metadata)
                result.memory_reason = label("GGUF metadata is needed to estimate cache and working memory.");
            else if (!known_attention(metadata->architecture))
                result.memory_reason = label("Memory use for this GGUF architecture cannot yet be estimated.");
            else
                result.memory_reason = label("The GGUF metadata and context settings do not give a complete memory estimate.");
        }
        LFLOG_TRACE << "Fit assessment: no complete memory estimate, parsed metadata=" << bool(metadata)
                    << ", context=" << context << ", tensor accounting complete=" << (metadata && metadata->complete);
        return result;
    }

    const auto cpu = memory->place(0, false);
    result.ram = classify(cpu.ram, ram_budget);
    if (!gpu_available) {
        result.vram.status = ModelFitStatus::Unavailable;
        result.out_of_scope = result.device == u"cpu" && over(cpu.minimum_ram, ram_budget);
        LFLOG_TRACE << "Fit assessment: CPU placement, estimated peak RAM bytes=" << cpu.ram
                    << ", RAM budget bytes=" << ram_budget.value_or(0)
                    << ", minimum exceeds budget=" << result.out_of_scope;
        return result;
    }

    const auto combined = [&](const Placement &plan) { return classify(add(plan.ram, plan.vram), ram_budget); };
    const auto full_layers = metadata->layers.size() + 1;
    const auto full = memory->place(full_layers, false);
    result.vram = classify(full.vram, vram_budget);
    result.gpu_host_ram = classify(full.ram, ram_budget);
    if (shared)
        result.gpu_shared_memory = combined(full);

    const auto exceeds = [&](const Placement &plan) {
        return over(plan.minimum_ram, ram_budget) || over(plan.minimum_vram, vram_budget) ||
            (shared && over(add(plan.minimum_ram, plan.minimum_vram), ram_budget));
    };
    bool all_exceed = over(cpu.minimum_ram, ram_budget) && exceeds(full);
    const auto preferred_layers = options.gpu_layers.value_or(params.n_gpu_layers);
    double best = std::numeric_limits<double>::infinity();
    const auto consider_hybrid = [&](size_t layers, bool experts, const Placement &plan) {
        const auto pressure = std::max({utilization(plan.ram, ram_budget), utilization(plan.vram, vram_budget),
            shared ? utilization(add(plan.ram, plan.vram), ram_budget) : 0.0});
        if (result.hybrid && pressure >= best)
            return;
        best = pressure;
        result.hybrid = ModelFitEstimate::Hybrid{classify(plan.ram, ram_budget), classify(plan.vram, vram_budget),
            experts ? QStringLiteral("cpu-experts") : QStringLiteral("gpu-layers"),
            shared ? std::optional{combined(plan)} : std::nullopt, int(layers), experts};
    };

    bool offloaded_experts = false;
    for (size_t layers = 1; layers <= full_layers; ++layers) {
        const auto index = full_layers - layers;
        if (index < metadata->layers.size())
            offloaded_experts |= metadata->layers[index].experts != 0;
        const bool selected = preferred_layers <= 0 ||
            layers == std::min(size_t(preferred_layers), full_layers);
        if (layers < full_layers) {
            const auto partial = memory->place(layers, false);
            all_exceed &= exceeds(partial);
            if (selected)
                consider_hybrid(layers, false, partial);
        }
        if (offloaded_experts) {
            const auto experts = memory->place(layers, true);
            all_exceed &= exceeds(experts);
            if (selected)
                consider_hybrid(layers, true, experts);
        }
    }
    // Per-layer expert overrides offer more placements than the displayed
    // whole-model expert plan. For MoE use the total lower bound across pools.
    const bool total_exceeds = shared ? over(cpu.minimum_ram, ram_budget)
        : ram_budget && vram_budget && cpu.minimum_ram > add(*ram_budget, *vram_budget);
    result.out_of_scope = offloaded_experts ? total_exceeds : all_exceed;
    LFLOG_DEBUG << "Fit assessment: evaluated CPU, full GPU and " << full_layers - 1
                << " partial layer placements; shared memory=" << shared;
    return result;
}

class LlamaFitRuntime final : public ILocalModelRuntime {
public:
    LlamaFitRuntime(FitDefaultsReader defaults, FitHardwareReader hardware)
        : defaults_{std::move(defaults)}, hardware_{std::move(hardware)}
    {
    }

    QString key() const override { return QStringLiteral("local-llama"); }

    std::vector<ModelDiscoveryPurpose> discoveryPurposes() const override
    {
        return {{key(), label("Run with embedded llama"), {QStringLiteral("gguf")}}};
    }

    QCoro::Task<ModelFitRuntime> info() const override
    {
        const auto future = QtConcurrent::run(hardware_);
        const auto hardware = co_await future;
        ModelFitRuntime result{key(), label("Embedded llama"), {{QString::fromLatin1(cpu_key), label("CPU")}}, {}};
        result.ram_bytes = hardware.ram_bytes;
        result.default_ram_budget_bytes = budget(hardware.ram_bytes, 2048 * mib, QJsonValue{QJsonValue::Undefined});
        result.default_device = hardware.gpus.empty() ? QString::fromLatin1(cpu_key) : hardware.gpus.front().device.key;
        for (const auto &entry : hardware.gpus) {
            result.devices.push_back(entry.device);
            result.devices.back().vram_bytes = entry.total_bytes;
        }
        result.workload_parameters = {
            {"context", label("Total context"), label("Token capacity shared by all slots"),
                {{"type", "integer"}, {"minimum", 1}, {"maximum", 1'048'576}}, {}, {}, Support::Supported},
            {"slots", label("Slots"), label("Concurrent requests in one model context"),
                {{"type", "integer"}, {"minimum", 1}, {"maximum", 64}}, QJsonValue{1}, {}, Support::Supported},
            {"gpu_layers", label("GPU layers"), label("Preferred number of layers in the mixed placement"),
                {{"type", "integer"}, {"minimum", -2}, {"maximum", 1024}}, QJsonValue{-1}, {}, Support::Supported},
            {"flash_attention", label("Flash attention"), {},
                {{"type", "string"}, {"enum", QJsonArray{"auto", "on", "off"}}}, QJsonValue{"auto"}, {}, Support::Supported}
        };
        const QJsonObject budget_schema{{"type", "number"}, {"minimum", 1.0 / gib}, {"maximum", max_budget_gib}};
        result.workload_parameters.push_back({"ram_budget_gib", label("RAM budget (GiB)"),
            label("Leave blank for automatic headroom. Limited to physical RAM."), budget_schema, {}, {}, Support::Supported});
        if (!hardware.gpus.empty())
            result.workload_parameters.push_back({"vram_budget_gib", label("VRAM budget (GiB)"),
                label("Leave blank for automatic headroom. Limited to device and shared memory capacity."),
                budget_schema, {}, {}, Support::Supported});
        co_return result;
    }

    QCoro::Task<ModelFitEstimate> estimateFit(ModelFitPackage package, ModelFitRequest request,
        std::stop_token cancellation) override
    {
        const auto defaults = co_await defaults_(package.installed);
        struct FitEvaluation {
            ModelFitEstimate fit;
            QString short_prefix;
        };
        const auto evaluate = [hardware = hardware_, defaults, request, cancellation]
            (const ModelFitPackage &input, const std::vector<GgufPrefix> &prefixes = {}) {
            return QtConcurrent::run([hardware, defaults, input, request, cancellation, prefixes]
                                      (QPromise<FitEvaluation> &promise) {
                try {
                    if (cancellation.stop_requested())
                        throw std::runtime_error{"Model fit assessment was cancelled."};
                    FitEvaluation result;
                    result.fit = estimate(input, request, defaults,
                        defaults.enabled ? hardware() : FitHardware{}, cancellation, prefixes, result.short_prefix);
                    promise.addResult(std::move(result));
                } catch (...) {
                    promise.setException(std::current_exception());
                }
            });
        };
        auto future = evaluate(package);
        auto result = (co_await future).fit;
        if (!request.inspect_remote || !package.read_prefix || result.out_of_scope || !defaults.enabled ||
            package.layout.files.empty() || package.layout.files.size() > 8 || !manifest_size(package.layout))
            co_return result;

        std::vector<GgufPrefix> prefixes;
        // Use the repository's architecture as a transfer-size hint only.
        // Qwen 3.5 tokenizers commonly extend beyond the usual 8 MiB prefix.
        const auto &architecture = package.layout.architecture;
        const qsizetype first_weight_limit = architecture == u"qwen35" || architecture == u"qwen35moe"
            ? 12 * mib : 8 * mib;
        constexpr qsizetype first_pass_limit = 20 * mib;
        constexpr qsizetype total_transfer_limit = 32 * mib;
        qsizetype remaining = first_pass_limit;
        for (const auto &file : package.layout.files) {
            const auto component_limit = file.role == u"projector" ? 8 * mib
                : prefixes.empty() ? first_weight_limit : 1 * mib;
            const auto limit = std::min<qsizetype>(remaining, component_limit);
            if (limit == 0)
                co_return result;
            auto data = co_await package.read_prefix(file, limit, cancellation);
            if (data.isEmpty()) {
                result.inspection_retryable = true;
                result.memory_reason = label("GGUF metadata could not be retrieved. Retry or check repository access.");
                co_return result;
            }
            remaining -= data.size();
            prefixes.push_back({file.relative_path, std::move(data), *file.bytes});
        }
        remaining += total_transfer_limit - first_pass_limit;
        future = evaluate(package, prefixes);
        auto evaluation = co_await future;
        while (!evaluation.short_prefix.isEmpty()) {
            const auto part = std::ranges::find(prefixes, evaluation.short_prefix, &GgufPrefix::path);
            const auto file = std::ranges::find(package.layout.files, evaluation.short_prefix,
                &ModelPackageFile::relative_path);
            if (part == prefixes.end() || file == package.layout.files.end())
                break;
            const auto cap = part == prefixes.begin() || file->role == u"projector" ? 16 * mib : 4 * mib;
            const auto limit = std::min<qsizetype>({qsizetype(cap), remaining, qsizetype(std::min(part->size - 1, cap))});
            if (limit <= part->data.size())
                break;
            LFLOG_DEBUG << "Fit assessment: extending GGUF metadata prefix from " << part->data.size()
                        << " to " << limit << " bytes";
            auto data = co_await package.read_prefix(*file, limit, cancellation);
            if (data.isEmpty()) {
                evaluation.fit.inspection_retryable = true;
                evaluation.fit.memory_reason = label("The larger GGUF metadata range could not be retrieved. Retry to assess memory use.");
                break;
            }
            if (data.size() <= part->data.size())
                break;
            remaining -= data.size();
            part->data = std::move(data);
            future = evaluate(package, prefixes);
            evaluation = co_await future;
        }
        if (!evaluation.short_prefix.isEmpty())
            LFLOG_DEBUG << "Fit assessment: GGUF metadata remains incomplete within bounded inspection";
        co_return evaluation.fit;
    }

private:
    FitDefaultsReader defaults_;
    FitHardwareReader hardware_;
};

} // namespace

void preflight_model_load(const LocalModelConfig &config, const LoadOptions &options,
    std::stop_token stop)
{
    const auto model = inspect_memory(config, {{}, stop});
    if (model.incompatible || llm_arch_from_string(model.architecture.toStdString()) == LLM_ARCH_UNKNOWN ||
        std::ranges::any_of(model.projector_types, [](const auto &name) { return !supports_projector_type(name); })) {
        LFLOG_DEBUG << "Embedded load preflight rejected an unsupported GGUF configuration";
        throw std::invalid_argument{"The embedded runtime cannot load this GGUF configuration."};
    }

    auto available = machine_memory();
#if defined(Q_OS_LINUX)
    QFile meminfo(QStringLiteral("/proc/meminfo"));
    if (meminfo.open(QIODevice::ReadOnly)) {
        for (const auto &line : meminfo.read(8192).split('\n')) {
            if (!line.startsWith("MemAvailable:"))
                continue;
            bool valid = false;
            const auto kib = line.mid(13).simplified().split(' ').value(0).toULongLong(&valid);
            if (valid)
                available = multiply(kib, 1024);
            break;
        }
    }
#elif defined(Q_OS_WIN)
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory))
        available = memory.ullAvailPhys;
#elif defined(Q_OS_MACOS)
    vm_statistics64_data_t stats{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    const auto host = mach_host_self();
    vm_size_t page_size = 0;
    if (host_page_size(host, &page_size) == KERN_SUCCESS &&
        host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&stats), &count) == KERN_SUCCESS) {
        const auto reclaimable = quint64(stats.free_count) + stats.inactive_count + stats.external_page_count;
        const auto upper_bound = multiply(reclaimable, page_size);
        available = available ? std::min(*available, upper_bound) : upper_bound;
    }
    mach_port_deallocate(mach_task_self(), host);
#endif
    const auto params = load_parameters(options);
    if (params.n_gpu_layers != 0 && available) {
        const auto hardware = read_hardware();
        for (size_t i = 0; i < ggml_backend_dev_count(); ++i) {
            const auto dev = ggml_backend_dev_get(i);
            const auto backend = QByteArrayView(ggml_backend_reg_name(ggml_backend_dev_backend_reg(dev)));
            struct ggml_backend_dev_props props{};
            ggml_backend_dev_get_props(dev, &props);
            const auto key = QString::fromUtf8(backend) + u':' + QString::fromUtf8(props.name);
            const auto gpu = std::ranges::find_if(hardware.gpus, [&key](const auto &gpu) {
                return gpu.device.key == key;
            });
            if (gpu == hardware.gpus.end() || gpu->device.shared_memory)
                continue;
            if (!gpu->total_bytes) {
                available.reset();
                break;
            }
            *available = add(*available, props.memory_free);
        }
    }
    const auto context = params.n_ctx > 0 ? quint64(params.n_ctx) : model.context;
    const auto memory = context <= 1'048'576
        ? memory_model(model, context, params.n_parallel, params) : std::nullopt;
    const auto lower = add(memory ? memory->place(0, false).minimum_ram : model.tensor_bytes,
        model.projector_bytes);
    LFLOG_DEBUG << "Embedded load preflight: lower bound bytes=" << lower
                << ", combined available bytes=" << available.value_or(0)
                << ", budget known=" << available.has_value();
    if (over(lower, available))
        throw std::runtime_error{"The embedded model exceeds currently available inference memory."};
}

std::unique_ptr<ILocalModelRuntime> make_fit_runtime(FitDefaultsReader defaults, FitHardwareReader hardware)
{
    return std::make_unique<LlamaFitRuntime>(std::move(defaults), hardware ? std::move(hardware) : read_hardware);
}

} // namespace gloriosus::local_llama
