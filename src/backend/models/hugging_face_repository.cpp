#include "hugging_face_repository.h"
#include "hugging_face_metadata.h"

#include <gloriosus/logging.h>

#include <QCoroNetworkReply>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrlQuery>

#include <chrono>
#include <deque>
#include <stdexcept>
#include <utility>

namespace gloriosus::repositories {
namespace {

using namespace std::chrono_literals;
using Coverage = RepositoryModelPage::Coverage;
using Sort = ModelSearchSort;
using Filter = ModelSearchFilter;
namespace hf = hugging_face;

const ModelRepositoryId hugging_face_id{QUuid{"0f3f0bee-2bf3-4f33-a93f-34cd913d854c"}};
const QUrl models_url{"https://huggingface.co/api/models"};
constexpr int page_size = 24;
constexpr int pages_per_call = 4;
constexpr int pages_per_query = 12;
constexpr int cached_cursors = 12;
constexpr qsizetype max_body = 2 * 1024 * 1024;
constexpr qsizetype max_link = 8192;

void check_cancelled(std::stop_token cancellation)
{
    if (cancellation.stop_requested())
        throw std::runtime_error{"Model repository request cancelled."};
}

bool hugging_face_origin(const QUrl &url)
{
    return url.isValid() && url.scheme() == "https" && url.host() == models_url.host() &&
        url.port(443) == 443 && url.authority(QUrl::FullyEncoded).compare(
            models_url.authority() + (url.port() == 443 ? QStringLiteral(":443") : QString{}),
            Qt::CaseInsensitive) == 0 && !url.hasFragment();
}

QCoro::Task<MetadataResponse> get_metadata(QUrl url, QByteArray credential, std::stop_token cancellation)
{
    check_cancelled(cancellation);
    if (!hugging_face_origin(url) || !(url.path() == models_url.path() ||
            url.path().startsWith(models_url.path() + u'/')))
        throw std::invalid_argument{"Invalid Hugging Face metadata destination."};

    QNetworkAccessManager network;
    QNetworkRequest request{url};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setRawHeader("Accept", "application/json");
    if (!credential.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + credential);

    auto *reply = network.get(request);
    reply->setReadBufferSize(64 * 1024);
    MetadataResponse response;
    bool too_large = false;
    const auto drain = [&] {
        if (too_large)
            return;
        response.body += reply->read(max_body + 1 - response.body.size());
        too_large = response.body.size() > max_body;
        if (too_large)
            QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    };
    const auto read_connection = QObject::connect(reply, &QNetworkReply::readyRead, reply, drain);
    QTimer deadline;
    deadline.setSingleShot(true);
    bool expired = false;
    QObject::connect(&deadline, &QTimer::timeout, reply, [&] {
        expired = true;
        reply->abort();
    });
    deadline.start(5s);
    const std::stop_callback cancel{cancellation, [reply] {
        QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
    }};
    co_await reply;
    if (reply->isReadable())
        drain();
    QObject::disconnect(read_connection);
    check_cancelled(cancellation);
    if (expired)
        throw std::runtime_error{"Hugging Face metadata request timed out."};
    if (too_large)
        throw std::runtime_error{"Hugging Face metadata exceeds the response limit."};

    response.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    response.link = reply->rawHeader("Link");
    if (reply->error() != QNetworkReply::NoError && response.status == 200) {
        LFLOG_ERROR << "Hugging Face metadata: incomplete HTTP response, Qt Network error " << reply->error();
        throw std::runtime_error{"Could not retrieve complete Hugging Face metadata."};
    }
    co_return response;
}

QString remote_sort(Sort sort)
{
    switch (sort) {
    case Sort::Relevance: return {}; // Use the repository's default search ranking.
    case Sort::Created: return QStringLiteral("createdAt");
    case Sort::Updated: return QStringLiteral("lastModified");
    case Sort::Trending: return QStringLiteral("trendingScore");
    case Sort::Downloads: return QStringLiteral("downloads");
    case Sort::Likes: return QStringLiteral("likes");
    case Sort::Released: return {}; // No repository release-date sort.
    }
    throw std::invalid_argument{"Unsupported Hugging Face sort order."};
}

QUrl search_url(const ModelSearchQuery &query)
{
    QUrl url = models_url;
    QUrlQuery parameters;
    parameters.addQueryItem("limit", QString::number(page_size));
    if (!query.text.isEmpty()) {
        // Form-style query parsers decode a literal plus as a space.
        parameters.addQueryItem("search", QString::fromLatin1(QUrl::toPercentEncoding(query.text)));
    }
    if (!query.format.isEmpty())
        parameters.addQueryItem("filter", query.format);
    if (const auto sort = remote_sort(query.sort); !sort.isEmpty()) {
        parameters.addQueryItem("sort", sort);
        parameters.addQueryItem("direction", "-1");
    }
    if (const auto pipeline = hf::remote_pipeline(query.capabilities); !pipeline.isEmpty())
        parameters.addQueryItem("pipeline_tag", pipeline);
    for (const auto field : {"author", "cardData", "config", "createdAt", "lastModified", "likes",
            "downloads", "downloadsAllTime", "gated", "private", "pipeline_tag", "tags",
            "gguf", "safetensors", "trendingScore"})
        parameters.addQueryItem("expand", QString::fromLatin1(field));
    url.setQuery(parameters);
    return url;
}

QUrl continuation(const QUrl &original, const QByteArray &header)
{
    if (header.isEmpty())
        return {};
    if (header.size() > max_link)
        throw std::runtime_error{"Hugging Face continuation exceeds the size limit."};

    static const QRegularExpression link{
        QStringLiteral("<([^<>]+)>[ \\t]*;[ \\t]*rel[ \\t]*=[ \\t]*(?:\"next\"|next)(?=[ \\t,;]|$)"),
        QRegularExpression::CaseInsensitiveOption};
    auto links = link.globalMatch(QString::fromLatin1(header));
    if (!links.hasNext()) {
        if (header.toLower().contains("next"))
            throw std::runtime_error{"Hugging Face returned a malformed search continuation."};
        return {};
    }
    const auto url = original.resolved(QUrl(links.next().captured(1), QUrl::StrictMode));
    if (links.hasNext() || !hugging_face_origin(url) || url.path(QUrl::FullyEncoded) != original.path())
        throw std::runtime_error{"Hugging Face returned an invalid search continuation."};
    QUrlQuery parameters(url);
    const auto tokens = parameters.allQueryItemValues(QStringLiteral("cursor"), QUrl::FullyDecoded);
    // Compare the entire original query as a multiset and accept only one additional cursor.
    parameters.removeAllQueryItems("cursor");
    auto actual = parameters.queryItems(QUrl::FullyDecoded);
    auto expected = QUrlQuery(original).queryItems(QUrl::FullyDecoded);
    std::ranges::sort(actual);
    std::ranges::sort(expected);
    if (tokens.size() != 1 || tokens.front().isEmpty() || actual != expected)
        throw std::runtime_error{"Hugging Face continuation changed the search parameters."};
    // Send only the original request parameters plus the validated cursor.
    auto next = original;
    QUrlQuery next_parameters(original);
    next_parameters.addQueryItem("cursor", QString::fromLatin1(QUrl::toPercentEncoding(tokens.front())));
    next.setQuery(next_parameters);
    return next;
}

class HuggingFaceRepository final : public IModelRepository {
public:
    HuggingFaceRepository(QByteArray credential, MetadataRequest request)
        : credential_{std::move(credential)}, request_{request ? std::move(request) : get_metadata}
    {
        if (credential_.size() > 4096 || std::ranges::any_of(credential_, [](unsigned char ch) {
                return ch <= 32 || ch >= 127;
            }))
            throw std::invalid_argument{"Invalid Hugging Face credential."};
    }

