#include "models/hugging_face_metadata.h"
#include "models/hugging_face_repository.h"
#include "models/package_store.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoroTimer>
#include <QUrlQuery>

#include <deque>
#include <iostream>
#include <stdexcept>

namespace {

using namespace gloriosus;
using namespace gloriosus::repositories;
using namespace std::chrono_literals;

void require(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error{description};
}

template<class T>
void fails(QCoro::Task<T> task, const char *message)
{
    try {
        QCoro::waitFor(std::move(task));
    } catch (const std::exception &error) {
        require(QByteArrayView(error.what()).contains(message), error.what());
        return;
    }
    throw std::runtime_error{"Expected repository request to fail."};
}

QByteArray next_link(QUrl url, const QString &cursor)
{
    QUrlQuery query(url);
    query.removeAllQueryItems("cursor");
    query.addQueryItem("cursor", QString::fromLatin1(QUrl::toPercentEncoding(cursor)));
    url.setQuery(query);
    return '<' + url.toEncoded() + ">; rel=\"next\"";
}

struct Fixture {
    struct Response {
        QByteArray body;
        QString next;
        int status = 200;
        QByteArray link;
    };
    struct Request {
        QUrl url;
        QByteArray credential;
    };
    std::deque<Response> responses;
    std::vector<Request> requests;

    MetadataRequest transport()
    {
        return [this](QUrl url, QByteArray credential, std::stop_token cancellation) -> QCoro::Task<MetadataResponse> {
            require(!cancellation.stop_requested(), "Cancelled query dispatched a request.");
            requests.push_back({url, std::move(credential)});
            require(!responses.empty(), "Unexpected metadata request.");
            auto response = std::move(responses.front());
            responses.pop_front();
            if (!response.next.isEmpty())
                response.link = next_link(url, response.next);
            co_return MetadataResponse{std::move(response.body), std::move(response.link), response.status};
        };
    }

    void page(QByteArray body, QString next = {})
    {
        responses.push_back({std::move(body), std::move(next)});
    }
};

class FakeRepository final : public IModelRepository {
public:
    const ModelRepositoryId id{QUuid{"ed50732d-5e4d-40ec-91b5-bbc3b1ab5697"}};
    int searches = 0;
    int expansions = 0;

    ModelRepositoryInfo info() const override
    {
        return {id, "Fixture", {ModelSearchSort::Likes}, {}, {ModelSearchFilter::Architecture}};
    }

    QCoro::Task<RepositoryModelPage> search(ModelSearchQuery query, std::stop_token cancellation) override
    {
        require(query.sort == ModelSearchSort::Likes && query.architecture == ModelArchitecture::Dense &&
            !cancellation.stop_requested(), "The fake adapter received the wrong query.");
        ++searches;
        RepositoryModelPage page;
        RepositoryModel model;
        model.id = {id, "different-source"};
        page.models.push_back(std::move(model));
        co_return page;
    }

    QCoro::Task<RepositoryModelDetails> details(RepositoryModelId model, std::stop_token) override
    {
        ++expansions;
        RepositoryModelDetails details;
        details.model.id = model;
        details.revision = "fixture-revision";
        details.packages.push_back({
            {model, details.revision, "video"}, "Video",
            {"fixture-format", {}, {}, {{"encoder", "text-encoder", 10},
                {"decoder", "video-decoder", 20}, {"audio", "audio-decoder", 30}}}
        });
        co_return details;
    }

    QCoro::Task<ModelDownloadManifest> resolveDownload(ModelPackageId package, std::stop_token cancellation) override
    {
        auto listing = co_await details(package.model, cancellation);
        require(listing.packages.front().id == package, "Wrong video fixture revision or variant.");
        co_return ModelDownloadManifest{std::move(listing.packages.front()), {}};
    }
};

class VideoFit final : public ILocalModelRuntime {
public:
    QString key() const override { return QStringLiteral("fixture-video"); }
    std::vector<ModelDiscoveryPurpose> discoveryPurposes() const override
    {
        return {{key(), "Generate video", {QStringLiteral("fixture-format")}}};
    }

