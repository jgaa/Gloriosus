#include "hugging_face_repository.h"
#include "hugging_face_metadata.h"

#include <gloriosus/logging.h>

#include <QCoroNetworkReply>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrlQuery>

#include <algorithm>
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
constexpr qsizetype max_prefix = 16 * 1024 * 1024;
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
    LFLOG_TRACE << "Hugging Face metadata HTTP " << response.status
                << ", Qt Network error " << reply->error() << ", bytes=" << response.body.size();
    if (reply->error() != QNetworkReply::NoError && response.status == 200) {
        LFLOG_ERROR << "Hugging Face metadata: incomplete HTTP response, Qt Network error " << reply->error();
        throw std::runtime_error{"Could not retrieve complete Hugging Face metadata."};
    }
    co_return response;
}

QUrl artifact_url(const ModelPackageId &id, const QString &path)
{
    auto url = models_url;
    url.setPath(u'/' + id.model.entry + "/resolve/" + id.revision + u'/' +
        QString::fromLatin1(QUrl::toPercentEncoding(path, "/")), QUrl::StrictMode);
    return url;
}

QCoro::Task<QByteArray> read_prefix(QUrl initial, quint64 size, qsizetype limit,
    IModelRepository::DownloadPolicy policy, std::stop_token stop, bool allow_small_document = false)
{
    if (!size || limit <= 0 || limit > max_prefix)
        co_return QByteArray{};
    const auto length = std::min<quint64>(size, quint64(limit));
    const auto end = QByteArray::number(length - 1);
    QNetworkAccessManager network;
    auto url = initial;
    const QDeadlineTimer deadline_budget(5000);
    for (int hop = 0; hop < 4; ++hop) {
        check_cancelled(stop);
        if (deadline_budget.hasExpired())
            break;
        const auto authorization = policy(initial, url);
        if (!authorization)
            break;

        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
        request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
        request.setRawHeader("Accept-Encoding", "identity");
        request.setRawHeader("Range", "bytes=0-" + end);
        if (!authorization->isEmpty())
            request.setRawHeader("Authorization", *authorization);
        auto *reply = network.get(request);
        reply->setReadBufferSize(32 * 1024);
        QByteArray data;
        const auto status = [reply] {
            return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        };
        const auto accepted = [&] {
            return hf::accepts_prefix_response(status(), reply->rawHeader("Content-Range"),
                reply->rawHeader("Content-Encoding"), size, length,
                reply->header(QNetworkRequest::ContentLengthHeader).toULongLong(), allow_small_document);
        };
        const auto abort = [reply] {
            QMetaObject::invokeMethod(reply, &QNetworkReply::abort, Qt::QueuedConnection);
        };
        const auto headers = QObject::connect(reply, &QNetworkReply::metaDataChanged, reply, [&] {
            if (!accepted() && (status() < 300 || status() >= 400))
                abort();
        });
        const auto drain = [&] {
            if (!accepted() || quint64(data.size()) > length) {
                abort();
                return;
            }
            data += reply->read(qint64(length + 1 - quint64(data.size())));
            if (quint64(data.size()) > length)
                abort();
        };
        const auto reader = QObject::connect(reply, &QNetworkReply::readyRead, reply, drain);
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(&deadline, &QTimer::timeout, reply, &QNetworkReply::abort);
        deadline.start(int(std::max<qint64>(1, deadline_budget.remainingTime())));
        {
            const std::stop_callback cancel{stop, abort};
            co_await reply;
        }
        QObject::disconnect(headers);
        QObject::disconnect(reader);
        if (accepted() && reply->bytesAvailable() && quint64(data.size()) <= length)
            drain();
        check_cancelled(stop);
        const auto next = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        const auto error = reply->error();
        LFLOG_TRACE << "Hugging Face artifact prefix HTTP " << status() << ", Qt Network error "
                    << error << ", received " << data.size() << " of " << length << " bytes";
        const bool ok = accepted() && error == QNetworkReply::NoError && quint64(data.size()) == length;
        reply->deleteLater();
        if (ok)
            co_return data;
        if (next.isEmpty())
            co_return QByteArray{};
        url = url.resolved(next);
    }
    LFLOG_DEBUG << "Hugging Face artifact inspection stopped at redirect policy or hop limit";
    co_return QByteArray{};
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
    if (query.purpose == u"local-llama")
        parameters.addQueryItem("apps", "llama.cpp");
    if (!query.format.isEmpty())
        parameters.addQueryItem("filter", query.format);
    else if (query.discovery_formats.size() == 1)
        parameters.addQueryItem("filter", query.discovery_formats.front());
    if (const auto sort = remote_sort(query.sort); !sort.isEmpty()) {
        parameters.addQueryItem("sort", sort);
        parameters.addQueryItem("direction", "-1");
    }
    if (const auto pipeline = hf::remote_pipeline(query.capabilities); query.purpose.isEmpty() && !pipeline.isEmpty())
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
        : credential_{std::move(credential)}, inspect_documents_{!request}, request_{request ? std::move(request) : get_metadata}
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
            {Filter::Name, Filter::Format},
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
        if (query.purpose == u"local-llama")
            result.coverage = Coverage::RetrievedResults;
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

    QCoro::Task<QByteArray> artifactPrefix(ModelPackageId id, ModelPackageFile file,
        qsizetype limit, std::stop_token cancellation) override
    {
        check_cancelled(cancellation);
        if (!inspect_documents_ || id.model.repository != hugging_face_id || !hf::valid_entry(id.model.entry) ||
            !hf::valid_revision(id.revision) || !hf::valid_artifact_path(file.relative_path) ||
            !file.bytes || *file.bytes < 25 || limit <= 0)
            co_return QByteArray{};
        limit = qsizetype(std::min<quint64>(quint64(limit), *file.bytes - 1));
        const auto key = artifact_url(id, file.relative_path);
        for (const auto &cached : prefixes_)
            if (cached.url == key && cached.size == *file.bytes && cached.data.size() >= limit)
                co_return cached.data.left(limit);
        auto data = co_await read_prefix(key, *file.bytes, limit, downloadPolicy(), cancellation);
        if (!data.isEmpty()) {
            for (const auto &cached : prefixes_)
                if (cached.url == key && cached.size == *file.bytes && cached.data.size() >= data.size())
                    co_return cached.data.left(limit);
            std::erase_if(prefixes_, [&](const auto &cached) {
                return cached.url == key && cached.size == *file.bytes;
            });
            prefixes_.push_front({key, *file.bytes, data});
            if (prefixes_.size() > 8)
                prefixes_.pop_back();
        }
        co_return data;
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
        if (!listing.card_complete && std::ranges::any_of(found->layout.files, [](const auto &file) {
                return file.role == u"projector";
            })) {
            LFLOG_DEBUG << "Hugging Face download manifest requires complete projector dependency evidence";
            throw std::runtime_error{"Could not confirm the package's required projector. Retry metadata inspection."};
        }
        ModelDownloadManifest manifest{std::move(*found), {}};
        for (const auto &file : manifest.package.layout.files) {
            manifest.sources.push_back({artifact_url(id, file.relative_path), listing.digests.value(file.relative_path),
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
        LFLOG_TRACE << "Requesting Hugging Face JSON metadata, listing=" << (url.path() == models_url.path());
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
        hf::CardFacts facts;
        if (listing.card && !listing.details.packages.empty() && inspect_documents_) {
            const auto card_url = artifact_url({id, listing.details.revision, {}}, listing.card->relative_path);
            const auto cached = std::ranges::find(cards_, card_url, &CachedCard::url);
            if (cached != cards_.end()) {
                facts = cached->facts;
            } else {
                auto data = co_await read_prefix(card_url, *listing.card->bytes, 64 * 1024,
                    downloadPolicy(), cancellation, true);
                facts = hf::read_card_facts(data, listing.runtime_modification_files);
                listing.card_complete = quint64(data.size()) == *listing.card->bytes;
                if (listing.card_complete) {
                    cards_.push_front({card_url, facts});
                    if (cards_.size() > 32)
                        cards_.pop_back();
                } else if (facts.requirement == ModelPackageLayout::RuntimeRequirement::None) {
                    facts.requirement = ModelPackageLayout::RuntimeRequirement::Unresolved;
                }
            }
        } else if (listing.runtime_modification_files) {
            facts.requirement = ModelPackageLayout::RuntimeRequirement::Unresolved;
        }
        for (auto &package : listing.details.packages) {
            if (facts.optional_projector && facts.requirement == ModelPackageLayout::RuntimeRequirement::None) {
                std::erase_if(package.layout.files, [](const auto &file) { return file.role == u"projector"; });
                package.layout.runtime_requirement = ModelPackageLayout::RuntimeRequirement::None;
            }
            if (facts.requirement != ModelPackageLayout::RuntimeRequirement::None)
                package.layout.runtime_requirement = facts.requirement;
            package.layout.required_projector_type = facts.projector_type;
        }
        LFLOG_DEBUG << "Hugging Face manifest assessed " << listing.details.packages.size()
                    << " complete variants, card requirement=" << int(facts.requirement)
                    << ", card complete=" << listing.card_complete
                    << ", runtime modification files=" << listing.runtime_modification_files
                    << ", optional projector=" << facts.optional_projector;
        co_return listing;
    }

    struct Prefix {
        QUrl url;
        quint64 size;
        QByteArray data;
    };
    struct CachedCard {
        QUrl url;
        hf::CardFacts facts;
    };
    std::deque<Prefix> prefixes_;
    std::deque<CachedCard> cards_;
    QByteArray credential_;
    bool inspect_documents_;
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