    ModelRepositoryInfo info() const override
    {
        return {
            hugging_face_id, "Hugging Face",
            {Sort::Relevance, Sort::Released, Sort::Created, Sort::Updated, Sort::Trending, Sort::Downloads, Sort::Likes},
            {Filter::Name, Filter::Format, Filter::Operation, Filter::Modality},
            {Filter::Operation, Filter::Modality, Filter::Feature, Filter::Architecture, Filter::Alignment, Filter::Downloads},
            {"gguf", "safetensors", "onnx", "tflite"},
            {Sort::Released},
            {{Sort::Downloads, QCoreApplication::translate("HuggingFaceRepository", "Downloads in the past 30 days")}},
            "huggingface.co"
        };
    }

    QCoro::Task<RepositoryModelPage> search(ModelSearchQuery query, std::stop_token cancellation) override
    {
        check_cancelled(cancellation);
        const auto token = std::exchange(query.cursor, {});
        query.text = query.text.trimmed();
        query.format = query.format.trimmed().toLower();
        if (query.text.size() > 256 || query.capabilities.size() > 32 ||
            (!query.format.isEmpty() && !info().formats.contains(query.format)))
            throw std::invalid_argument{"Invalid Hugging Face search parameters."};

        const auto initial = search_url(query);
        Cursor state{.query = query, .url = initial};
        if (!token.isEmpty()) {
            const auto saved = std::ranges::find(cursors_, token, &SavedCursor::token);
            if (saved == cursors_.end() || saved->state.query != query)
                throw std::invalid_argument{"Invalid or expired Hugging Face search cursor."};
            state = saved->state;
        }
        RepositoryModelPage result;
        const bool local_sort = query.sort == Sort::Released;
        const int request_limit = local_sort ? pages_per_query : pages_per_call;
        for (int requests = 0; requests < request_limit && !state.url.isEmpty(); ++requests) {
            check_cancelled(cancellation);
            if (++state.pages > pages_per_query)
                break;
            auto [json, header] = co_await request_json(state.url, cancellation);
            const auto rows = json.array();
            if (!json.isArray() || rows.size() > page_size)
                throw std::runtime_error{"Hugging Face returned an invalid search page."};
            for (const auto row : rows) {
                auto model = hf::read_model(row.toObject(), hugging_face_id);
                if (model.id.repository.isValid() && hf::matches(model, query) && !state.entries.contains(model.id.entry)) {
                    state.entries.insert(model.id.entry);
                    result.models.push_back(std::move(model));
                }
            }
            state.url = continuation(initial, header);
            if (!state.url.isEmpty()) {
                const auto key = state.url.toEncoded();
                if (state.visited.contains(key))
                    throw std::runtime_error{"Hugging Face repeated a search continuation."};
                state.visited.insert(key);
            }
            if (!local_sort && result.models.size() >= page_size)
                break;
        }
        check_cancelled(cancellation);
        if (local_sort) {
            std::ranges::stable_sort(result.models, std::greater{}, &RepositoryModel::released);
            result.coverage = Coverage::RetrievedResults;
        } else if (!state.url.isEmpty()) {
            if (state.pages >= pages_per_query) {
                result.coverage = Coverage::RetrievedResults;
            } else {
                if (result.models.size() < page_size)
                    result.coverage = Coverage::RetrievedResults;
                result.next_cursor = QUuid::createUuid().toString(QUuid::WithoutBraces);
                cursors_.push_back({result.next_cursor, std::move(state)});
                if (cursors_.size() > cached_cursors)
                    cursors_.pop_front();
            }
        }
        LFLOG_DEBUG << "Hugging Face search returned " << result.models.size() << " matching entries";
        co_return result;
    }