    QCoro::Task<ModelFitRuntime> info() const override
    {
        co_return ModelFitRuntime{key(), "Video fixture"};
    }

    QCoro::Task<ModelFitEstimate> estimateFit(ModelFitPackage package, ModelFitRequest request,
        std::stop_token cancellation) override
    {
        require(!cancellation.stop_requested() && package.local_paths.isEmpty(), "Unexpected video fit input.");
        const auto frames = request.workload.value("frames").toInt();
        if (frames < 1 || frames > 120)
            throw std::invalid_argument{"Frames must be between 1 and 120."};
        ModelFitEstimate result;
        require(package.layout.format == "fixture-format" && package.layout.files.size() == 3 &&
            package.layout.files[0].role == "text-encoder" && package.layout.files[2].role == "audio-decoder",
            "Video fixture lost its required components.");
        quint64 bytes = 0;
        for (const auto &file : package.layout.files)
            bytes += file.bytes.value();
        result.compatibility = Support::Supported;
        result.workload = {{"frames", frames}};
        result.ram = {ModelFitStatus::Fits, bytes + 100 * frames, 16384};
        co_return result;
    }
};

void fit_dispatch()
{
    auto fake = std::make_unique<FakeRepository>();
    const ModelPackageId package{{fake->id, "different-source"}, "fixture-revision", "video"};
    std::vector<std::unique_ptr<IModelRepository>> adapters;
    adapters.push_back(std::move(fake));
    std::vector<std::unique_ptr<ILocalModelRuntime>> runtimes;
    runtimes.push_back(std::make_unique<VideoFit>());
    auto hub = make_model_hub({}, std::move(adapters), nullptr, nullptr, std::move(runtimes));
    const auto infos = QCoro::waitFor(hub->fitRuntimes());
    require(infos.size() == 1 && infos.front().key == "fixture-video" &&
        infos.front().discovery_purposes.front().formats == QStringList{QStringLiteral("fixture-format")},
        "The non-GGUF integration did not expose its discovery scope.");
    const auto short_video = QCoro::waitFor(hub->estimateFit(package, {"fixture-video", {}, {{"frames", 10}}}));
    const auto long_video = QCoro::waitFor(hub->estimateFit(package, {"fixture-video", {}, {{"frames", 20}}}));
    require(short_video.compatibility == Support::Supported && short_video.ram.required_bytes == 1060 &&
        long_video.ram.required_bytes == 2060, "Video workload and components were not reflected in fit.");
    fails(hub->estimateFit(package, {"fixture-video"}), "Frames");
    const auto disabled = QCoro::waitFor(hub->estimateFit(package, {"local-llama"}));
    require(disabled.ram.status == ModelFitStatus::Unavailable && !disabled.out_of_scope,
        "Missing runtime was treated as package incompatibility.");
}

void repository_dispatch()
{
    Fixture fixture;
    auto hf = make_hugging_face_repository({}, fixture.transport());
    auto fake = std::make_unique<FakeRepository>();
    auto *observer = fake.get();
    const auto hf_id = hf->info().id;
    const auto fake_id = fake->id;
    std::vector<std::unique_ptr<IModelRepository>> adapters;
    adapters.push_back(std::move(hf));
    adapters.push_back(std::move(fake));
    auto hub = make_model_hub({}, std::move(adapters));
    const auto infos = QCoro::waitFor(hub->repositories());
    require(infos.size() == 2 && infos[0].id == hf_id && infos[1].id == fake_id &&
        infos[0].sort_orders != infos[1].sort_orders && infos[0].remote_filters != infos[1].remote_filters &&
        fixture.requests.empty(), "Repository enumeration lost capabilities or performed I/O.");

    ModelSearchQuery query;
    query.sort = ModelSearchSort::Likes;
    query.architecture = ModelArchitecture::Dense;
    const auto second = QCoro::waitFor(hub->search(fake_id, query));
    const auto details = QCoro::waitFor(hub->details(second.models.at(0).id));
    require(observer->searches == 1 && observer->expansions == 1 && fixture.requests.empty() &&
        details.model.id.repository == fake_id && details.packages.at(0).layout.files.size() == 3,
        "Hub did not dispatch to the selected repository or lost the multi-component layout.");
    fixture.page(R"([{"id":"owner/model"}])");
    const auto first = QCoro::waitFor(hub->search(hf_id, {}));
    require(first.models.at(0).id.repository == hf_id && observer->searches == 1,
        "Hub contacted the wrong repository for the Hugging Face search.");
    fails(hub->search({}, {}), "Unknown model repository");
}

void discovery_rules()
{
    namespace hf = gloriosus::repositories::hugging_face;
    using enum Modality;
    using Feature = OperationDescriptor::Feature;
    const auto listing = [](QString tag) {
        return hf::read_model({{"id", "owner/model"}, {"pipeline_tag", tag}}, {});
    };
    auto chat = listing("text-generation");
    auto vision = chat;
    vision.advertised_operations.front().combinations.front().optionalInput = {Image};
    vision.advertised_operations.front().features = {{Feature::ToolCalling, Support::Supported}};
    auto caption = listing("image-text-to-text");
    auto split = caption;
    split.advertised_operations.front().combinations.push_back({{Text}, {}, {Image}});
    const auto unknown = listing("");
    ModelSearchQuery query;
    query.capabilities = {{Operation::Generate, Text, Text, {}, ModelFilterMatch::Require, true}};
    require(hf::matches(chat, query) && hf::matches(vision, query) && hf::remote_pipeline(query.capabilities).isEmpty(),
        "Text exchange must include optional vision without limiting the pipeline.");
    for (const auto &other : {caption, split, listing("text-to-image"), listing("text-to-speech"),
                              listing("automatic-speech-recognition"), unknown}) {
        require(!hf::matches(other, query) && hf::matches(other, {}), "Default or cleared mode matching failed.");
    }
    query.capabilities.front().input_alone = false;
    require(hf::matches(caption, query), "Input presence must allow other mandatory inputs.");
    query.capabilities = {{Operation::Generate, Image, {}, {}, ModelFilterMatch::Exclude, false, true}};
    require(!hf::matches(vision, query) && hf::matches(chat, query) && hf::matches(unknown, query),
        "Deny vision must exclude positive evidence only.");
    query.capabilities = {{Operation::Generate, {}, {}, Feature::ToolCalling, ModelFilterMatch::Require},
                          {Operation::Generate, {}, {}, Feature::Reasoning, ModelFilterMatch::Exclude}};
    require(hf::matches(vision, query) && !hf::matches(unknown, query), "Tools require positive evidence.");
    vision.advertised_operations.front().features.push_back({Feature::Reasoning, Support::Supported});
    require(!hf::matches(vision, query), "Reasoning denial was dropped.");
    require(chat.web_page == QUrl{"https://huggingface.co/owner/model"} &&
        hf::read_model({{"id", "single"}}, {}).web_page == QUrl{"https://huggingface.co/single"},
        "Unexpected canonical model page.");
    for (const auto *id : {"../x", "owner/a?token=x", "https://evil", "x%2fy", "a@b/x", "a/b/c", "x.git", "a--b", "api/models"})
        require(!hf::read_model({{"id", id}}, {}).web_page, "Unsafe model page.");
}

void claims_and_paging()
{
    Fixture fixture;
    auto adapter = make_hugging_face_repository("fixture-token", fixture.transport());
    fixture.page(R"([
        {"id":"owner/uncensored-abliterated","pipeline_tag":"text-generation","downloads":81,
         "tags":["uncensored","abliterated","tool-calling","moe"],"config":{"uncensored":false,"num_experts":1},
         "cardData":{"capabilities":{"tool_calling":false}}},
        {"id":"owner/unknown-count","pipeline_tag":"text-generation","downloadsAllTime":30000,
         "tags":["tool-calling"],"config":{"num_experts":8}},
        {"id":"owner/image","pipeline_tag":"text-to-image","downloads":83,"tags":["tool-calling","moe"]}
    ])", "a+/=b");
    fixture.page(R"([
        {"id":"owner/model-abliterated","pipeline_tag":"text-generation","downloads":124,"downloadsAllTime":2200,
         "createdAt":"2025-01-02T03:04:05.001Z","lastModified":"2026-03-02T03:04:05Z",
         "trendingScore":1.5,"gated":"manual","private":false,
         "tags":["tool-calling"],"gguf":{"architecture":"qwen3moe"},"cardData":{"release_date":"2025-03-04"}}
    ])");

    ModelSearchQuery query;
    query.text = "A + B/#";
    query.format = "GGUF";
    query.sort = ModelSearchSort::Downloads;
    query.architecture = ModelArchitecture::MixtureOfExperts;
    query.uncensored = ModelFilterMatch::Exclude;
    query.abliterated = ModelFilterMatch::Require;
    query.minimum_downloads = 0;
    query.capabilities.push_back({Operation::Generate, Modality::Text, Modality::Text,
        OperationDescriptor::Feature::ToolCalling});
    const auto page = QCoro::waitFor(adapter->search(query, {}));
    require(page.models.size() == 1 && fixture.requests.size() == 2 && page.next_cursor.isEmpty(),
        "Search failed to retrieve additional pages and apply local filters.");
    const auto &match = page.models.front();
    require(match.uncensored.support == Support::Unknown && match.abliterated.support == Support::Supported &&
        match.abliterated.source == ModelClaimSource::NameHeuristic &&
        match.architecture_source == ModelClaimSource::RepositoryMetadata &&
        match.advertised_feature_source == ModelClaimSource::ModelCard, "Catalog claim provenance was lost.");
    require(match.access == RepositoryModel::Access::Gated && match.downloads->count == 124 &&
        match.downloads->rolling_days == 30 && match.lifetime_downloads == 2200 && !match.likes &&
        match.trending_score == 1.5 && match.released->date() == QDate(2025, 3, 4) &&
        match.created->date() == QDate(2025, 1, 2) && match.updated->date() == QDate(2026, 3, 2),
        "Metrics, access, and date semantics were not preserved.");
    const QUrlQuery first{fixture.requests.front().url};
    const QUrlQuery next{fixture.requests.back().url};
    require(first.queryItemValue("filter") == "gguf" && first.queryItemValue("sort") == "downloads" &&
        first.queryItemValue("search", QUrl::FullyDecoded) == "A + B/#" &&
        next.queryItemValue("cursor", QUrl::FullyDecoded) == "a+/=b" &&
        fixture.requests.back().credential == "fixture-token", "Server parameters or repository credential changed.");

    fixture.page(R"([
        {"id":"owner/no-count","pipeline_tag":"text-generation","downloadsAllTime":10},
        {"id":"owner/zero","pipeline_tag":"text-generation","downloads":0},
        {"id":"owner/negative-abliterated","pipeline_tag":"text-generation","downloads":1,
         "tags":["abliterated","tool-calling","moe"],"config":{"num_experts":1,"abliterated":false},
         "cardData":{"capabilities":{"tool_calling":false}}},
        {"id":"owner/vision","pipeline_tag":"image-text-to-text","downloads":1,
         "cardData":{"capabilities":{"tool_calling":true}}}
    ])");
    query = {};
    query.minimum_downloads = 0;
    query.abliterated = ModelFilterMatch::Exclude;
    query.capabilities = {{Operation::Generate, Modality::Image, Modality::Text, OperationDescriptor::Feature::ToolCalling,
        ModelFilterMatch::Exclude}};
    const auto excluded = QCoro::waitFor(adapter->search(query, {}));
    require(excluded.models.size() == 2 && excluded.models[0].id.entry == "owner/zero" &&
        excluded.models[1].abliterated.support == Support::Unsupported &&
        excluded.models[1].architecture == ModelArchitecture::Dense &&
        excluded.models[1].advertised_operations.at(0).features.at(0).support == Support::Unsupported,
        "Missing, positive and negative claims were conflated.");
}

