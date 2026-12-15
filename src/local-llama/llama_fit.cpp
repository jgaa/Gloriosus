#include "llama_fit.h"
#include "gguf_discovery.h"
#include "llama_load_parameters.h"

#include <gloriosus/logging.h>

#include <ggml-backend.h>
#include <llama-arch.h>

#include <QCoreApplication>
#include <QFileInfo>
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
    // Standard decoder KV geometry validated against the pinned loader. Other
    // GGUF architectures can require recurrent state, MLA or per-layer shapes.
    return architecture == u"llama" || architecture == u"qwen2" || architecture == u"qwen2moe" ||
        architecture == u"qwen3" || architecture == u"qwen3moe";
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
    quint64 scratch;
    quint64 host_output;

    Placement place(size_t gpu_layers, bool cpu_experts) const
    {
        const bool gpu = gpu_layers > 0;
        quint64 host = model.host_weights;
        quint64 device = 0;
        for (size_t index = 0; index < model.layers.size(); ++index) {
            const auto &layer = model.layers[index];
            const auto bytes = add(layer.weights, layer_cache);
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
        host = add(host, add(host_output, add(host_workspace, projector_workspace)));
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
    const auto cache = multiply(tokens, add(multiply(width_k, ggml_type_size(params.cache_type_k)),
                                            multiply(width_v, ggml_type_size(params.cache_type_v))));
    // Bound ordinary activations, FFN intermediates and the non-flash score
    // matrices. Flash Auto can fall back to ordinary attention at runtime.
    const auto microbatch = std::min(tokens, quint64(params.n_ubatch));
    const auto activations = add(multiply(model.embedding, 96), multiply(model.feed_forward, 32));
    const auto scores = params.flash_attn_type == LLAMA_FLASH_ATTN_TYPE_ENABLED ? 0
        : multiply(multiply(tokens, model.heads), 2 * sizeof(float));
    const auto scratch = add(128 * mib, multiply(microbatch, add(activations, scores)));
    const auto output = add(32 * mib, multiply(multiply(model.vocabulary,
        std::max(quint64(slot_count), microbatch)), sizeof(float)));
    return MemoryModel{model, cache, scratch, output};
}

double utilization(quint64 bytes, Bytes limit)
{
    return limit && *limit ? double(bytes) / double(*limit) : std::numeric_limits<double>::infinity();
}

bool over(quint64 bytes, Bytes limit)
{
    return limit && bytes > *limit;
}

// A manifest gives the resident weight scale, but no tensor geometry. Keep
// compatibility unknown and never reject a package based on these allowances.
void estimate_manifest(ModelFitEstimate &result, quint64 weights, QStringView architecture,
    quint64 context, int slot_count, bool flash, Bytes ram, Bytes vram, bool gpu, bool shared)
{
    // Allow for alignment, graph buffers, output and a per-slot workspace.
    // Approximate KV + attention scratch per token, with a larger allowance
    // for unknown geometry. Context is shared, not multiplied by slot count.
    const auto tokens = context ? context : 4096;
    if (!context)
        result.workload.insert("assumed_context", int(tokens));
    const auto cache_kib = known_attention(architecture) ? 256 : 512;
    const auto cache = multiply(tokens, (cache_kib + (flash ? 0 : 128)) * 1024);
    const auto workspace = add(512 * mib, multiply(slot_count, 64 * mib));
    const auto resident = add(weights, weights / 16);
    const auto demand = add(resident, cache);
    result.ram = classify(add(demand, workspace), ram, weights);
    if (!gpu) {
        result.vram.status = ModelFitStatus::Unavailable;
        return;
    }
    const auto host = add(workspace, weights / 16);
    result.gpu_host_ram = classify(host, ram);
    result.vram = classify(add(demand, workspace), vram);
    if (shared)
        result.gpu_shared_memory = classify(add(host, *result.vram.required_bytes), ram);
    if (!ram || !vram || *vram <= workspace || *ram <= workspace)
        return;

    // Estimate a split by usable capacity. Never discount inactive experts.
    // Only inspected tensors can establish actual layer/expert boundaries.
    const auto fraction = double(*vram - workspace) / (double(*vram - workspace) + (*ram - workspace));
    const auto moved = std::min(*vram - workspace, multiply(demand / 1024, quint64(fraction * 1024)));
    if (!moved || moved >= demand)
        return;
    const auto cpu_part = add(workspace, demand - moved);
    const auto gpu_part = add(workspace, moved);
    result.hybrid = ModelFitEstimate::Hybrid{classify(cpu_part, ram), classify(gpu_part, vram),
        label("Approximate split, layer placement unverified"),
        shared ? std::optional{classify(add(cpu_part, gpu_part), ram)} : std::nullopt, {}, false};
}

ModelFitEstimate estimate(const ModelFitPackage &package, ModelFitRequest request,
    const FitLoadDefaults &defaults, const FitHardware &hardware, std::stop_token cancellation)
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

    const auto metadata = inspect(package, cancellation);
    if (cancellation.stop_requested())
        throw std::runtime_error{"Model fit assessment was cancelled."};
    if (metadata && (metadata->incompatible ||
        llm_arch_from_string(metadata->architecture.toStdString()) == LLM_ARCH_UNKNOWN))
        return unavailable(Support::Unsupported);
    const auto context = params.n_ctx > 0 ? quint64(params.n_ctx) : metadata ? metadata->context : 0;
    if (context > 0 && context <= 1'048'576)
        result.workload.insert("context", int(context));
    const auto architecture = metadata ? metadata->architecture : package.layout.architecture;
    if (metadata && known_attention(architecture))
        result.compatibility = Support::Supported;
    const auto memory = metadata && context <= 1'048'576
        ? memory_model(*metadata, context, slot_count, params) : std::nullopt;
    if (!memory) {
        const auto known = metadata ? Bytes{add(metadata->tensor_bytes, metadata->projector_bytes)}
            : package.installed ? std::nullopt : manifest_size(package.layout);
        if (known && *known && !package.installed && context <= 1'048'576) {
            estimate_manifest(result, *known, architecture, context, slot_count,
                params.flash_attn_type == LLAMA_FLASH_ATTN_TYPE_ENABLED, ram_budget, vram_budget,
                gpu_available, shared);
            return result;
        }
        result.ram = classify({}, ram_budget, known);
        result.vram = classify({}, vram_budget);
        if (!gpu_available)
            result.vram.status = ModelFitStatus::Unavailable;
        else if (shared)
            result.gpu_shared_memory = classify({}, ram_budget);
        LFLOG_DEBUG << "Fit assessment: insufficient GGUF metadata for context and placement";
        return result;
    }

    const auto cpu = memory->place(0, false);
    result.ram = classify(cpu.ram, ram_budget);
    if (!gpu_available) {
        result.vram.status = ModelFitStatus::Unavailable;
        result.out_of_scope = result.device == u"cpu" && over(cpu.minimum_ram, ram_budget);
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

    QCoro::Task<ModelFitRuntime> info() const override
    {
        const auto future = QtConcurrent::run(hardware_);
        const auto hardware = co_await future;
        ModelFitRuntime result{key(), label("Embedded llama"), {{QString::fromLatin1(cpu_key), label("CPU")}}, {}};
        result.ram_bytes = hardware.ram_bytes;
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
        const auto future = QtConcurrent::run([hardware = hardware_, defaults, package = std::move(package),
                                                  request = std::move(request), cancellation]
                                                (QPromise<ModelFitEstimate> &promise) mutable {
            try {
                if (cancellation.stop_requested())
                    throw std::runtime_error{"Model fit assessment was cancelled."};
                promise.addResult(estimate(package, std::move(request), defaults,
                    defaults.enabled ? hardware() : FitHardware{}, cancellation));
            } catch (...) {
                promise.setException(std::current_exception());
            }
        });
        co_return co_await future;
    }

private:
    FitDefaultsReader defaults_;
    FitHardwareReader hardware_;
};

} // namespace

std::unique_ptr<ILocalModelRuntime> make_fit_runtime(FitDefaultsReader defaults, FitHardwareReader hardware)
{
    return std::make_unique<LlamaFitRuntime>(std::move(defaults), hardware ? std::move(hardware) : read_hardware);
}

} // namespace gloriosus::local_llama