    QCoro::Task<RepositoryModelDetails> details(RepositoryModelId id, std::stop_token cancellation) override
    {
        auto listing = co_await read_listing(std::move(id), {}, cancellation);
        co_return std::move(listing.details);
    }

    DownloadPolicy downloadPolicy() const override
    {
        return hugging_face_download_policy(credential_);
    }

    QCoro::Task<ModelDownloadManifest> resolveDownload(ModelPackageId id, std::stop_token cancellation) override
    {
        if (!hf::valid_revision(id.revision)) {
            LFLOG_ERROR << "A Hugging Face package needs an immutable revision.";
            throw std::invalid_argument{"A Hugging Face package needs an immutable revision."};
        }
        auto listing = co_await read_listing(id.model, id.revision, cancellation);
        const auto found = std::ranges::find(listing.details.packages, id, &ModelPackage::id);
        if (found == listing.details.packages.end()) {
            LFLOG_ERROR << "Hugging Face package is unavailable at the requested revision.";
            throw std::invalid_argument{"Hugging Face package is unavailable at the requested revision."};
        }
        ModelDownloadManifest manifest{std::move(*found), {}};
        for (const auto &file : manifest.package.layout.files) {
            auto url = models_url;
            const auto path = QString::fromLatin1(QUrl::toPercentEncoding(file.relative_path, "/"));
            url.setPath(u'/' + id.model.entry + "/resolve/" + id.revision + u'/' + path, QUrl::StrictMode);
            manifest.sources.push_back({std::move(url), listing.digests.value(file.relative_path),
                listing.git_blob_ids.value(file.relative_path)});
        }
        check_cancelled(cancellation);
        co_return manifest;
    }

private:
    struct Cursor {
        ModelSearchQuery query;
        QUrl url;
        int pages = 0;
        QSet<QString> entries;
        QSet<QByteArray> visited;
    };
    struct SavedCursor {
        QString token;
        Cursor state;
    };