void continuation_and_coverage()
{
    Fixture fixture;
    auto adapter = make_hugging_face_repository({}, fixture.transport());
    ModelSearchQuery query;
    query.capabilities = {{Operation::Transcribe, Modality::Audio, Modality::Text}};
    for (int page = 1; page <= 12; ++page)
        fixture.page("[]", QString::number(page));
    auto result = QCoro::waitFor(adapter->search(query, {}));
    require(result.coverage == RepositoryModelPage::Coverage::RetrievedResults && !result.next_cursor.isEmpty() &&
        fixture.requests.size() == 4 && QUrlQuery(fixture.requests.front().url).queryItemValue("pipeline_tag") ==
            "automatic-speech-recognition", "Bounded fetch or source-side operation filter failed.");
    auto altered = query;
    altered.text = "other";
    altered.cursor = result.next_cursor;
    fails(adapter->search(altered, {}), "expired Hugging Face search cursor");
    require(fixture.requests.size() == 4, "An altered query triggered a request.");
    for (int turn = 0; turn < 2; ++turn) {
        query.cursor = result.next_cursor;
        result = QCoro::waitFor(adapter->search(query, {}));
    }
    require(result.coverage == RepositoryModelPage::Coverage::RetrievedResults && result.next_cursor.isEmpty() &&
        fixture.requests.size() == 12, "Search continuation bypassed the total request budget.");

    fixture.responses.push_back({"[]", {}, 200, "<https://outside.invalid/api/models?cursor=test>; rel=\"next\""});
    fails(adapter->search({}, {}), "invalid search continuation");
    fixture.responses.push_back({"[]", {}, 200, "<https://huggingface.co/api/models?cursor=test>; rel=\"next\""});
    fails(adapter->search({}, {}), "changed the search parameters");
    fixture.page("[]", "repeat");
    fixture.page("[]", "repeat");
    fails(adapter->search({}, {}), "repeated a search continuation");

    fixture.page(R"([{"id":"owner/new-created","createdAt":"2026-04-04T00:00:00Z"},
        {"id":"owner/old-release","cardData":{"release_date":"2025-05-01"}}])", "older-page");
    fixture.page(R"([{"id":"owner/new-release","cardData":{"release_date":"2025-06-01"}}])");
    query = {};
    query.sort = ModelSearchSort::Released;
    result = QCoro::waitFor(adapter->search(query, {}));
    require(result.coverage == RepositoryModelPage::Coverage::RetrievedResults && result.models.size() == 3 &&
        result.models.front().id.entry == "owner/new-release" && !result.models.back().released,
        "Local release sort used the wrong date, ordering, or coverage.");

    fixture.page(R"([{"id":"owner/open","private":false,"gated":false},{"id":"owner/unreported"}])");
    result = QCoro::waitFor(adapter->search({}, {}));
    require(result.models.at(0).access == RepositoryModel::Access::Public &&
        result.models.at(1).access == RepositoryModel::Access::Unknown &&
        fixture.requests.back().credential.isEmpty(), "Anonymous access or unknown gating was misrepresented.");
}

