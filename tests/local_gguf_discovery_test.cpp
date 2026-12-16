#include "gguf_discovery.h"
#include "llama_fit.h"
#include "../src/backend/models/model_service.h"
#include "../src/backend/storage/database.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QJsonArray>
#include <QTemporaryDir>

#include <iostream>
#include <stdexcept>

namespace {

using namespace gloriosus;
using local_llama::default_profile;
using local_llama::inspect_models;

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

QByteArray fixture(QByteArray arch, std::optional<quint16> shard = {}, QByteArrayView tensor = {})
{
    QByteArray bytes;
    QDataStream out(&bytes, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    const auto text = [&](QByteArrayView value) {
        out << quint64(value.size());
        out.writeRawData(value.data(), value.size());
    };
    const auto string_field = [&](QByteArrayView key, QByteArrayView value) {
        text(key);
        out << quint32(8);
        text(value);
    };
    out.writeRawData("GGUF", 4);
    out << quint32(3) << quint64(1) << quint64(shard ? 8 : 5);
    string_field("general.architecture", arch);
    string_field("general.name", "Catalog fixture");
    string_field("tokenizer.chat_template", "raw fixture template");
    text("general.file_type");
    out << quint32(4) << quint32(0);
    text(arch + ".context_length");
    out << quint32(4) << quint32(4096);
    if (shard) {
        text("split.no");
        out << quint32(2) << *shard;
        text("split.count");
        out << quint32(2) << quint16(2);
        text("split.tensors.count");
        out << quint32(5) << qint32(2);
    }
    if (tensor.empty())
        text(shard == 1 ? "weights-two" : "weights-one");
    else
        text(tensor);
    out << quint32(1) << quint64(1) << quint32(0) << quint64(0);
    bytes.resize((bytes.size() + 31) & ~31, '\0');
    bytes.append(QByteArray(4, '\0'));
    return bytes;
}

QString write_fixture(const QTemporaryDir &directory, const QString &name, const QByteArray &bytes)
{
    QFile file{directory.filePath(name)};
    expect(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "Could not write GGUF fixture");
    return file.fileName();
}

QByteArray fit_fixture(qsizetype extra_metadata_bytes = 0, bool recurrent = false)
{
    QByteArray bytes;
    QDataStream out(&bytes, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    const auto text = [&](QByteArrayView value) {
        out << quint64(value.size());
        out.writeRawData(value.data(), value.size());
    };
    const auto number = [&](QByteArrayView key, quint32 value) {
        text(key);
        out << quint32(4) << value;
    };
    out.writeRawData("GGUF", 4);
    const QByteArray architecture = recurrent ? "qwen35" : "qwen3moe";
    const auto prefix = architecture + '.';
    const int fields = 8 + (extra_metadata_bytes ? 1 : 0) + (recurrent ? 6 : 0);
    out << quint32(3) << quint64(4) << quint64(fields);
    text("general.architecture");
    out << quint32(8);
    text(architecture);
    number(prefix + "context_length", 1024);
    number(prefix + "embedding_length", 512);
    number(prefix + "feed_forward_length", 1024);
    number(prefix + "attention.head_count", 8);
    number(prefix + "attention.head_count_kv", 4);
    number(prefix + "block_count", 2);
    if (recurrent) {
        number(prefix + "full_attention_interval", 2);
        number(prefix + "ssm.conv_kernel", 4);
        number(prefix + "ssm.inner_size", 64);
        number(prefix + "ssm.state_size", 8);
        number(prefix + "ssm.group_count", 2);
        number(prefix + "ssm.time_step_rank", 8);
    }
    text("tokenizer.ggml.tokens");
    out << quint32(9) << quint32(8) << quint64(1);
    text("x");
    if (extra_metadata_bytes) {
        text("tokenizer.chat_template");
        out << quint32(8);
        text(QByteArray(extra_metadata_bytes, 'x'));
    }
    const auto tensor = [&](QByteArrayView name, quint64 size, quint64 offset) {
        text(name);
        out << quint32(1) << size / sizeof(float) << quint32(0) << offset;
    };
    constexpr quint64 expert_bytes = 8 * 1024 * 1024;
    tensor("token_embd.weight", 32, 0);
    tensor("blk.0.attn_q.weight", 32, 32);
    tensor("blk.1.ffn_up_exps.weight", expert_bytes, 64);
    tensor("output.weight", 32, 64 + expert_bytes);
    bytes.resize((bytes.size() + 31) & ~31, '\0');
    bytes.append(QByteArray(expert_bytes + 96, '\0'));
    return bytes;
}

QCoro::Task<void> check_fit(const QTemporaryDir &directory)
{
    using namespace local_llama;
    constexpr quint64 mib = 1024 * 1024;
    const auto file = write_fixture(directory, QStringLiteral("fit.gguf"), fit_fixture());
    ModelFitPackage package{{"gguf", {}, {}, {{"fit.gguf", "weights", {}}}},
        InstalledPackageId{QUuid::createUuid()}, {file}};
    // After headroom, the full GPU estimate should fit in VRAM on its own
    // while the host and GPU estimates together exceed the unified RAM budget below.
    FitHardware hardware{16384 * mib, {{{"dedicated", "Fixture GPU"}, 720 * mib},
        {{"unified", "Fixture unified GPU", true}, 720 * mib}}};
    FitLoadDefaults defaults{true, {{"context", 512}},
        {{"context", 1024}, {"gpu_layers", 3}, {"flash_attention", "on"}}};
    const auto runtime = make_fit_runtime([&](auto) -> QCoro::Task<FitLoadDefaults> {
        co_return FitLoadDefaults{defaults};
    },
        [&] { return hardware; });
    const auto assess = [&](QString device, QJsonObject workload = {}) {
        return runtime->estimateFit(package, {{}, std::move(device), std::move(workload)}, {});
    };
    const auto cpu = co_await assess("cpu");
    expect(cpu.ram.status == ModelFitStatus::Fits && cpu.vram.status == ModelFitStatus::Unavailable &&
        cpu.workload.value("context") == 1024, "CPU placement or load default precedence was lost.");
    const auto gpu = co_await assess("dedicated");
    expect(gpu.vram.status == ModelFitStatus::Fits && gpu.gpu_host_ram,
        "Full GPU placement did not fit the fixture's dedicated VRAM budget.");
    expect(gpu.hybrid && gpu.hybrid->cpu_experts && gpu.hybrid->gpu_layers == 3 &&
        gpu.vram.required_bytes.value() - gpu.hybrid->vram.required_bytes.value() == 8 * mib &&
        gpu.hybrid->ram.required_bytes.value() >= gpu.gpu_host_ram->required_bytes.value() + 8 * mib,
        "CPU expert placement did not move the measured expert tensor into RAM.");
    const QJsonObject long_context{{"context", 4096}};
    const QJsonObject more_slots_workload{{"slots", 3}};
    const auto larger = co_await assess("dedicated", long_context);
    const auto more_slots = co_await assess("dedicated", more_slots_workload);
    expect(larger.ram.required_bytes > gpu.ram.required_bytes && larger.vram.required_bytes > gpu.vram.required_bytes &&
        more_slots.ram.required_bytes > gpu.ram.required_bytes,
        "Context size and slot alignment did not affect KV cache memory.");

    hardware.ram_bytes = 2320 * mib;
    const auto shared = co_await assess("unified");
    expect(shared.gpu_shared_memory && shared.gpu_shared_memory->status == ModelFitStatus::Exceeds &&
        shared.gpu_shared_memory->budget_bytes == 272 * mib &&
        shared.gpu_host_ram->status == ModelFitStatus::Fits && shared.vram.status == ModelFitStatus::Fits &&
        !shared.out_of_scope, "The unified plan did not enforce its coupled memory limit.");
    hardware.ram_bytes = *cpu.ram.required_bytes + 2048 * mib + mib;
    const auto tight = co_await assess("cpu");
    expect(tight.ram.status == ModelFitStatus::Tight, "Expected CPU fit to be tight near the memory limit.");
    hardware.ram_bytes = 2048 * mib;
    const auto exceeds = co_await assess("cpu");
    expect(exceeds.ram.status == ModelFitStatus::Exceeds && exceeds.out_of_scope, "CPU-only lower bound was lost.");

    ModelFitPackage remote{{"gguf", "qwen3moe", {}, {{"remote.gguf", "weights", 100 * mib}}}, {}, {}};
    const ModelFitRequest gpu_request{{}, "dedicated", {}};
    hardware.ram_bytes = 16384 * mib;
    const auto preliminary = co_await runtime->estimateFit(remote, gpu_request, {});
    expect(preliminary.ram.status == ModelFitStatus::Unknown && preliminary.ram.known_bytes == 100 * mib &&
        !preliminary.ram.required_bytes &&
        preliminary.compatibility == Support::Unknown && !preliminary.out_of_scope,
        "Manifest size alone was treated as enough evidence for a placement.");
    const QJsonObject custom{{"ram_budget_gib", 0.5}, {"vram_budget_gib", 0.25}};
    const auto custom_fit = co_await assess("dedicated", custom);
    expect(custom_fit.ram.budget_bytes == 512 * mib && custom_fit.vram.budget_bytes == 256 * mib,
        "Explicit budgets must replace headroom for inspected packages.");
    const ModelFitRequest limited{{}, "dedicated", custom};
    const auto limited_fit = co_await runtime->estimateFit(remote, limited, {});
    expect(limited_fit.ram.budget_bytes == 512 * mib && limited_fit.vram.budget_bytes == 256 * mib &&
        limited_fit.ram.status == ModelFitStatus::Unknown && !limited_fit.out_of_scope,
        "A manifest subtotal must use custom budgets without fabricating a placement.");
    auto bounded = remote;
    const auto fixture = fit_fixture();
    bounded.layout.files.front().bytes = quint64(fixture.size());
    bounded.read_prefix = [prefix = fixture.left(4096)](ModelPackageFile, qsizetype limit, std::stop_token)
        -> QCoro::Task<QByteArray> { co_return prefix.left(limit); };
    const auto inspected = co_await runtime->estimateFit(bounded, gpu_request, {});
    expect(inspected.compatibility == Support::Supported && !inspected.compatibility_verified &&
        inspected.vram.status == ModelFitStatus::Fits, "Bounded GGUF metadata did not establish a likely placement.");

    auto wide_header = remote;
    const auto large_fixture = fit_fixture(9 * mib);
    wide_header.layout.files.front().bytes = quint64(large_fixture.size());
    QList<qsizetype> requested_prefixes;
    wide_header.read_prefix = [&large_fixture, &requested_prefixes](ModelPackageFile, qsizetype limit, std::stop_token)
        -> QCoro::Task<QByteArray> {
        requested_prefixes.append(limit);
        co_return large_fixture.left(limit);
    };
    const auto extended = co_await runtime->estimateFit(wide_header, gpu_request, {});
    expect(extended.compatibility == Support::Supported && extended.vram.status == ModelFitStatus::Fits &&
        requested_prefixes == QList<qsizetype>{8 * mib, 16 * mib} &&
        requested_prefixes.back() < large_fixture.size(),
        "A large GGUF header should trigger a bounded extension and establish fit.");

    auto recurrent = remote;
    const auto recurrent_fixture = fit_fixture(0, true);
    recurrent.layout.files.front().bytes = quint64(recurrent_fixture.size());
    recurrent.read_prefix = [prefix = recurrent_fixture.left(4096)](ModelPackageFile, qsizetype limit, std::stop_token)
        -> QCoro::Task<QByteArray> { co_return prefix.left(limit); };
    const auto recurrent_fit = co_await runtime->estimateFit(recurrent, {{}, "cpu"}, {});
    expect(recurrent_fit.compatibility == Support::Supported && recurrent_fit.ram.status == ModelFitStatus::Fits &&
        recurrent_fit.ram.required_bytes != inspected.ram.required_bytes,
        "Qwen 3.5 must account for both dense attention and recurrent state.");

    bounded.layout.required_projector_type = QStringLiteral("unavailable_fixture_projector");
    const auto unavailable = co_await runtime->estimateFit(bounded, gpu_request, {});
    expect(unavailable.compatibility == Support::Unsupported && unavailable.out_of_scope,
        "An unavailable projector operator was treated as compatible.");
    const QJsonObject oversized{{"ram_budget_gib", 32}, {"vram_budget_gib", 2}};
    const auto capped = co_await assess("dedicated", oversized);
    expect(capped.ram.budget_bytes == hardware.ram_bytes && capped.vram.budget_bytes == 720 * mib,
        "An override exceeded physical capacity.");
    remote.layout.files.push_back({"second.gguf", "weights", {}});
    const auto unknown = co_await runtime->estimateFit(remote, gpu_request, {});
    expect(unknown.ram.status == ModelFitStatus::Unknown && !unknown.ram.known_bytes &&
        !unknown.ram.required_bytes && !unknown.out_of_scope, "Incomplete manifest was treated as a full estimate.");
    defaults.enabled = false;
    const auto disabled = co_await assess("cpu");
    expect(disabled.ram.status == ModelFitStatus::Unavailable && !disabled.out_of_scope,
        "Disabled llama.cpp returned a fit result.");
}

QCoro::Task<void> expect_failure(LocalModelConfig model, ExecutionContext context = {})
{
    bool rejected = false;
    try {
        auto profile = default_profile(model.id.provider);
        model.residency_group = profile.default_group;
        profile.models = {std::move(model)};
        co_await inspect_models(std::move(profile), context);
    } catch (const std::exception &) {
        rejected = true;
    }
    expect(rejected, "GGUF discovery accepted an invalid or cancelled request");
}

QCoro::Task<void> check_discovery(const QTemporaryDir &directory)
{
    const ProviderId provider{QUuid::createUuid()};
    auto profile = default_profile(provider);
    profile.load_defaults = {{"context", 2048}, {"threads", 4}};
    profile.groups.front().load_defaults = {{"context", 4096}, {"slots", 2}};
    LocalModelConfig model{{provider, QStringLiteral("stable-id")}, profile.default_group,
        {write_fixture(directory, QStringLiteral("test-00001-of-00002.gguf"), fixture("llama", 0))},
        {}, {{"context", 8192}, {"flash_attention", "off"}}};
    co_await expect_failure(model);
    const auto second = write_fixture(directory, QStringLiteral("test-00002-of-00002.gguf"), fixture("llama", 1));
    profile.models = {model};
    const auto discovered = co_await inspect_models(profile, {});
    expect(discovered.size() == 1 && discovered.front().config.files.size() == 2 &&
               discovered.front().config.files.back() == second, "GGUF split was not resolved in order");
    const auto &options = discovered.front().load_options;
    expect(options.context == 8192 && options.threads == 4 && options.slot_count == 2 &&
               options.flash_attention == local_llama::LoadOptions::FlashAttention::Disabled,
           "Local llama.cpp load option precedence was lost");
    const auto &descriptor = discovered.front().descriptor;
    expect(descriptor.id == model.id && descriptor.loadState == ModelDescriptor::LoadState::Unloaded &&
               descriptor.training_context_tokens == 4096 && descriptor.metadata.value("architecture") == "llama" &&
               descriptor.metadata.value("gguf_file_type") == 0 && !descriptor.metadata.contains("file") &&
               descriptor.metadata.value("chat_template_sha256").toString().size() == 64,
           "GGUF descriptor lost observed metadata or included backend-only data");

    auto projector = model;
    projector.projector = directory.filePath(QStringLiteral("missing-projector.gguf"));
    co_await expect_failure(projector);
    projector.projector = write_fixture(directory, QStringLiteral("projector.gguf"), fixture("clip"));
    auto with_projector = profile;
    projector.files = {directory.path()};
    with_projector.models = {projector};
    expect((co_await inspect_models(with_projector, {})).size() == 1, "GGUF directory or projector was not recognized");
    projector.files = {*projector.projector};
    co_await expect_failure(projector);

    auto bad = model;
    bad.files = {write_fixture(directory, QStringLiteral("renamed.gguf"),
        fixture("qwen4exp", {}, "blk.40.nextn.eh_proj.weight"))};
    co_await expect_failure(bad);
    expect(gloriosus::local_llama::inspect_memory(bad, {}).incompatible,
        "MTP-only GGUF was considered a usable model");
    bad.files = {write_fixture(directory, QStringLiteral("base.gguf"),
        fixture("qwen4exp", {}, "blk.0.hc_attn_norm.weight"))};
    gloriosus::local_llama::validate_model_for_load(bad, {});
    auto broken = fixture("llama");
    broken.chop(1);
    bad.files = {write_fixture(directory, QStringLiteral("truncated.gguf"), broken)};
    co_await expect_failure(bad);
    QByteArray oversized = fixture("llama");
    oversized.replace(24, 8, QByteArray(8, '\xff'));
    bad.files = {write_fixture(directory, QStringLiteral("oversized.gguf"), oversized)};
    co_await expect_failure(bad);

    auto invalid_options = model;
    invalid_options.load_overrides.insert("argv", QJsonArray{});
    co_await expect_failure(invalid_options);
    for (const auto invalid : {QStringLiteral("foreign group"), QStringLiteral("over capacity"), QStringLiteral("zero timeout")}) {
        auto invalid_profile = profile;
        if (invalid == u"foreign group") {
            invalid_profile.models.front().residency_group = {QUuid::createUuid()};
        } else if (invalid == u"zero timeout") {
            invalid_profile.groups.front().idle_timeout = std::chrono::seconds::zero();
        } else {
            invalid_profile.models.front().preload = true;
            auto extra = invalid_profile.models.front();
            extra.id.model = QStringLiteral("second-model");
            invalid_profile.models.push_back(std::move(extra));
        }
        bool rejected = false;
        try {
            local_llama::validate_profile(invalid_profile);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        expect(rejected, "Local profile accepted invalid residency settings");
    }

    std::stop_source cancellation;
    cancellation.request_stop();
    co_await expect_failure(model, ExecutionContext{{}, cancellation.get_token()});
}

QCoro::Task<void> check_registry(const QTemporaryDir &profile)
{
    const QTemporaryDir library;
    const QTemporaryDir other;
    expect(library.isValid() && other.isValid(), "Could not create library fixture");
    const auto path = profile.filePath(QStringLiteral("library.sqlite"));
    expect(co_await storage::initialize_database(path), "Could not create library database");
    IEventSource source;
    auto service = make_model_service(path, source);
    const auto providers = co_await service->providers();
    expect(providers.size() == 1, "The profile did not provision one embedded provider");
    const auto provider = providers.front().id;
    const auto one = write_fixture(library, QStringLiteral("one.gguf"), fixture("llama"));
    const auto two = write_fixture(library, QStringLiteral("two.gguf"), fixture("llama"));
    write_fixture(library, QStringLiteral("mmproj-two.gguf"), fixture("clip"));
    write_fixture(library, QStringLiteral("bad.gguf"), "not a GGUF");
    LocalModelConfig registration;
    registration.files.append(one);
    const auto first = co_await service->registerLocalModel(provider, registration);
    expect((co_await service->registerLocalModel(provider, registration)) == first, "A duplicate changed identity");
    QStringList directories{library.path()};
    co_await service->importLocalModels(provider, directories, true);
    auto records = co_await service->modelRecords(provider);
    expect(records.size() == 2, "Overlapping registration, companion or malformed model changed the catalog count");
    const auto second = records.front().config.id == first ? records.back().config.id : records.front().config.id;
    auto target = co_await load_inference_target(path, second);
    expect(target.local && target.local->files == QStringList{two} && target.local->projector &&
        target.local->projector->endsWith(u"mmproj-two.gguf"), "The model ID resolved the wrong weights or projector");
    target.model.config.overrides.name = QStringLiteral("My local model");
    co_await service->configureModel(target.model.config);

    // Per-file document exports can share names without sharing a parent directory.
    const auto split_one = write_fixture(other, QStringLiteral("split-00001-of-00002.gguf"), fixture("llama", 0));
    const auto split_two = write_fixture(library, QStringLiteral("split-00002-of-00002.gguf"), fixture("llama", 1));
    QStringList split_selection{split_two, split_one};
    co_await service->importLocalModels(provider, split_selection, false);
    expect((co_await service->modelRecords(provider)).size() == 3, "Distinct shard references did not register as one model");

    service.reset();
    expect(co_await storage::initialize_database(path), "The library database could not reopen");
    service = make_model_service(path, source);
    expect((co_await service->providers()).front().id == provider &&
        (co_await service->modelRecords(provider)).size() == 3, "Provider or registrations changed after reopening");
    const auto moved = other.filePath(QStringLiteral("renamed.gguf"));
    expect(QFile::rename(two, moved), "Could not relocate the test fixture");
    co_await service->refreshModels(provider);
    expect((co_await service->models()).size() == 2 &&
        (co_await service->modelRecords(provider)).size() == 3, "A missing model disappeared from the library");
    QStringList replacement{moved};
    co_await service->importLocalModels(provider, replacement, false, second);
    target = co_await load_inference_target(path, second);
    expect(target.local->files == replacement && target.model.effective.name == u"My local model",
        "Locate lost stable identity or overrides");
#ifdef Q_OS_LINUX
    const auto in_directory = library.filePath(QStringLiteral("one-renamed.gguf"));
    expect(QFile::rename(one, in_directory), "Could not rename a model inside its registered directory");
    co_await service->refreshModels(provider);
    const auto renamed = co_await load_inference_target(path, first);
    expect(renamed.local->files == QStringList{in_directory} &&
        (co_await service->modelRecords(provider)).size() == 3, "Rescanning a rename duplicated the model ID");
#else
    const auto &in_directory = one;
#endif
    co_await service->removeModelConfig(first);
    co_await service->refreshModels(provider);
    expect(QFile::exists(in_directory) && (co_await service->modelRecords(provider)).size() == 2,
        "Removal deleted external files or a rescan restored an excluded registration");
}

} // namespace

int main(int argc, char **argv)
{
    const QCoreApplication app(argc, argv);
    try {
        const QTemporaryDir directory;
        expect(directory.isValid(), "Could not create GGUF fixture directory");
        QCoro::waitFor(check_discovery(directory));
        QCoro::waitFor(check_fit(directory));
        QCoro::waitFor(check_registry(directory));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