    QCoro::Task<std::pair<QJsonDocument, QByteArray>> request_json(QUrl url, std::stop_token cancellation)
    {
        check_cancelled(cancellation);
        LFLOG_TRACE << "Requesting Hugging Face metadata url=" << url.toEncoded().toStdString();
        auto response = co_await request_(std::move(url), credential_, cancellation);
        check_cancelled(cancellation);
        if (response.status != 200) {
            LFLOG_ERROR << "Hugging Face metadata: expected HTTP 200, observed " << response.status;
            if (response.status == 401 || response.status == 403)
                throw std::runtime_error{"Hugging Face denied access. Check the repository credential and model access."};
            if (response.status == 404)
                throw std::runtime_error{"Hugging Face model or revision is unavailable."};
            if (response.status == 429)
                throw std::runtime_error{"Hugging Face metadata rate limit reached."};
            throw std::runtime_error{"Could not retrieve Hugging Face metadata."};
        }
        if (response.body.size() > max_body)
            throw std::runtime_error{"Hugging Face metadata exceeds the response limit."};
        QJsonParseError error;
        auto document = QJsonDocument::fromJson(response.body, &error);
        if (error.error != QJsonParseError::NoError) {
            LFLOG_ERROR << "Hugging Face metadata: Qt JSON error " << error.error;
            throw std::runtime_error{"Hugging Face returned invalid JSON metadata."};
        }
        co_return std::pair{std::move(document), std::move(response.link)};
    }

    QCoro::Task<hf::ListingDetails> read_listing(RepositoryModelId id, QString revision,
        std::stop_token cancellation)
    {
        if (id.repository != hugging_face_id || !hf::valid_entry(id.entry))
            throw std::invalid_argument{"Invalid Hugging Face model ID."};
        auto url = models_url;
        url.setPath(url.path() + u'/' + id.entry + (revision.isEmpty() ? QString{} : "/revision/" + revision));
        url.setQuery(QStringLiteral("blobs=true"));
        auto response = co_await request_json(std::move(url), cancellation);
        if (!response.first.isObject())
            throw std::runtime_error{"Hugging Face returned invalid model metadata."};
        auto listing = hf::read_details(response.first.object(), id, revision);
        check_cancelled(cancellation);
        co_return listing;
    }

    QByteArray credential_;
    MetadataRequest request_;
    std::deque<SavedCursor> cursors_;
};

} // namespace

IModelRepository::DownloadPolicy hugging_face_download_policy(QByteArray credential)
{
    return [credential = std::move(credential)](const QUrl &initial, const QUrl &target)
        -> std::optional<QByteArray> {
        if (!hugging_face_origin(initial) || !initial.path().contains(u"/resolve/"))
            return std::nullopt;
        if (hugging_face_origin(target)) {
            if (target.path().startsWith(u"/api/resolve-cache/models/"))
                return QByteArray{};
            if (target.path().contains(u"/resolve/"))
                return credential.isEmpty() ? QByteArray{} : "Bearer " + credential;
        }
        const auto host = target.host();
        if (target.isValid() && target.scheme() == u"https" && target.port(443) == 443 &&
            target.userInfo().isEmpty() && !target.hasFragment() &&
            (host == u"us.aws.cdn.hf.co" || host == u"us.gcp.cdn.hf.co" ||
                host == u"transfer.xethub.hf.co" || host == u"transfer.xethub-eu.hf.co" ||
                host == u"cas-server.xethub.hf.co" || host == u"cas-server.xethub-eu.hf.co" ||
                host == u"cas-bridge.xethub.hf.co" || host == u"cas-bridge.xethub-eu.hf.co" ||
                host == u"cdn-lfs.huggingface.co" ||
                host == u"cdn-lfs.hf.co" || (host.startsWith(u"cdn-lfs-") && host.endsWith(u".hf.co"))))
            return QByteArray{};
        return std::nullopt;
    };
}

std::unique_ptr<IModelRepository> make_hugging_face_repository(QByteArray credential, MetadataRequest request)
{
    return std::make_unique<HuggingFaceRepository>(std::move(credential), std::move(request));
}

} // namespace gloriosus::repositories