const QString old_revision(40, u'a');
const QString new_revision(40, u'b');

QByteArray listing(const QString &revision, const QJsonArray &files)
{
    return QJsonDocument(QJsonObject{{"id", "owner/model"}, {"sha", revision}, {"author", "owner"},
        {"gated", "auto"}, {"siblings", files}}).toJson(QJsonDocument::Compact);
}

QJsonObject file(const QString &name)
{
    return {{"rfilename", name}, {"size", 33}};
}

void runtime_discovery()
{
    using Requirement = ModelPackageLayout::RuntimeRequirement;
    using gloriosus::repositories::hugging_face::read_card_facts;
    Fixture fixture;
    auto adapter = make_hugging_face_repository({}, fixture.transport());
    fixture.page(R"([{"id":"owner/vision","pipeline_tag":"image-text-to-text"},{"id":"owner/text","pipeline_tag":"text-generation"}])");
    ModelSearchQuery query;
    query.purpose = "local-llama";
    query.discovery_formats = {QStringLiteral("gguf")};
    query.sort = ModelSearchSort::Downloads;
    query.capabilities = {{Operation::Generate, Modality::Image, Modality::Text}};
    const auto page = QCoro::waitFor(adapter->search(query, {}));
    const QUrlQuery sent(fixture.requests.front().url);
    require(page.models.size() == 1 && page.models.front().id.entry == "owner/vision" &&
        page.coverage == RepositoryModelPage::Coverage::RetrievedResults && sent.queryItemValue("apps") == "llama.cpp" &&
        sent.queryItemValue("filter") == "gguf" && sent.queryItemValue("sort") == "downloads" &&
        !sent.hasQueryItem("pipeline_tag") && !sent.hasQueryItem("num_parameters"),
        "Runtime scope, capability refinement or safe query serialization was lost.");

    using gloriosus::repositories::hugging_face::accepts_prefix_response;
    require(accepts_prefix_response(206, "bytes 0-127/4096", {}, 4096, 128, 128, false) &&
        !accepts_prefix_response(200, {}, {}, 4096, 128, 4096, false) &&
        !accepts_prefix_response(206, "bytes 0-127/9999", {}, 4096, 128, 128, false) &&
        !accepts_prefix_response(206, "bytes 0-127/4096", "gzip", 4096, 128, 128, false) &&
        accepts_prefix_response(200, {}, {}, 64, 64, 64, true), "Ignored or invalid byte ranges were accepted.");

    const auto required = read_card_facts(
        "Requires llama.cpp commit abc with repo.patch. Unpatched runtime: unknown projector type: custom_proj", true);
    require(required.requirement == Requirement::Unresolved && required.projector_type == "custom_proj",
        "A mandatory runtime change was missed.");
    require(read_card_facts("The projector is optional.", true).optional_projector &&
        read_card_facts("Optional patch for an older fork.", true).requirement == Requirement::None &&
        read_card_facts("The patch is already integrated.", true).requirement == Requirement::None &&
        read_card_facts("Requires a newer llama.cpp commit.", false).requirement == Requirement::Unresolved &&
        read_card_facts("Requires the latest Transformers release.", false).requirement == Requirement::None &&
        read_card_facts({}, true).requirement == Requirement::Unresolved,
        "Optional, integrated and unresolved runtime changes were conflated.");
}

