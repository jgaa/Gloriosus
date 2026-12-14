#include "gguf_discovery.h"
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

QByteArray fixture(QByteArray arch, std::optional<quint16> shard = {})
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
    text(shard == 1 ? "weights-two" : "weights-one");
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
        QCoro::waitFor(check_registry(directory));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
