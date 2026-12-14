#include "inference/openai_compatible/chat_request.h"
#include "assistant/service.h"
#include "conversation/conversation_service.h"
#include "conversation/history.h"
#include "execution/execution_registry.h"
#include "storage/database.h"
#include "storage/database_task.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/iinferenceservice.h>
#include "media/attachments.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QCoroTask>

#include <iostream>
#include <stdexcept>

using namespace gloriosus;

namespace {

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

template<class Run>
void expect_invalid(Run run, const char *description)
{
    try {
        run();
    } catch (const std::invalid_argument &) {
        return;
    }
    throw std::runtime_error{description};
}

void write_file(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    expect(file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size(),
        "Could not write fixture attachment.");
}

class FixtureInference final : public IInferenceService {
public:
    QCoro::Task<InferenceResult> infer(InferenceId, InferenceRequest request, IInferenceEventSink &,
        ExecutionContext) override
    {
        expect(ExternalAttachments::present(request.messages), "Conversation dropped the attachment.");
        InferenceResult result;
        result.content.emplace_back(TextContent{"fixture reply"});
        co_return result;
    }
};

QCoro::Task<void> check_history(const QString &database, const AttachmentContent &part,
    const QString &path, const ModelId &model)
{
    expect(co_await storage::initialize_database(database), "Could not initialize attachment history.");
    execution::Registry registry;
    IEventSource source;
    FixtureInference inference;
    const auto assistants = assistant::make_service(database, source, nullptr, {});
    const auto service = chat::make_service(inference, registry, source, {}, {}, database, {}, nullptr,
        nullptr, {}, nullptr, assistants.get());
    const auto persistent = co_await service->create({.title = "Saved media"});
    const auto temporary = co_await service->create({.title = "Private media", .storage = StoragePolicy::MemoryOnly});
    SubmitMessage saved_prompt;
    saved_prompt.content = {TextContent{"before"}, part, TextContent{"after"}};
    saved_prompt.model = model;
    co_await service->submit(persistent, std::move(saved_prompt));
    const auto recovered = co_await chat::History{database}.load(persistent);
    const auto &parts = recovered.messages.front().content;
    expect(parts.size() == 3 && std::get<TextContent>(parts.front()).text == "before" &&
        std::get<AttachmentContent>(parts.at(1)).filename() == "original.png" &&
        std::get<TextContent>(parts.back()).text == "after", "Saved history lost attachment order or reference.");
    co_await service->remove(persistent);
    expect(QFile::exists(path), "Deleting a chat removed its original attachment.");

    SubmitMessage private_prompt;
    private_prompt.content.emplace_back(part);
    private_prompt.model = model;
    co_await service->submit(temporary, std::move(private_prompt));
    const auto private_chat = co_await service->get(temporary);
    expect(ExternalAttachments::present(private_chat.messages.front()), "Private attachment did not stay in RAM.");
    const auto saved_count = co_await storage::database_task(database, "inspect attachment storage", storage::Access::Read,
        [](storage::Database &db) {
            auto rows = db.prepare("SELECT count(*) FROM conversation_turns");
            return rows.next() ? rows.integer(0) : -1;
        });
    expect(saved_count == 0, "Private attachment entered persistent conversation storage.");
    co_await service->remove(temporary);
    expect(QFile::exists(path), "Deleting a private chat removed its original attachment.");
    co_await service->shutdown();
}

QCoro::Task<void> check_attachments(const QString &path, const QString &database)
{
    const auto png = QByteArray::fromHex(
        "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d"
        "4944415408d763f8cfc0f01f00050001ff89993d1d0000000049454e44ae426082");
    write_file(path, png);
    ProviderConfig provider;
    provider.endpoint = QUrl("http://127.0.0.1:8080");
    provider.deployment = ProviderConfig::Deployment::LocalServer;
    provider.id = {QUuid::createUuid()};

    const auto clipboard = ExternalAttachments::authorizeClipboardImage(png, provider);
    expect(clipboard.storage() == AttachmentStorage::Memory && ExternalAttachments::read(clipboard, {}) == png,
        "The clipboard image did not stay in memory with its original bytes.");
    expect_invalid([&] { ExternalAttachments::serialize(clipboard); }, "An in-memory image was persisted as a file reference.");
    auto other_destination = provider;
    other_destination.endpoint = QUrl("http://127.0.0.1:8081");
    expect_invalid([&] { ExternalAttachments::validateDestination(clipboard, other_destination); },
        "The clipboard image was authorized for a different endpoint.");

    auto part = co_await ExternalAttachments::authorize(QUrl::fromLocalFile(path), Modality::Image, provider);
    expect(part.type() == Modality::Image && part.mimeType() == "image/png" &&
        part.filename() == "original.png" && part.storage() == AttachmentStorage::ExternalFile,
        "Incorrect authorized attachment descriptor.");
    const auto metadata = ExternalAttachments::serialize(part);
    expect(!QJsonDocument(metadata).toJson().contains(png.toBase64()), "Storage reference includes media bytes.");
    part = ExternalAttachments::restore(metadata);
    ExternalAttachments::validateDestination(part, provider);

    InferenceRequest request{{provider.id, "vision-fixture"}, Operation::Generate,
        {{{}, Message::Role::User, {TextContent{"before"}, part, TextContent{"after"}}}}, {Modality::Text}};
    request.options.max_output_tokens = 20;
    const auto payload = inference::openai::encode_chat(request, 4096);
    const auto wire = QJsonDocument(payload).toJson();
    const auto content = payload.value("messages").toArray().first().toObject().value("content").toArray();
    const auto image = content.at(1).toObject().value("image_url").toObject().value("url").toString();
    const auto prefix = QStringLiteral("data:image/png;base64,");
    expect(content.size() == 3 && content.at(0).toObject().value("text") == "before" &&
        content.at(2).toObject().value("text") == "after" && image.startsWith(prefix) &&
        QByteArray::fromBase64(image.sliced(prefix.size()).toLatin1()) == png,
        "Typed Chat Completions lost mixed content order or changed attachment bytes.");
    expect(!wire.contains(path.toUtf8()) && !wire.contains("original.png") &&
        !wire.contains(metadata.value("digest").toString().toUtf8()),
        "Request leaked local attachment metadata.");
    auto clipboard_request = request;
    clipboard_request.messages.front().content.at(1) = clipboard;
    const auto clipboard_wire = QJsonDocument(inference::openai::encode_chat(clipboard_request, 4096)).toJson();
    expect(clipboard_wire.contains(png.toBase64()) && !clipboard_wire.contains("clipboard.png"),
        "Clipboard media bytes or display metadata were serialized incorrectly.");

    co_await check_history(database, part, path, request.model);

    auto another = provider;
    another.id = {QUuid::createUuid()};
    expect_invalid([&] { ExternalAttachments::validateDestination(part, another); },
        "The reference was forwarded to a different provider.");
    another = provider;
    another.endpoint = QUrl("http://127.0.0.1:8081");
    expect_invalid([&] { ExternalAttachments::validateDestination(part, another); },
        "The reference was accepted after the endpoint changed.");
    expect_invalid([&] { inference::openai::encode_chat(request, 64); },
        "The serializer ignored the Base64 expansion limit.");

    std::stop_source stop;
    stop.request_stop();
    bool cancelled = false;
    try {
        inference::openai::encode_chat(request, 4096, stop.get_token());
    } catch (const std::runtime_error &) {
        cancelled = true;
    }
    expect(cancelled, "A cancelled request read the attachment.");
    auto altered = png;
    altered.back() ^= 1;
    write_file(path, altered);
    expect_invalid([&] { inference::openai::encode_chat(request, 4096); },
        "The request sent changed bytes from the same file.");
    const auto original = path + ".saved";
    expect(QFile::rename(path, original), "Could not replace the original fixture file.");
    expect_invalid([&] { inference::openai::encode_chat(request, 4096); },
        "The serializer silently dropped a missing file.");
    write_file(path, png);
    expect_invalid([&] { inference::openai::encode_chat(request, 4096); },
        "The request accepted a replacement inode with identical bytes.");
    write_file(path, QByteArray(ExternalAttachments::max_file_bytes + 1, 'a'));
    bool oversize = false;
    try {
        co_await ExternalAttachments::authorize(QUrl::fromLocalFile(path), Modality::Image, provider);
    } catch (const std::invalid_argument &) {
        oversize = true;
    }
    expect(oversize && QFile::exists(original), "Oversize handling modified or removed the original file.");
}

} // namespace

int main(int argc, char **argv)
{
    const QCoreApplication app(argc, argv);
    const QTemporaryDir directory;
    try {
        expect(directory.isValid(), "Could not create attachment fixture directory.");
        QCoro::waitFor(check_attachments(directory.filePath("original.png"), directory.filePath("history.sqlite3")));
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