void captured_manifests()
{
    namespace hf = gloriosus::repositories::hugging_face;
    using Requirement = ModelPackageLayout::RuntimeRequirement;
    const ModelRepositoryId repo{QUuid::createUuid()};
    const RepositoryModelId deepseek{repo, "AtomicChat/DeepSeek-V4.1-Flash-1214-GSQ-RCO-GGUF"};
    const auto revision = QStringLiteral("b2a70d8f89091a067b597504f0c937904c83813a");
    const qint64 shard_sizes[] = {
        5779232, 455086304, 84482513692, 37857465952, 37282531776, 36755743168, 26039645760
    };
    QJsonArray files{QJsonObject{{"rfilename", "DeepSeek-V4.1-Flash-1214-DSpark.gguf"}, {"size", qint64(8506279680)}}};
    for (int i = 0; i < 7; ++i) {
        const auto path = QStringLiteral("IQ2_XXS-Engram-Q3_K/DeepSeek-V4.1-Flash-1214-GSQ-RCO-IQ2_XXS-Engram-Q3_K-%1-of-00007.gguf")
            .arg(i + 1, 5, 10, QLatin1Char('0'));
        files.append(QJsonObject{{"rfilename", path}, {"size", shard_sizes[i]}});
    }
    const auto deepseek_listing = hf::read_details({{"id", deepseek.entry}, {"sha", revision}, {"siblings", files}},
        deepseek, revision);
    const auto &packages = deepseek_listing.details.packages;
    require(packages.size() == 1 && packages.front().layout.files.size() == 7 &&
        deepseek_listing.details.other_format_files.size() == 1, "The DSpark companion became a primary variant.");
    quint64 complete_size = 0;
    for (const auto &part : packages.front().layout.files)
        complete_size += part.bytes.value();
    require(complete_size == 222878765884, "The captured DeepSeek variant lost a required shard.");

    const RepositoryModelId svg{repo, "Xylolabs/Unlimited-SVG-GGUF"};
    const auto svg_revision = QStringLiteral("7ec2f94f86c515b4afdbacbd4b5a5ac4b325ca0c");
    const QJsonArray svg_files{
        QJsonObject{{"rfilename", "Unlimited-SVG-Q5_K_M.gguf"}, {"size", qint64(2219057440)}},
        QJsonObject{{"rfilename", "llama.cpp-unlimited-svg.patch"}, {"size", 14277}},
        QJsonObject{{"rfilename", "mmproj-Unlimited-SVG-BF16.gguf"}, {"size", 867582080}},
        QJsonObject{{"rfilename", "mmproj-Unlimited-SVG-Q8_0.gguf"}, {"size", 501918336}}
    };
    const auto svg_listing = hf::read_details({{"id", svg.entry}, {"sha", svg_revision}, {"siblings", svg_files}},
        svg, svg_revision);
    const auto svg_card = hf::read_card_facts("Requires a patched llama.cpp commit. Unknown projector type: unlimitedsvg",
        svg_listing.runtime_modification_files);
    require(svg_listing.details.packages.size() == 1 && svg_card.requirement == Requirement::Unresolved &&
        svg_card.projector_type == "unlimitedsvg", "The captured SVG projector requirement was lost.");
}

void package_expansion()
{
    Fixture fixture;
    auto adapter = make_hugging_face_repository({}, fixture.transport());
    const RepositoryModelId id{adapter->info().id, "owner/model"};
    const QJsonObject weights{{"rfilename", "vision/Model.Q4_K_M-00001-of-00002.gguf"},
        {"lfs", QJsonObject{{"size", 124}, {"sha256", QString(64, u'1')}}}};
    const QJsonArray original{
        file("vision/Model.Q4_K_M-00002-of-00002.gguf"), weights, file("vision/mmproj-f16.gguf"),
        file("broken/Gap-00001-of-00003.gguf"), file("broken/Gap-00003-of-00003.gguf"),
        file("ambiguous/Single.Q8_0.gguf"), file("ambiguous/mmproj-f16.gguf"),
        file("ambiguous/mmproj-f32.gguf"), file("adapter_model.gguf"), file("projector.gguf"),
        file("MTP/Model-Q5_K.gguf"), file("mtp-Model-Q4_K.gguf"), file("Model-DSpark.gguf"),
        file("unet/diffusion_model.gguf"), file("aux/control-vector.gguf"), file("aux/model-mmproj-external.gguf"),
        file("aux/model.safetensors"), file("aux/vocab.txt"), file("aux/model_index.json")
    };
    fixture.page(listing(old_revision, original));
    const auto details = QCoro::waitFor(adapter->details(id, {}));
    require(details.revision == old_revision && details.model.access == RepositoryModel::Access::Gated &&
        details.packages.size() == 2 && std::ranges::any_of(details.other_format_files, [](const auto &file) {
            return file.relative_path == "Model-DSpark.gguf" && file.format == "auxiliary GGUF";
        }), "Packages were inferred from incomplete or auxiliary files.");
    const auto &single = details.packages.front();
    const auto &shards = details.packages.back();
    require(single.layout.files.size() == 1 && single.layout.quantization == "Q8_0" &&
        shards.layout.files.size() == 3 && shards.layout.quantization == "Q4_K_M" &&
        shards.layout.files[0].relative_path.endsWith("-00001-of-00002.gguf") &&
        shards.layout.files[1].relative_path.endsWith("-00002-of-00002.gguf") &&
        shards.layout.files[2].role == "projector" && shards.id.revision == old_revision &&
        shards.layout.files[0].bytes == 124, "Shard order, projector ambiguity or metadata is incorrect.");

    // A changed main revision cannot silently redirect an earlier package selection.
    fixture.page(listing(new_revision, {file("different.gguf")}));
    const auto current = QCoro::waitFor(adapter->details(id, {}));
    require(current.packages.at(0).id.revision == new_revision, "Opening details reused stale revision metadata.");
    fixture.page(listing(old_revision, original));
    const auto manifest = QCoro::waitFor(adapter->resolveDownload(shards.id, {}));
    require(fixture.requests.back().url.path().endsWith("/revision/" + old_revision) &&
        fixture.requests.back().credential.isEmpty() && manifest.sources.size() == 3 &&
        manifest.sources[0].url.path().contains("/resolve/" + old_revision + '/') &&
        manifest.sources[0].sha256 == QByteArray(32, '\x11'), "Pinned source instructions were not preserved.");
    const auto policy = hugging_face_download_policy("private-token");
    const auto &origin = manifest.sources[0].url;
    for (const auto host : {"us.aws.cdn.hf.co", "us.gcp.cdn.hf.co", "transfer.xethub-eu.hf.co",
             "cas-server.xethub.hf.co", "cas-bridge.xethub.hf.co"}) {
        const auto auth = policy(origin, QUrl(QStringLiteral("https://%1/file").arg(QString::fromLatin1(host))));
        require(auth && auth->isEmpty(), "Storage redirects must be accepted without bearer credentials.");
    }
    require(!policy(origin, QUrl("https://us.aws.cdn.hf.co.example.org/file")) &&
        !policy(origin, QUrl("http://us.aws.cdn.hf.co/file")) &&
        !policy(origin, QUrl("https://us.aws.cdn.hf.co:8443/file")), "Unsafe storage redirect accepted.");
    fixture.page(listing(new_revision, original));
    fails(adapter->resolveDownload(shards.id, {}), "different model or revision");
    fixture.responses.push_back({"secret from upstream", {}, 401});
    fails(adapter->details(id, {}), "denied access");
    fixture.responses.push_back({"secret from upstream", {}, 403});
    fails(adapter->details(id, {}), "denied access");
    fixture.page(listing(old_revision, {file("Model-Q4_K-fast-00001-of-00002.gguf"),
        file("Model-Q4_K-fast-00002-of-00002.gguf"), file("Model-Q4_K-00001-of-00002.gguf"),
        file("Model-Q4_K-00002-of-00002.gguf")}));
    const auto variants = QCoro::waitFor(adapter->details(id, {}));
    require(variants.packages.size() == 2 && variants.packages[0].id != variants.packages[1].id &&
        std::ranges::all_of(variants.packages, [](const auto &variant) {
            return variant.layout.files.size() == 2 && variant.layout.files[0].bytes == 33 &&
                variant.layout.files[1].bytes == 33;
        }), "Similarly named quantizations were merged or shard sizes were lost.");
    fixture.page(listing(old_revision, {file("Model-00001-of-00002.gguf"), file("Model-00001-of-00002.gguf")}));
    fails(adapter->details(id, {}), "invalid or duplicate repository file paths");
    fixture.page(listing(old_revision, {file("../escape.gguf")}));
    fails(adapter->details(id, {}), "invalid or duplicate repository file paths");
}

void cancellation()
{
    std::stop_source stop;
    bool started = false;
    bool saw_stop = false;
    auto adapter = make_hugging_face_repository({}, [&](QUrl, QByteArray, std::stop_token token)
            -> QCoro::Task<MetadataResponse> {
        started = true;
        QTimer timer;
        timer.setSingleShot(true);
        timer.start(10ms);
        QTimer::singleShot(0, [&stop] { stop.request_stop(); });
        co_await qCoro(timer).waitForTimeout();
        saw_stop = token.stop_requested();
        co_return MetadataResponse{"[]", "invalid continuation"};
    });
    fails(adapter->search({}, stop.get_token()), "cancelled");
    require(started && saw_stop, "Cancellation was not propagated to the in-flight transport.");
    started = false;
    fails(adapter->search({}, stop.get_token()), "cancelled");
    require(!started, "A cancelled search dispatched metadata I/O.");
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    try {
        repository_dispatch();
        fit_dispatch();
        discovery_rules();
        claims_and_paging();
        continuation_and_coverage();
        runtime_discovery();
        captured_manifests();
        package_expansion();
        cancellation();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
