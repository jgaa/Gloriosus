#include "modelhubmodel.h"
#include "statusmessages.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/logging.h>

#include <QJsonArray>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QRegularExpression>
#include <QTextDocument>
#include <cmath>
#include <stdexcept>
#include <QLocale>
#include <limits>
#include <utility>

namespace gloriosus {
namespace {

using Tr = ModelHubModel;
using Sort = ModelSearchSort;
using Filter = ModelSearchFilter;
using State = ModelDownloadStatus::State;
using Status = StatusMessages::Type;

constexpr int size_check_batch = 4;

QString key(const QUuid &id) { return id.toString(QUuid::WithoutBraces); }

QString sort_name(Sort sort)
{
    switch (sort) {
    case Sort::Relevance: return Tr::tr("Relevance");
    case Sort::Released: return Tr::tr("Model release date");
    case Sort::Created: return Tr::tr("Repository creation date");
    case Sort::Updated: return Tr::tr("Last repository update");
    case Sort::Trending: return Tr::tr("Trending");
    case Sort::Downloads: return Tr::tr("Downloads");
    case Sort::Likes: return Tr::tr("Likes");
    }
    return {};
}

QString evidence(ModelClaimSource source)
{
    switch (source) {
    case ModelClaimSource::NameHeuristic: return Tr::tr("inferred from the name");
    case ModelClaimSource::ModelCard: return Tr::tr("publisher model card");
    case ModelClaimSource::RepositoryMetadata: return Tr::tr("repository metadata");
    case ModelClaimSource::FileMetadata: return Tr::tr("file metadata");
    case ModelClaimSource::Unknown: return Tr::tr("source unknown");
    }
    return {};
}

QString operation_name(Operation op)
{
    switch (op) {
    case Operation::Generate: return Tr::tr("Generate");
    case Operation::Analyze: return Tr::tr("Analyze");
    case Operation::Transcribe: return Tr::tr("Transcribe");
    case Operation::Translate: return Tr::tr("Translate");
    case Operation::Edit: return Tr::tr("Edit");
    case Operation::Embed: return Tr::tr("Embed");
    case Operation::Rerank: return Tr::tr("Rerank");
    case Operation::Classify: return Tr::tr("Classify");
    }
    return {};
}

QString modality_name(Modality modality)
{
    switch (modality) {
    case Modality::Text: return Tr::tr("Text");
    case Modality::Image: return Tr::tr("Image");
    case Modality::Audio: return Tr::tr("Audio");
    case Modality::Video: return Tr::tr("Video");
    case Modality::Document: return Tr::tr("Document");
    case Modality::Vector: return Tr::tr("Vector");
    }
    return {};
}

using Feature = OperationDescriptor::Feature;

QString feature_name(Feature feature)
{
    switch (feature) {
    case Feature::ToolCalling: return Tr::tr("Tool calling");
    case Feature::Reasoning: return Tr::tr("Reasoning");
    case Feature::StructuredOutput: return Tr::tr("Structured output");
    case Feature::StreamingOutput: return Tr::tr("Streaming output");
    case Feature::StreamingInput: return Tr::tr("Streaming input");
    case Feature::BidirectionalStreaming: return Tr::tr("Bidirectional streaming");
    case Feature::PromptCaching: return Tr::tr("Prompt caching");
    case Feature::WordTimestamps: return Tr::tr("Word timestamps");
    case Feature::SpeakerDiarization: return Tr::tr("Speaker diarization");
    }
    return {};
}

QString state_name(State state)
{
    switch (state) {
    case State::Queued: return Tr::tr("Queued");
    case State::Downloading: return Tr::tr("Downloading");
    case State::Paused: return Tr::tr("Paused");
    case State::Verifying: return Tr::tr("Verifying");
    case State::Installing: return Tr::tr("Installing");
    case State::Installed: return Tr::tr("Installed");
    case State::Failed: return Tr::tr("Failed");
    case State::Cancelled: return Tr::tr("Cancelled");
    }
    return {};
}

QVariantMap transferSummary(const ModelDownloadStatus &job)
{
    const auto state = job.state;
    const auto tone = state == State::Failed ? int(Status::Error)
        : state == State::Installed ? int(Status::Success)
        : state == State::Paused ? int(Status::Yellow)
        : state == State::Cancelled ? -1 : int(Status::Progress);
    QVariantMap summary{{"tone", tone}, {"state", state_name(state)}, {"transferring", state == State::Downloading}};
    if (job.bytes_total && *job.bytes_total)
        summary.insert("progress", std::min(1.0, double(job.bytes_received) / double(*job.bytes_total)));
    return summary;
}

QString bytes(quint64 size)
{
    return QLocale().formattedDataSize(qint64(std::min(size, quint64(std::numeric_limits<qint64>::max()))));
}

QString size_text(std::optional<quint64> size)
{
    return size ? bytes(*size) : Tr::tr("Size unknown");
}

std::optional<quint64> total(const ModelPackageLayout &layout)
{
    quint64 size = 0;
    for (const auto &file : layout.files) {
        if (!file.bytes || *file.bytes > std::numeric_limits<quint64>::max() - size)
            return {};
        size += *file.bytes;
    }
    return layout.files.empty() ? std::nullopt : std::optional{size};
}

QVariantList files(const ModelPackageLayout &layout)
{
    QVariantList list;
    for (const auto &file : layout.files)
        list.push_back(QVariantMap{{"name", file.relative_path}, {"size", size_text(file.bytes)}, {"role", file.role}});
    return list;
}

QString plain(const QString &description)
{
    if (description.isEmpty())
        return {};
    QTextDocument document;
    document.setMarkdown(description, QTextDocument::MarkdownFeatures{QTextDocument::MarkdownDialectGitHub} | QTextDocument::MarkdownNoHTML);
    return document.toPlainText().trimmed();
}

QStringList metrics(const RepositoryModel &model)
{
    const QLocale locale;
    QStringList list;
    if (model.downloads) {
        const auto &count = *model.downloads;
        const auto number = locale.toString(count.count);
        list << (count.lifetime ? Tr::tr("%1 lifetime downloads").arg(number)
            : count.rolling_days ? Tr::tr("%1 downloads in the past %2 days").arg(number).arg(*count.rolling_days)
            : Tr::tr("%1 downloads").arg(number));
    }
    if (model.lifetime_downloads && (!model.downloads || !model.downloads->lifetime))
        list << Tr::tr("%1 lifetime downloads").arg(locale.toString(*model.lifetime_downloads));
    if (model.likes)
        list << Tr::tr("%1 likes").arg(locale.toString(*model.likes));
    if (model.trending_score)
        list << Tr::tr("Trending score %1").arg(locale.toString(*model.trending_score));
    return list;
}

QStringList claims(const RepositoryModel &model)
{
    QStringList list;
    if (model.architecture != ModelArchitecture::Unknown)
        list << Tr::tr("%1 (%2)")
            .arg(model.architecture == ModelArchitecture::MixtureOfExperts ? Tr::tr("Mixture of experts") : Tr::tr("Dense"),
                 evidence(model.architecture_source));
    for (const auto &[label, claim] : {std::pair{Tr::tr("Uncensored"), model.uncensored},
                                      std::pair{Tr::tr("Abliterated"), model.abliterated}}) {
        if (claim.support != Support::Unknown)
            list << Tr::tr("%1 — %2 (%3)").arg(label, claim.support == Support::Supported ? Tr::tr("yes") : Tr::tr("no"),
                evidence(claim.source));
    }
    for (const auto &op : model.advertised_operations) {
        QStringList outputs;
        for (const auto &combination : op.combinations) {
            QStringList inputs;
            for (const auto input : combination.requiredInput)
                inputs << modality_name(input);
            for (const auto input : combination.optionalInput)
                inputs << Tr::tr("%1 (optional)").arg(modality_name(input));
            if (!inputs.isEmpty())
                list << Tr::tr("%1 input · %2").arg(operation_name(op.operation), inputs.join(Tr::tr(", ")));
        }
        for (const auto &combination : op.combinations)
            for (const auto modality : combination.output)
                outputs.append(modality_name(modality));
        outputs.removeDuplicates();
        const auto name = outputs.isEmpty() ? operation_name(op.operation)
            : Tr::tr("%1 · %2 output").arg(operation_name(op.operation), outputs.join(Tr::tr(", ")));
        list << Tr::tr("%1 (%2)").arg(name, evidence(model.advertised_operation_source));
        for (const auto &feature : op.features) {
            if (feature.support == Support::Supported)
                list << Tr::tr("%1 (%2)").arg(feature_name(feature.feature), evidence(model.advertised_feature_source));
        }
    }
    const QLocale locale;
    for (const auto &[label, date] : {std::pair{Tr::tr("Released"), model.released},
            std::pair{Tr::tr("Repository created"), model.created}, std::pair{Tr::tr("Updated"), model.updated}}) {
        if (date && date->isValid())
            list << Tr::tr("%1 %2").arg(label, locale.toString(date->date(), QLocale::ShortFormat));
    }

    if (model.access == RepositoryModel::Access::Gated)
        list << Tr::tr("Gated repository");
    if (model.access == RepositoryModel::Access::Private)
        list << Tr::tr("Private repository");
    return list;
}

QString fit_status(ModelFitStatus status)
{
    switch (status) {
    case ModelFitStatus::Unknown: return Tr::tr("Unknown");
    case ModelFitStatus::Fits: return Tr::tr("Fits");
    case ModelFitStatus::Tight: return Tr::tr("Tight");
    case ModelFitStatus::Exceeds: return Tr::tr("Exceeds budget");
    case ModelFitStatus::Unavailable: return Tr::tr("Unavailable");
    }
    return {};
}

bool feasible(const ModelMemoryFit &fit)
{
    return fit.status == ModelFitStatus::Fits || fit.status == ModelFitStatus::Tight;
}

int placement(const ModelFitEstimate &fit)
{
    if (fit.out_of_scope || fit.compatibility == Support::Unsupported)
        return 0;
    if (fit.compatibility == Support::Supported) {
        if (feasible(fit.vram) && fit.gpu_host_ram && feasible(*fit.gpu_host_ram) &&
                (!fit.gpu_shared_memory || feasible(*fit.gpu_shared_memory)))
            return 4;
        if (fit.hybrid && feasible(fit.hybrid->ram) && feasible(fit.hybrid->vram) &&
                (!fit.hybrid->shared_memory || feasible(*fit.hybrid->shared_memory)))
            return 3;
        if (feasible(fit.ram))
            return 2;
    }
    return 1;
}

QString install_risk(const ModelFitEstimate &fit)
{
    const auto rank = placement(fit);
    if (rank == 1)
        return Tr::tr("The package has unknown compatibility or memory requirements. It may fail to load.");
    const auto tight = [](const std::optional<ModelMemoryFit> &value) {
        return value && value->status == ModelFitStatus::Tight;
    };
    if ((rank == 2 && fit.ram.status == ModelFitStatus::Tight) ||
        (rank == 3 && (tight(fit.hybrid->ram) || tight(fit.hybrid->vram) || tight(fit.hybrid->shared_memory))) ||
        (rank == 4 && (tight(fit.vram) || tight(fit.gpu_host_ram) || tight(fit.gpu_shared_memory))))
        return Tr::tr("This placement is close to its memory budget. The model may fail to load.");
    return {};
}

QString plan(const ModelFitEstimate &fit)
{
    switch (placement(fit)) {
    case 4: return Tr::tr("Full GPU");
    case 3: return Tr::tr("Hybrid CPU and GPU");
    case 2: return Tr::tr("CPU");
    case 0: return fit.compatibility == Support::Unsupported ? Tr::tr("Incompatible with this runtime")
                                                            : Tr::tr("No placement fits");
    default:
        if (fit.ram.status == ModelFitStatus::Exceeds)
            return Tr::tr("Estimated CPU demand exceeds budget");
        return Tr::tr("Fit unknown");
    }
}

QString memory(const ModelMemoryFit &fit)
{
    auto text = fit_status(fit.status);
    if (fit.required_bytes)
        text += Tr::tr(" · %1 estimated").arg(bytes(*fit.required_bytes));
    else if (fit.known_bytes)
        text += Tr::tr(" · %1 known subtotal").arg(bytes(*fit.known_bytes));
    if (fit.budget_bytes)
        text += Tr::tr(" · %1 budget").arg(bytes(*fit.budget_bytes));
    return text;
}

QVariantMap memory_row(const QString &label, const ModelMemoryFit &fit, bool gpu = false)
{
    const int tone = fit.status == ModelFitStatus::Fits ? int(Status::Success)
        : fit.status == ModelFitStatus::Tight ? int(Status::Yellow)
        : fit.status == ModelFitStatus::Exceeds ? int(Status::Error) : -1;
    return {{"label", label}, {"text", memory(fit)}, {"tone", tone}, {"icon", gpu ? "vram" : "ram"}};
}

QVariantMap fit_details(const ModelFitEstimate &fit, const ModelFitRuntime *runtime)
{
    QVariantList rows;
    rows << memory_row(Tr::tr("CPU plan RAM"), fit.ram);
    if (fit.vram.status != ModelFitStatus::Unavailable && fit.device != u"cpu" &&
        (!fit.device.isEmpty() || fit.vram.budget_bytes || fit.hybrid || fit.gpu_host_ram))
        rows << memory_row(Tr::tr("Full GPU plan VRAM"), fit.vram, true);
    if (fit.gpu_host_ram)
        rows << memory_row(Tr::tr("Full GPU plan host RAM"), *fit.gpu_host_ram);
    if (fit.gpu_shared_memory)
        rows << memory_row(Tr::tr("Full GPU plan combined shared memory"), *fit.gpu_shared_memory);

    QStringList hybrid;
    if (fit.hybrid) {
        rows << memory_row(Tr::tr("Hybrid plan RAM"), fit.hybrid->ram)
             << memory_row(Tr::tr("Hybrid plan VRAM"), fit.hybrid->vram, true);
        if (fit.hybrid->shared_memory)
            rows << memory_row(Tr::tr("Hybrid plan combined shared memory"), *fit.hybrid->shared_memory);
        if (fit.hybrid->gpu_layers)
            hybrid << Tr::tr("%1 GPU layers").arg(*fit.hybrid->gpu_layers);
        if (fit.hybrid->cpu_experts)
            hybrid << Tr::tr("Experts in host RAM");
        if (hybrid.isEmpty() && !fit.hybrid->strategy.isEmpty())
            hybrid << fit.hybrid->strategy;
    }

    QStringList workload;
    const auto effective = fit.workload.toVariantMap();
    for (auto it = effective.cbegin(); it != effective.cend(); ++it) {
        auto label = it.key() == u"assumed_context" ? Tr::tr("Assumed context") : it.key();
        if (runtime) {
            const auto param = std::ranges::find(runtime->workload_parameters, it.key(), &ParameterDescriptor::key);
            if (param != runtime->workload_parameters.end())
                label = param->label;
        }
        workload << Tr::tr("%1: %2").arg(label, it.value().toString());
    }
    QString confidence = Tr::tr("Detailed estimate from inspected metadata and stable device budgets. A tight plan is close to its budget.");
    if (fit.compatibility == Support::Unsupported)
        confidence = Tr::tr("The runtime reports that it cannot use this package.");
    else if (fit.out_of_scope)
        confidence = Tr::tr("The estimated demand or a conservative lower bound exceeds the available budgets.");
    else if (fit.ram.status == ModelFitStatus::Unavailable && fit.vram.status == ModelFitStatus::Unavailable)
        confidence = Tr::tr("This runtime or device is unavailable for assessment.");
    else if (placement(fit) == 1) {
        if (!fit.memory_reason.isEmpty())
            confidence = fit.memory_reason;
        else if (feasible(fit.ram))
            confidence = Tr::tr("The estimated CPU memory fits the budget. Runtime compatibility is still unconfirmed.");
        else
            confidence = Tr::tr("Available metadata or device information is insufficient to confirm a placement.");
    }

    QString device = fit.device;
    if (runtime) {
        const auto match = std::ranges::find(runtime->devices, fit.device, &ModelFitRuntime::Device::key);
        if (match != runtime->devices.end())
            device = match->name;
    }
    if (fit.compatibility_verified && fit.compatibility == Support::Supported)
        confidence = Tr::tr("Compatibility verified for this runtime build and purpose.") + u' ' + confidence;
    if (!fit.compatibility_reason.isEmpty())
        confidence = fit.compatibility_reason + u' ' + confidence;
    return {{"plan", plan(fit)}, {"memory", rows}, {"hybrid", hybrid.join(Tr::tr(" · "))}, {"device", device},
        {"workload", workload.join(Tr::tr(" · "))}, {"confidence", confidence}};
}

QString origin_name(InstalledModelPackage::Origin origin)
{
    switch (origin) {
    case InstalledModelPackage::Origin::ExternalFile: return Tr::tr("External file");
    case InstalledModelPackage::Origin::RegisteredDirectory: return Tr::tr("Registered directory");
    case InstalledModelPackage::Origin::ManagedDownload: return Tr::tr("Managed download");
    }
    return {};
}

bool stoppable(State state)
{
    return state == State::Queued || state == State::Downloading || state == State::Verifying;
}

} // namespace

ModelHubModel::ModelHubModel(IModelHub &hub, IEventSource &events, Launcher launcher)
    : launcher_{launcher ? std::move(launcher) : Launcher{QDesktopServices::openUrl}}, hub_{hub}
{
    snapshot_timer_.setSingleShot(true);
    snapshot_timer_.setInterval(100);
    connect(&snapshot_timer_, &QTimer::timeout, this, [this] {
        if (active_ && !snapshot_busy_)
            track(refreshSnapshots());
    });
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        const auto *installed = std::get_if<BackendEvent::InstalledPackagesChanged>(&event.payload);
        if (installed && tab_ == Installed && key(installed->package.value) == selectedKey())
            installed_fit_dirty_ = true;
        invalidateSnapshots(installed != nullptr,
                            std::holds_alternative<BackendEvent::ModelDownloadChanged>(event.payload));
    });
}

ModelHubModel::~ModelHubModel()
{
    if (!tasks_.empty())
        QCoro::waitFor(shutdown());
}

QCoro::Task<void> ModelHubModel::shutdown()
{
    LFLOG_DEBUG << "Model Hub shutdown";
    closing_ = true;
    setActive(false);
    for (auto &task : tasks_)
        co_await task;
    tasks_.clear();
}

void ModelHubModel::track(QCoro::Task<void> task)
{
    tasks_.remove_if([](const auto &previous) { return previous.isReady(); });
    tasks_.push_back(std::move(task));
}

void ModelHubModel::setActive(bool active)
{
    LFLOG_DEBUG << "Model Hub setActive " << active;
    if (active == active_ || (active && closing_))
        return;
    active_ = active;
    if (!active_) {
        resetPreviews(false);
        search_stop_.request_stop();
        detail_stop_.request_stop();
        fit_stop_.request_stop();
        search_busy_ = detail_busy_ = fit_busy_ = false;
        snapshot_timer_.stop();
        return;
    }
    pump();
    invalidateSnapshots(true, true);
    if (!repositories_loaded_)
        track(loadRepositories());
    else if (tab_ == Discover && results_.empty() && cursor_.isEmpty() && !repository_.isEmpty() && !purpose_.isEmpty())
        track(fetchSearch(currentRepository()->id, query_, (search_stop_ = std::stop_source{}).get_token()));
    if (!runtimes_loaded_)
        track(loadRuntimes());
    if (!selectedKey().isEmpty()) {
        if (tab_ == Discover && !details_)
            refreshSelection();
        else if (tab_ == Installed && !fit_complete_)
            startFit();
    }
}

QCoro::Task<void> ModelHubModel::loadRepositories()
{
    LFLOG_DEBUG << "Model Hub loadRepositories";
    repositories_loaded_ = true;
    try {
        repositories_ = co_await hub_.repositories();
        if (!closing_) {
            emit repositoriesChanged();
            if (!repositories_.empty())
                setRepository(key(repositories_.front().id.value));
        }
    } catch (const std::exception &) {
        repositories_loaded_ = false;
        setError(tr("Could not retrieve model repositories."));
    }
}

QCoro::Task<void> ModelHubModel::loadRuntimes()
{
    LFLOG_DEBUG << "Model Hub loadRuntimes";
    runtimes_loaded_ = true;
    try {
        runtimes_ = co_await hub_.fitRuntimes();
        if (!closing_) {
            emit runtimesChanged();
            const auto choices = purposes();
            if (!choices.isEmpty())
                setPurpose(choices.front().toMap().value("value").toString());
            else if (!runtimes_.empty())
                setRuntime(runtimes_.front().key);
            emit searchChanged();
        }
    } catch (const std::exception &) {
        runtimes_loaded_ = false;
        setError(tr("Could not retrieve model fit runtimes."));
    }
}

int ModelHubModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(rows_.size());
}

QVariant ModelHubModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
        return {};
    const auto &row = rows_[index.row()];
    switch (role) {
    case KeyRole: return row.value("key");
    case LabelRole: return row.value("label");
    case CardRole: {
        const auto position = row.value("position", -1).toInt();
        if (tab_ != Discover)
            return row.value("summary");
        if (position < 0 || size_t(position) >= results_.size())
            return QVariantMap{};
        return card(results_[position]);
    }
    case SubtitleRole: return row.value("subtitle");
    default: return {};
    }
}

QHash<int, QByteArray> ModelHubModel::roleNames() const
{
    return {{KeyRole, "rowKey"}, {LabelRole, "rowLabel"}, {SubtitleRole, "rowSubtitle"}, {CardRole, "rowCard"}};
}

const ModelRepositoryInfo *ModelHubModel::currentRepository() const
{
    const ModelRepositoryId id{QUuid{repository_}};
    const auto it = std::ranges::find(repositories_, id, &ModelRepositoryInfo::id);
    return it != repositories_.end() ? &*it : nullptr;
}

const ModelFitRuntime *ModelHubModel::currentRuntime() const
{
    const auto it = std::ranges::find(runtimes_, fit_request_.runtime, &ModelFitRuntime::key);
    return it != runtimes_.end() ? &*it : nullptr;
}

QVariantList ModelHubModel::repositories() const
{
    QVariantList list;
    for (const auto &repo : repositories_)
        list << QVariantMap{{"key", key(repo.id.value)}, {"name", repo.name}};
    return list;
}

QVariantMap ModelHubModel::defaultRules() const
{
    const auto text = QString::number(int(Modality::Text));
    return {{"i" + text, int(ModelFilterMatch::Require)}, {"o" + text, int(ModelFilterMatch::Require)}};
}

QVariantMap ModelHubModel::searchOptions() const
{
    const auto *repo = currentRepository();
    if (!repo)
        return {};
    QVariantList sorts;
    QVariantList operations{QVariantMap{{"value", -1}, {"label", tr("Any operation")}}};
    QVariantList modalities{QVariantMap{{"value", -1}, {"label", tr("Any modality")}}};
    QVariantList features{QVariantMap{{"value", -1}, {"label", tr("Any capability")}}};
    for (const auto sort : repo->sort_orders) {
        auto label = sort_name(sort);
        const auto provider_label = std::ranges::find(repo->sort_labels, sort,
            &std::pair<ModelSearchSort, QString>::first);
        if (provider_label != repo->sort_labels.end())
            label = provider_label->second;
        if (std::ranges::find(repo->retrieved_result_sorts, sort) != repo->retrieved_result_sorts.end())
            label = tr("%1 (retrieved results)").arg(label);
        sorts << QVariantMap{{"value", int(sort)}, {"label", label}};
    }
    for (const auto operation : {Operation::Generate, Operation::Analyze, Operation::Transcribe, Operation::Translate,
                                 Operation::Edit, Operation::Embed, Operation::Rerank, Operation::Classify})
        operations << QVariantMap{{"value", int(operation)}, {"label", operation_name(operation)}};
    for (const auto modality : {Modality::Text, Modality::Image, Modality::Audio, Modality::Video, Modality::Document, Modality::Vector})
        modalities << QVariantMap{{"value", int(modality)}, {"label", modality_name(modality)}};
    for (const auto feature : {Feature::ToolCalling, Feature::Reasoning, Feature::StructuredOutput, Feature::StreamingOutput,
            Feature::StreamingInput, Feature::BidirectionalStreaming, Feature::PromptCaching,
            Feature::WordTimestamps, Feature::SpeakerDiarization})
        features << QVariantMap{{"value", int(feature)}, {"label", feature_name(feature)}};
    const auto supports = [repo](Filter filter) {
        return std::ranges::find(repo->remote_filters, filter) != repo->remote_filters.end() ||
            std::ranges::find(repo->local_filters, filter) != repo->local_filters.end();
    };
    QVariantList rules;
    const auto add = [&](QString group, QString prefix, const QVariantList &choices) {
        for (const auto &item : choices) {
            const auto row = item.toMap();
            const auto value = row.value("value").toInt();
            if (value >= 0) {
                const auto label = prefix == "i" && value == int(Modality::Image)
                    ? tr("Vision (image)") : row.value("label").toString();
                rules << QVariantMap{{"key", prefix + QString::number(value)}, {"label", label}, {"group", group}};
            }
        }
    };
    if (supports(Filter::Modality)) {
        add(tr("Input"), "i", modalities);
        add(tr("Output"), "o", modalities);
    }
    if (supports(Filter::Operation))
        add(tr("Operations"), "p", operations);
    if (supports(Filter::Feature))
        add(tr("Features"), "f", features);
    auto formats = repo->formats;
    for (const auto &runtime : runtimes_) {
        const auto scope = std::ranges::find(runtime.discovery_purposes, purpose_, &ModelDiscoveryPurpose::key);
        if (scope != runtime.discovery_purposes.end() && !scope->formats.isEmpty()) {
            formats.removeIf([&](const auto &format) { return !scope->formats.contains(format); });
            break;
        }
    }
    return {{"rules", rules}, {"formats", formats}, {"sorts", sorts}, {"operations", operations}, {"modalities", modalities}, {"features", features},
        {"name", supports(Filter::Name)}, {"operation", supports(Filter::Operation)}, {"feature", supports(Filter::Feature)},
        {"modality", supports(Filter::Modality)}, {"moe", supports(Filter::Architecture)},
        {"alignment", supports(Filter::Alignment)}, {"downloads", supports(Filter::Downloads)}};
}

QVariantMap ModelHubModel::searchStatus() const
{
    const auto *repo = currentRepository();
    const auto local = [repo](Filter filter) {
        return repo && std::ranges::find(repo->local_filters, filter) != repo->local_filters.end();
    };
    const bool local_filters = min_size_gib_ || max_size_gib_ || (query_.architecture && local(Filter::Architecture)) ||
        (query_.minimum_downloads && local(Filter::Downloads)) ||
        ((query_.uncensored != ModelFilterMatch::Any || query_.abliterated != ModelFilterMatch::Any) &&
            local(Filter::Alignment)) ||
        (!query_.capabilities.empty() && (local(Filter::Operation) || local(Filter::Modality) || local(Filter::Feature)));
    const bool checking = !inspecting_.isEmpty();
    const auto checked = std::ranges::count_if(previews_, [](const auto &preview) {
        return bool(preview.details);
    });
    return {{"busy", search_busy_ || checking}, {"checking", checking},
        {"checked", int(checked)}, {"more", !cursor_.isEmpty() || hasUncheckedResults()}, {"partial", partial_},
        {"localFilters", local_filters}, {"error", search_error_},
        {"retryInspection", std::ranges::any_of(previews_, [](const auto &preview) {
            return !preview.details;
        })},
        {"hidden", show_unsuitable_ ? 0 : int(unsuitable_entries_.size())}};
}

QVariantList ModelHubModel::purposes() const
{
    QVariantList result;
    for (const auto &runtime : runtimes_)
        for (const auto &purpose : runtime.discovery_purposes)
            result << QVariantMap{{"value", purpose.key}, {"label", purpose.name}};
    return result;
}

void ModelHubModel::setPurpose(const QString &value)
{
    if (purpose_ == value)
        return;
    for (const auto &runtime : runtimes_) {
        if (std::ranges::find(runtime.discovery_purposes, value, &ModelDiscoveryPurpose::key) ==
                runtime.discovery_purposes.end())
            continue;
        purpose_ = value;
        LFLOG_DEBUG << "Model Hub changed discovery purpose " << qHash(value);
        setRuntime(runtime.key);
        emit purposeChanged();
        emit searchOptionsChanged();
        search(filters_);
        return;
    }
}

void ModelHubModel::setRepository(const QString &value)
{
    LFLOG_DEBUG << "Model Hub setRepository";
    if (closing_ || repository_ == value ||
        std::ranges::find(repositories_, ModelRepositoryId{QUuid{value}}, &ModelRepositoryInfo::id) == repositories_.end())
        return;
    repository_ = value;
    emit repositoryChanged();
    emit searchOptionsChanged();
    search(filters_);
}

static std::optional<double> sizeBound(const QString &text)
{
    if (text.trimmed().isEmpty())
        return {};
    bool ok = false;
    const auto value = QLocale().toDouble(text.trimmed(), &ok);
    return ok && std::isfinite(value) ? value : -1.0;
}

QString ModelHubModel::sizeRangeError(const QString &minimum, const QString &maximum) const
{
    const auto low = sizeBound(minimum);
    const auto high = sizeBound(maximum);
    if ((low && *low < 0) || (high && *high <= 0))
        return tr("Enter a nonnegative minimum and a positive maximum in GiB.");
    if (low && high && *low > *high)
        return tr("Minimum size cannot exceed maximum size.");
    return {};
}

bool ModelHubModel::filterPackages(RepositoryModelDetails &details, const RepositoryModelId &model) const
{
    std::erase_if(details.packages, [&](const auto &package) {
        const auto *runtime = currentRuntime();
        if (runtime) {
            const auto scope = std::ranges::find(runtime->discovery_purposes, purpose_, &ModelDiscoveryPurpose::key);
            if (scope != runtime->discovery_purposes.end() && !scope->formats.isEmpty() &&
                !scope->formats.contains(package.layout.format))
                return true;
        }
        return package.id.model != model || package.id.revision != details.revision ||
            package.id.revision.isEmpty() || package.id.variant.isEmpty() || package.layout.files.empty() ||
            (!query_.format.isEmpty() && query_.format != package.layout.format);
    });
    if (!min_size_gib_ && !max_size_gib_)
        return false;
    std::erase_if(details.packages, [&](const auto &package) {
        const auto size = total(package.layout);
        if (!size || !*size)
            return true;
        const double gib = double(*size) / (1024 * 1024 * 1024);
        return (min_size_gib_ && gib < *min_size_gib_) || (max_size_gib_ && gib > *max_size_gib_);
    });
    return details.packages.empty();
}

void ModelHubModel::search(const QVariantMap &filters)
{
    LFLOG_DEBUG << "Model Hub search, filter count=" << filters.size();
    const auto *repo = currentRepository();
    if (!active_ || !repo || purpose_.isEmpty())
        return;

    const auto low = filters.value("minSize").toString();
    const auto high = filters.value("maxSize").toString();
    if (const auto error = sizeRangeError(low, high); !error.isEmpty()) {
        setError(error);
        return;
    }
    min_size_gib_ = sizeBound(low);
    max_size_gib_ = sizeBound(high);
    const auto options = searchOptions();
    filters_ = filters;
    ModelSearchQuery request;
    request.purpose = purpose_;
    const auto format = filters.value("format").toString();
    if (options.value("formats").toStringList().contains(format))
        request.format = format;
    const auto rules = filters.value("rules").toMap();
    for (const auto &item : options.value("rules").toList()) {
        const auto key = item.toMap().value("key").toString();
        const auto state = rules.value(key).toInt();
        if (state != 1 && state != 2)
            continue;
        ModelCapabilityFilter rule;
        rule.match = ModelFilterMatch(state);
        const auto value = key.mid(1).toInt();
        if (key.startsWith(u'p')) {
            rule.operation = Operation(value);
        } else {
            rule.any_operation = true;
            if (key.startsWith(u'i'))
                rule.input = Modality(value);
            if (key.startsWith(u'o'))
                rule.output = Modality(value);
            if (key.startsWith(u'f'))
                rule.feature = Feature(value);
        }
        request.capabilities.push_back(rule);
    }
    if (!repo->sort_orders.empty()) {
        const auto sort = Sort(filters.value("sort", int(repo->sort_orders.front())).toInt());
        request.sort = std::ranges::find(repo->sort_orders, sort) != repo->sort_orders.end()
            ? sort : repo->sort_orders.front();
    }
    if (options.value("name").toBool())
        request.text = filters.value("text").toString().trimmed().left(256);
    if (options.value("moe").toBool()) {
        const auto architecture = filters.value("architecture").toInt();
        if (architecture == 1)
            request.architecture = ModelArchitecture::MixtureOfExperts;
        if (architecture == 2)
            request.architecture = ModelArchitecture::Dense;
    }
    if (options.value("alignment").toBool()) {
        const auto match = [&filters](const char *name) {
            return ModelFilterMatch(std::clamp(filters.value(name).toInt(), 0, 2));
        };
        request.uncensored = match("uncensored");
        request.abliterated = match("abliterated");
    }
    if (options.value("downloads").toBool()) {
        bool ok = false;
        const auto minimum = QLocale().toULongLong(filters.value("downloads").toString(), &ok);
        if (ok)
            request.minimum_downloads = minimum;
    }
    const auto operation = options.value("operation").toBool() ? filters.value("operation", -1).toInt() : -1;
    const auto input = options.value("modality").toBool() ? filters.value("input", -1).toInt() : -1;
    const auto output = options.value("modality").toBool() ? filters.value("output", -1).toInt() : -1;
    const auto modality = [](int value) -> std::optional<Modality> {
        if (value >= int(Modality::Text) && value <= int(Modality::Vector))
            return Modality(value);
        return {};
    };
    const auto selected_feature = options.value("feature").toBool() ? filters.value("feature", -1).toInt() : -1;
    const auto feature = selected_feature >= int(Feature::ToolCalling) && selected_feature <= int(Feature::SpeakerDiarization)
        ? std::optional{Feature(selected_feature)} : std::nullopt;
    const bool valid_operation = operation >= int(Operation::Generate) && operation <= int(Operation::Classify);
    if (valid_operation || modality(input) || modality(output) || feature) {
        request.capabilities.push_back({valid_operation ? Operation(operation) : Operation::Generate,
                                        modality(input), modality(output), feature, ModelFilterMatch::Require});
    }

    const auto repository_id = repo->id;
    search_stop_.request_stop();
    search_stop_ = std::stop_source{};
    query_ = request;
    automatic_refills_ = 2;
    setError({});
    cursor_.clear();
    partial_ = false;
    remaining_size_checks_ = size_check_batch;
    resetPreviews(true);
    results_.clear();
    unsuitable_entries_.clear();
    if (tab_ == Discover)
        select({});
    else
        selections_[Discover].clear();
    updateRows();
    track(fetchSearch(repository_id, std::move(request), search_stop_.get_token()));
}

bool ModelHubModel::canFetchMore(const QModelIndex &parent) const
{
    return !parent.isValid() && active_ && tab_ == Discover && selectedKey().isEmpty() &&
        !search_busy_ && running_ == 0 && automatic_refills_ > 0 &&
        search_error_.isEmpty() && !cursor_.isEmpty() && currentRepository() &&
        (!(min_size_gib_ || max_size_gib_) || (remaining_size_checks_ > 0 && !hasUncheckedResults()));
}

void ModelHubModel::fetchMore(const QModelIndex &parent)
{
    LFLOG_TRACE << "Model Hub fetchMore";
    if (!canFetchMore(parent))
        return;
    --automatic_refills_;
    requestPage();
}

void ModelHubModel::retrySearch()
{
    LFLOG_DEBUG << "Model Hub retrySearch";
    if (!search_error_.isEmpty()) {
        automatic_refills_ = 2;
        requestPage();
    } else if (searchStatus().value("retryInspection").toBool()) {
        search(filters_);
    }
}

void ModelHubModel::loadMore()
{
    if (!active_ || tab_ != Discover || search_busy_ || !inspecting_.isEmpty() || !search_error_.isEmpty())
        return;
    automatic_refills_ = 2;
    remaining_size_checks_ = size_check_batch;
    if (hasUncheckedResults()) {
        LFLOG_DEBUG << "Model Hub continuing size checks on retrieved results";
        pump();
    } else if (!cursor_.isEmpty()) {
        requestPage();
    }
}

void ModelHubModel::requestPage()
{
    const auto *repo = currentRepository();
    if (!active_ || tab_ != Discover || !repo || search_busy_)
        return;
    search_stop_.request_stop();
    search_stop_ = std::stop_source{};
    auto query = query_;
    query.cursor = cursor_;
    track(fetchSearch(repo->id, std::move(query), search_stop_.get_token()));
}

QCoro::Task<void> ModelHubModel::fetchSearch(ModelRepositoryId repository, ModelSearchQuery query, std::stop_token stop)
{
    LFLOG_DEBUG << "Model Hub fetchSearch";
    const auto *repo = currentRepository();
    const auto source = repo ? repo->name : tr("model repository");
    auto status = showStatus(Status::Progress, tr("Loading models from %1…").arg(source));
    std::stop_callback cancelled{stop, [&status] { status.reset(); }};
    search_busy_ = true;
    search_error_.clear();
    emit searchChanged();
    try {
        auto page = co_await hub_.search(repository, std::move(query), stop);
        if (stop.stop_requested())
            co_return;
        const auto previous = results_.size();
        QSet<QString> seen;
        for (const auto &result : results_)
            seen.insert(result.id.entry);
        for (auto &result : page.models) {
            if (result.id.repository == repository && !seen.contains(result.id.entry)) {
                seen.insert(result.id.entry);
                result.description = plain(result.description);
                results_.push_back(std::move(result));
            }
        }
        partial_ |= page.coverage == RepositoryModelPage::Coverage::RetrievedResults;
        if (!cursor_.isEmpty() && page.next_cursor == cursor_) {
            partial_ = true;
            cursor_.clear();
        } else {
            cursor_ = std::move(page.next_cursor);
        }
        LFLOG_DEBUG << "Model Hub loaded " << results_.size() - previous << " candidates, "
                    << results_.size() << " total, repository continuation=" << !cursor_.isEmpty()
                    << ", quick fit uses listing metadata";
        if (status)
            status->update(Status::Success, tr("Loaded %n model(s) from %1", "", int(results_.size() - previous)).arg(source));
        updateRows();
        QTimer::singleShot(0, this, &ModelHubModel::pump);
    } catch (const std::exception &) {
        if (stop.stop_requested())
            co_return;
        search_error_ = cursor_.isEmpty() ? tr("Could not search this repository.")
                                           : tr("Could not load more models.");
        status->update(Status::Error, search_error_);
    }
    search_busy_ = false;
    emit searchChanged();
}

void ModelHubModel::setTab(int value)
{
    LFLOG_DEBUG << "Model Hub setTab " << value;
    if (value < Discover || value > Downloads || value == tab_)
        return;
    resetPreviews(false);
    tab_ = Tab(value);
    setError({});
    emit tabChanged();
    emit selectionChanged();
    updateRows();
    pump();
    refreshSelection();
}

void ModelHubModel::select(const QString &value)
{
    LFLOG_DEBUG << "Model Hub select " << qHash(value);
    if (selectedKey() == value) {
        if (active_ && tab_ == Discover && !detail_error_.isEmpty())
            refreshSelection();
        return;
    }
    if (!value.isEmpty() && std::ranges::none_of(rows_, [&value](const auto &row) {
            return row.value("key").toString() == value;
        }))
        return;
    selections_[tab_] = value;
    setError({});
    emit selectionChanged();
    refreshSelection();
    QTimer::singleShot(0, this, &ModelHubModel::pump);
}

void ModelHubModel::refreshSelection()
{
    detail_stop_.request_stop();
    fit_stop_.request_stop();
    details_.reset();
    fits_.clear();
    chosen_variant_.clear();
    detail_error_.clear();
    detail_busy_ = fit_busy_ = fit_complete_ = false;
    if (active_ && tab_ == Discover) {
        const auto it = std::ranges::find_if(results_, [this](const auto &model) { return model.id.entry == selectedKey(); });
        if (it != results_.end()) {
            const auto cached = previews_.constFind(it->id.entry);
            if (cached != previews_.cend() && cached->details) {
                details_ = cached->details;
                fits_ = cached->fits;
                fit_complete_ = true;
                if (details_->packages.empty() && (min_size_gib_ || max_size_gib_))
                    detail_error_ = tr("No variant has a known size in the selected range.");
                emit detailChanged();
                return;
            }
            inspecting_.take(it->id.entry).request_stop();
            detail_stop_ = std::stop_source{};
            track(fetchDetails(it->id, detail_stop_.get_token()));
        }
    } else if (active_ && tab_ == Installed) {
        startFit();
    }
    emit detailChanged();
}

QCoro::Task<void> ModelHubModel::fetchDetails(RepositoryModelId model, std::stop_token stop)
{
    LFLOG_DEBUG << "Model Hub fetchDetails " << qHash(model.entry);
    detail_busy_ = true;
    emit detailChanged();
    try {
        auto details = co_await hub_.details(model, stop);
        if (stop.stop_requested())
            co_return;
        if (details.model.id != model)
            throw std::runtime_error{"Unexpected model detail identity"};
        const bool outsideSize = filterPackages(details, model);
        details_ = std::move(details);
        const bool restricted = details_->model.access == RepositoryModel::Access::Gated ||
                                details_->model.access == RepositoryModel::Access::Private;
        const auto reason = !details_->packages.empty() ? QString{} :
            restricted ? tr("Restricted access") : tr("No installable variants");
        previews_.insert(model.entry, Preview{details_, {}, reason});
        if (outsideSize)
            detail_error_ = tr("No variant has a known size in the selected range.");
        else if (details_->packages.empty() && !restricted)
            unsuitable_entries_.insert(model.entry);
        LFLOG_DEBUG << "Model Hub loaded manifest for " << qHash(model.entry)
                    << ", variants=" << details_->packages.size() << ", awaiting explicit fit check";
        updateRows();
        emit searchChanged();
    } catch (const std::exception &) {
        if (stop.stop_requested())
            co_return;
        detail_error_ = tr("Could not retrieve details for this model.");
        LFLOG_ERROR << "Model Hub: " << detail_error_.toStdString();
    }
    detail_busy_ = false;
    emit detailChanged();
}

void ModelHubModel::updateRows()
{
    QList<QVariantMap> next;
    QSet<QUuid> deletable;
    if (tab_ == Installed) {
        for (const auto &job : downloads_) {
            if (job.state == State::Installed && job.installed)
                deletable.insert(job.installed->value);
        }
    }
    if (tab_ == Discover) {
        for (size_t position = 0; position < results_.size(); ++position) {
            const auto &row = results_[position];
            if (min_size_gib_ || max_size_gib_) {
                const auto preview = previews_.constFind(row.id.entry);
                if (preview == previews_.cend() || !preview->details || preview->details->packages.empty())
                    continue;
            }
            if (!show_unsuitable_ && unsuitable_entries_.contains(row.id.entry))
                continue;
            next.append(QVariantMap{{"key", row.id.entry}, {"label", row.name.isEmpty() ? row.id.entry : row.name},
                                    {"position", int(position)}, {"subtitle", row.publisher}});
        }
    } else if (tab_ == Installed) {
        for (const auto &row : installed_)
            next.append(QVariantMap{{"key", key(row.id.value)}, {"label", row.name},
                {"summary", QVariantMap{{"deleteKey", row.origin == InstalledModelPackage::Origin::ManagedDownload
                        && deletable.contains(row.id.value) ? key(row.id.value) : QString{}},
                    {"tone", row.available ? int(Status::Success) : int(Status::Error)},
                    {"state", row.available ? tr("Installed") : tr("Files unavailable")}}},
                {"subtitle", QStringList{row.layout.format.toUpper(), size_text(total(row.layout))}.join(tr(" · "))}});
    } else {
        for (const auto &row : downloads_) {
            auto summary = transferSummary(row);
            if (row.state == State::Installed && row.installed)
                summary.insert("deleteKey", key(row.installed->value));
            next.append(QVariantMap{{"key", key(row.id.value)}, {"label", row.package.model.entry},
                {"summary", summary}, {"subtitle", row.package.variant}});
        }
    }
    // Results only append or change visibility. Keep surviving delegates and their scroll anchor.
    int i = 0;
    while (i < next.size()) {
        if (i < rows_.size() && rows_[i].value("key") == next[i].value("key")) {
            if (rows_[i] != next[i]) {
                rows_[i] = std::move(next[i]);
                emit dataChanged(index(i), index(i));
            }
            ++i;
        } else if (i < rows_.size() && std::ranges::none_of(next, [&](const auto &row) {
                       return row.value("key") == rows_[i].value("key");
                   })) {
            beginRemoveRows({}, i, i);
            rows_.removeAt(i);
            endRemoveRows();
        } else {
            beginInsertRows({}, i, i);
            rows_.insert(i, std::move(next[i]));
            endInsertRows();
            ++i;
        }
    }
    if (i < rows_.size()) {
        beginRemoveRows({}, i, int(rows_.size()) - 1);
        rows_.resize(i);
        endRemoveRows();
    }
    if (tab_ == Discover && !rows_.isEmpty())
        emit dataChanged(index(0), index(int(rows_.size()) - 1), {CardRole});
    // A fully filtered page creates no new delegate to trigger Qt's fetchMore.
    // Recheck after the current insertion and search have finished.
    if (tab_ == Discover && !cursor_.isEmpty())
        QTimer::singleShot(0, this, &ModelHubModel::refillIfNeeded);
}

void ModelHubModel::setError(QString text)
{
    if (!text.isEmpty()) {
        LFLOG_ERROR << "Model Hub: " << text.simplified().toStdString();
    }
    displayError(std::move(text));
}

void ModelHubModel::displayError(QString text)
{
    if (!closing_ && error_ != text) {
        error_ = std::move(text);
        emit errorChanged();
    }
}

void ModelHubModel::invalidateSnapshots(bool installed, bool downloads)
{
    if (!installed && !downloads)
        return;
    installed_dirty_ |= installed;
    downloads_dirty_ |= downloads;
    if (active_ && !snapshot_busy_ && !snapshot_timer_.isActive())
        snapshot_timer_.start();
}

QCoro::Task<void> ModelHubModel::refreshSnapshots()
{
    LFLOG_TRACE << "Model Hub refreshSnapshots";
    snapshot_busy_ = true;
    const auto installed = std::exchange(installed_dirty_, false);
    const auto downloads = std::exchange(downloads_dirty_, false);
    snapshot_error_.clear();
    try {
        if (installed) {
            auto snapshot = co_await hub_.installedPackages();
            if (!installed_dirty_) {
                const auto *previous = selectedInstalled();
                const bool available = previous && previous->available;
                // Only an exact source match can replace a manifest estimate
                // with a local inspection. Invalidate those previews on install
                // or removal, including requests already in flight.
                QSet<QString> changed;
                const auto mark_changes = [&](const auto &before, const auto &after) {
                    for (const auto &item : before) {
                        if (!item.available || !item.source || !currentRepository() ||
                            item.source->model.repository != currentRepository()->id)
                            continue;
                        const auto found = std::ranges::find(after, item.id, &InstalledModelPackage::id);
                        if (found == after.end() || !found->available || found->source != item.source)
                            changed.insert(item.source->model.entry);
                    }
                };
                mark_changes(installed_, snapshot);
                mark_changes(snapshot, installed_);
                installed_ = std::move(snapshot);
                for (const auto &entry : changed) {
                    inspecting_.take(entry).request_stop();
                    auto preview = previews_.find(entry);
                    if (preview != previews_.end() && preview->details && !preview->details->packages.empty()) {
                        preview->fits.clear();
                        unsuitable_entries_.remove(entry);
                    }
                }
                if (!changed.isEmpty()) {
                    if (active_ && tab_ == Discover && details_ && changed.contains(selectedKey()))
                        startFit();
                    QTimer::singleShot(0, this, &ModelHubModel::pump);
                    emit searchChanged();
                }
                installed_loading_ = false;
                const auto *current = selectedInstalled();
                if (active_ && tab_ == Installed && (installed_fit_dirty_ || (current && available != current->available)))
                    startFit();
                installed_fit_dirty_ = false;
            }
        }
    } catch (const std::exception &) {
        installed_loading_ = false;
        snapshot_error_ = tr("Could not retrieve installed packages.");
        LFLOG_ERROR << "Model Hub: " << snapshot_error_.toStdString();
    }
    try {
        if (downloads) {
            auto snapshot = co_await hub_.downloads();
            if (!downloads_dirty_) {
                downloads_ = std::move(snapshot);
                downloads_loading_ = false;
            }
        }
    } catch (const std::exception &) {
        downloads_loading_ = false;
        snapshot_error_ = tr("Could not retrieve download jobs.");
        LFLOG_ERROR << "Model Hub: " << snapshot_error_.toStdString();
    }
    snapshot_busy_ = false;
    if (active_) {
        updateRows();
        emit detailChanged();
        if (installed_dirty_ || downloads_dirty_)
            snapshot_timer_.start();
    }
}

const InstalledModelPackage *ModelHubModel::selectedInstalled() const
{
    if (tab_ != Installed)
        return nullptr;
    const auto it = std::ranges::find(installed_, InstalledPackageId{QUuid{selectedKey()}}, &InstalledModelPackage::id);
    return it == installed_.end() ? nullptr : &*it;
}

const ModelDownloadStatus *ModelHubModel::selectedDownload() const
{
    if (tab_ != Downloads)
        return nullptr;
    const auto it = std::ranges::find(downloads_, ModelDownloadId{QUuid{selectedKey()}}, &ModelDownloadStatus::id);
    return it == downloads_.end() ? nullptr : &*it;
}

QVariantList ModelHubModel::runtimes() const
{
    QVariantList list;
    for (const auto &runtime : runtimes_) {
        QVariantList devices{QVariantMap{{"key", ""}, {"name", tr("Runtime default")}}};
        QVariantList parameters;
        for (const auto &device : runtime.devices)
            devices << QVariantMap{{"key", device.key}, {"vram", device.vram_bytes ? bytes(*device.vram_bytes) : QString{}},
                {"name", device.shared_memory ? tr("%1 (shared memory)").arg(device.name) : device.name}};
        for (const auto &parameter : runtime.workload_parameters) {
            if (parameter.support != Support::Supported)
                continue;
            parameters << QVariantMap{{"key", parameter.key}, {"label", parameter.label},
                {"description", parameter.description}, {"schema", parameter.schema.toVariantMap()}};
        }
        for (const auto &device : runtime.devices) {
            if (device.key == runtime.default_device) {
                devices.front() = QVariantMap{{"key", ""}, {"name", tr("Default · %1").arg(device.name)},
                    {"vram", device.vram_bytes ? bytes(*device.vram_bytes) : QString{}}};
                break;
            }
        }
        list << QVariantMap{{"key", runtime.key}, {"defaultDevice", runtime.default_device}, {"ram", runtime.ram_bytes ? bytes(*runtime.ram_bytes) : QString{}}, {"name", runtime.name},
                            {"devices", devices}, {"parameters", parameters}};
    }
    return list;
}

void ModelHubModel::setRuntime(const QString &value)
{
    LFLOG_DEBUG << "Model Hub setRuntime";
    if (value == fit_request_.runtime ||
            std::ranges::find(runtimes_, value, &ModelFitRuntime::key) == runtimes_.end())
        return;
    fit_request_ = {.runtime = value, .device = {}, .workload = {}};
    emit runtimeChanged();
    invalidateFit();
}

void ModelHubModel::setDevice(const QString &value)
{
    LFLOG_DEBUG << "Model Hub setDevice";
    const auto *runtime = currentRuntime();
    if (!runtime || value == fit_request_.device ||
            (!value.isEmpty() && std::ranges::find(runtime->devices, value, &ModelFitRuntime::Device::key) == runtime->devices.end()))
        return;
    fit_request_.device = value;
    fit_request_.workload.remove("vram_budget_gib");
    invalidateFit();
}

void ModelHubModel::setWorkload(const QString &key, const QVariant &value)
{
    LFLOG_DEBUG << "Model Hub setWorkload";
    const auto *runtime = currentRuntime();
    if (!runtime)
        return;
    const auto parameter = std::ranges::find(runtime->workload_parameters, key, &ParameterDescriptor::key);
    if (parameter == runtime->workload_parameters.end() || parameter->support != Support::Supported)
        return;
    const auto text = value.toString();
    if (text.isEmpty()) {
        if (!fit_request_.workload.contains(key))
            return;
        fit_request_.workload.remove(key);
    } else {
        const auto type = parameter->schema.value("type").toString();
        QJsonValue setting;
        if (type == u"integer" || type == u"number") {
            bool ok = false;
            const auto number = QLocale().toDouble(text, &ok);
            const auto min = parameter->schema.value("minimum").toDouble(-std::numeric_limits<double>::max());
            const auto max = parameter->schema.value("maximum").toDouble(std::numeric_limits<double>::max());
            if (!ok || !std::isfinite(number) || number < min || number > max ||
                    (type == u"integer" && std::trunc(number) != number)) {
                setError(tr("Enter a valid value for %1.").arg(parameter->label));
                return;
            }
            setting = number;
        } else if (type == u"boolean") {
            setting = value.toBool();
        } else {
            setting = text;
        }
        const auto choices = parameter->schema.value("enum").toArray();
        if (!choices.isEmpty() && !choices.contains(setting))
            return;
        if (fit_request_.workload.value(key) == setting)
            return;
        fit_request_.workload.insert(key, setting);
    }
    setError({});
    invalidateFit();
}

void ModelHubModel::invalidateFit()
{
    unsuitable_entries_.clear();
    for (auto it = previews_.begin(); it != previews_.end(); ++it) {
        if (!it->details)
            continue;
        it->fits.clear();
        if (it->details->packages.empty() && !min_size_gib_ && !max_size_gib_) {
            const auto access = it->details->model.access;
            if (access != RepositoryModel::Access::Private && access != RepositoryModel::Access::Gated)
                unsuitable_entries_.insert(it.key());
        }
    }
    startFit();
    updateRows();
    emit workloadChanged();
    emit searchChanged();
}

ModelFitRequest ModelHubModel::discoveryFitRequest() const
{
    auto request = fit_request_;
    for (const auto &filter : query_.capabilities) {
        if (filter.match == ModelFilterMatch::Require && filter.input)
            request.required_inputs.push_back(*filter.input);
    }
    return request;
}

ModelHubModel::FitTarget ModelHubModel::fitTarget(const ModelPackageId &id) const
{
    for (const auto &item : installed_)
        if (item.available && item.source && *item.source == id)
            return item.id;
    return id;
}

void ModelHubModel::startFit()
{
    fit_stop_.request_stop();
    fits_.clear();
    fit_busy_ = fit_complete_ = false;
    const auto *installed = tab_ == Installed ? selectedInstalled() : nullptr;
    if (active_ && currentRuntime() && installed && installed->available) {
        fit_stop_ = std::stop_source{};
        track(assess(selectedKey(), installed->id, fit_request_, fit_stop_.get_token()));
    } else {
        emit detailChanged();
    }
}

void ModelHubModel::verifyFit()
{
    const auto *package = packageForKey(selectedVariant());
    if (!active_ || tab_ != Discover || !currentRuntime() || !package || fit_busy_ || action_busy_)
        return;
    chosen_variant_ = package->id.variant;
    fit_stop_.request_stop();
    fit_stop_ = std::stop_source{};
    LFLOG_DEBUG << "Model Hub verifying fit on request, model=" << qHash(package->id.model.entry)
                << ", variant=" << qHash(chosen_variant_);
    track(assess(chosen_variant_, fitTarget(package->id), discoveryFitRequest(), fit_stop_.get_token()));
}

QCoro::Task<void> ModelHubModel::assess(QString variant, FitTarget target, ModelFitRequest request, std::stop_token stop)
{
    fit_busy_ = true;
    emit detailChanged();
    ModelFitEstimate fit;
    try {
        fit = co_await hub_.estimateFit(std::move(target), std::move(request), stop);
    } catch (const std::exception &) {
        if (!stop.stop_requested()) {
            LFLOG_ERROR << "Model Hub fit assessment failed for variant " << qHash(variant);
            fit.inspection_retryable = true;
            fit.memory_reason = tr("Metadata inspection failed. Verify fit again to retry.");
        }
    }
    if (stop.stop_requested())
        co_return;
    LFLOG_DEBUG << "Model Hub fit assessment complete, variant=" << qHash(variant)
                << ", placement=" << placement(fit) << ", retryable=" << fit.inspection_retryable;
    fits_.insert(variant, std::move(fit));
    fit_busy_ = false;
    fit_complete_ = true;
    if (tab_ == Discover && details_) {
        auto &preview = previews_[selectedKey()];
        preview.fits = fits_;
        if (std::ranges::all_of(details_->packages, [this](const auto &package) {
                return unsuitable(package.id.variant);
            }))
            unsuitable_entries_.insert(selectedKey());
        else
            unsuitable_entries_.remove(selectedKey());
        updateRows();
        emit searchChanged();
    }
    emit detailChanged();
}

bool ModelHubModel::unsuitable(const QString &value) const
{
    const auto fit = fits_.constFind(value);
    return fit != fits_.cend() && placement(*fit) == 0;
}

const ModelPackage *ModelHubModel::packageForKey(const QString &value) const
{
    if (!details_)
        return nullptr;
    const auto it = std::ranges::find_if(details_->packages, [&value](const auto &package) {
        return package.id.variant == value;
    });
    return it == details_->packages.end() ? nullptr : &*it;
}

static QString recommend(const std::optional<RepositoryModelDetails> &details_, const QHash<QString, ModelFitEstimate> &fits_)
{
    if (!details_ || details_->packages.empty())
        return {};
    std::vector<quint64> sizes;
    for (const auto &package : details_->packages)
        if (const auto size = total(package.layout))
            sizes.push_back(*size);
    std::ranges::sort(sizes);
    const auto median = sizes.empty() ? 0 : sizes[(sizes.size() - 1) / 2];

    QString best;
    int best_placement = 0;
    auto best_distance = std::numeric_limits<quint64>::max();
    for (const auto &package : details_->packages) {
        const auto fit = fits_.value(package.id.variant);
        const auto candidate = placement(fit);
        if (candidate < 2 || !total(package.layout))
            continue;
        const auto size = total(package.layout);
        const auto distance = size ? (*size > median ? *size - median : median - *size)
                                   : std::numeric_limits<quint64>::max();
        if (candidate > best_placement || (candidate == best_placement && distance < best_distance)) {
            best_placement = candidate;
            best_distance = distance;
            best = package.id.variant;
        }
    }
    return best;
}

QUrl ModelHubModel::page(const QString &entry) const
{
    const auto *repo = currentRepository();
    const auto row = std::ranges::find_if(results_, [&](const auto &item) { return item.id.entry == entry; });
    if (!repo || repo->web_host.isEmpty() || row == results_.end() || row->id.repository != repo->id || !row->web_page)
        return {};
    static const QRegularExpression id{QStringLiteral(
        R"(\A[A-Za-z0-9_][A-Za-z0-9._-]{0,95}(?:/[A-Za-z0-9_][A-Za-z0-9._-]{0,95})?\z)")};
    if (entry.startsWith("api/") || !id.match(entry).hasMatch() || entry.contains("..") || entry.contains("--") || entry.endsWith(".git"))
        return {};
    const auto &url = *row->web_page;
    for (const auto &part : entry.split(u'/'))
        if (part.endsWith(u'.') || part.endsWith(u'-'))
            return {};
    if (!url.isValid() || url.scheme() != "https" || url.host() != repo->web_host ||
        url.authority() != repo->web_host || url.hasQuery() || url.hasFragment() ||
        url.path(QUrl::FullyEncoded) != "/" + entry)
        return {};
    return url;
}

void ModelHubModel::openBrowser(const QString &entry)
{
    LFLOG_DEBUG << "Model Hub openBrowser";
    const auto url = page(entry);
    if (tab_ == Discover && active_ && !url.isEmpty())
        setError(launcher_(url) ? QString{} : tr("Could not open the model page in your browser."));
}

void ModelHubModel::resetPreviews(bool clear)
{
    for (auto &source : inspecting_)
        source.request_stop();
    inspecting_.clear();
    if (clear)
        previews_.clear();
}

void ModelHubModel::preview(const QString &entry, bool wanted)
{
    if (wanted) {
        wanted_.insert(entry);
        QTimer::singleShot(0, this, &ModelHubModel::pump);
    } else {
        wanted_.remove(entry);
    }
}

void ModelHubModel::refillIfNeeded()
{
    if (canFetchMore() && !running_ && (rows_.isEmpty() || wanted_.contains(rows_.back().value("key").toString())))
        fetchMore();
}

bool ModelHubModel::needsInspection(const QString &entry) const
{
    return (min_size_gib_ || max_size_gib_) && entry != selectedKey() &&
        !inspecting_.contains(entry) && !previews_.contains(entry);
}

bool ModelHubModel::hasUncheckedResults() const
{
    return std::ranges::any_of(results_, [this](const auto &row) {
        return needsInspection(row.id.entry);
    });
}

void ModelHubModel::pump()
{
    if (!active_ || tab_ != Discover || !currentRepository())
        return;
    // Only the explicit size filter needs background manifests. It never reads GGUF ranges.
    for (const auto &row : results_) {
        if (running_ >= 2 || remaining_size_checks_ == 0)
            break;
        if (!needsInspection(row.id.entry))
            continue;
        --remaining_size_checks_;
        const auto stop = inspecting_[row.id.entry].get_token();
        ++running_;
        emit searchChanged();
        track(inspectSize(row.id, stop));
    }
    refillIfNeeded();
}

QCoro::Task<void> ModelHubModel::inspectSize(RepositoryModelId id, std::stop_token stop)
{
    LFLOG_TRACE << "Model Hub checking manifest sizes for " << qHash(id.entry);
    Preview result;
    try {
        auto details = co_await hub_.details(id, stop);
        if (!stop.stop_requested()) {
            if (details.model.id != id)
                throw std::runtime_error{"Unexpected manifest identity"};
            filterPackages(details, id);
            result.details = std::move(details);
        }
    } catch (const std::exception &) {
        if (!stop.stop_requested()) {
            LFLOG_DEBUG << "Model Hub could not retrieve sizes for " << qHash(id.entry);
            result.error = tr("Could not retrieve variant sizes.");
        }
    }
    --running_;
    if (!stop.stop_requested()) {
        inspecting_.remove(id.entry);
        previews_.insert(id.entry, std::move(result));
    }
    QTimer::singleShot(0, this, [this, stop] {
        if (!stop.stop_requested())
            updateRows();
        pump();
        emit searchChanged();
    });
}

QVariantMap ModelHubModel::packageAction(const ModelPackage &package) const
{
    for (const auto &item : installed_)
        if (item.available && item.source && *item.source == package.id)
            return {{"action", tr("Installed")}, {"target", key(item.id.value)}, {"tab", int(Installed)}};
    for (const auto &job : downloads_)
        if (job.package == package.id && job.state != State::Cancelled && job.state != State::Installed) {
            QVariantMap action{{"action", state_name(job.state)}, {"target", key(job.id.value)}, {"tab", int(Downloads)},
                {"pause", stoppable(job.state)}, {"resume", job.state == State::Paused}, {"retry", job.state == State::Failed},
                {"cancel", stoppable(job.state) || job.state == State::Paused || job.state == State::Failed}};
            if (job.bytes_total && *job.bytes_total)
                action.insert("progress", std::min(1.0, double(job.bytes_received) / double(*job.bytes_total)));
            return action;
        }
    return {};
}

void ModelHubModel::followPackage(const QString &entry, const QString &variant)
{
    LFLOG_DEBUG << "Model Hub followPackage";
    const auto preview = previews_.constFind(entry);
    const auto *details = details_ && details_->model.id.entry == entry ? &*details_ :
        preview != previews_.cend() && preview->details ? &*preview->details : nullptr;
    if (!details)
        return;
    for (const auto &package : details->packages) {
        if (package.id.variant != variant)
            continue;
        const auto action = packageAction(package);
        if (!action.isEmpty()) {
            setTab(action.value("tab").toInt());
            select(action.value("target").toString());
        }
        return;
    }
}

static QString compactCount(quint64 count)
{
    const QLocale locale;
    if (count >= 1000000000)
        return Tr::tr("%1B").arg(locale.toString(count / 1e9, 'g', 3));
    if (count >= 1000000)
        return Tr::tr("%1M").arg(locale.toString(count / 1e6, 'g', 3));
    if (count >= 1000)
        return Tr::tr("%1K").arg(locale.toString(count / 1e3, 'g', 3));
    return locale.toString(count);
}

QVariantMap ModelHubModel::presentation(const RepositoryModel &row) const
{
    QVariantList stats, badges;
    const auto add = [](QVariantList &list, QString icon, QString text, QString tip = {}) {
        QVariantMap item{{"icon", icon}, {"text", text}, {"tip", tip}};
        if (!list.contains(item))
            list << item;
    };
    const auto counts_tip = metrics(row).join(u'\n');
    if (row.downloads)
        add(stats, "download", (row.downloads->lifetime ? tr("%1 lifetime downloads") : tr("%1 downloads"))
            .arg(compactCount(row.downloads->count)), counts_tip);
    else if (row.lifetime_downloads)
        add(stats, "download", tr("%1 lifetime downloads").arg(compactCount(*row.lifetime_downloads)), counts_tip);
    if (row.likes)
        add(stats, "heart", tr("%1 likes").arg(compactCount(*row.likes)), counts_tip);
    const QLocale locale;
    if (row.created && row.created->isValid())
        add(stats, "calendar", tr("Created %1").arg(locale.toString(row.created->date(), QLocale::ShortFormat)),
            locale.toString(*row.created, QLocale::LongFormat));
    if (row.updated && row.updated->isValid())
        add(stats, "clock", tr("Updated %1").arg(locale.toString(row.updated->date(), QLocale::ShortFormat)),
            locale.toString(*row.updated, QLocale::LongFormat));
    if (row.total_parameters)
        add(badges, "processor", compactCount(*row.total_parameters), tr("%1 total parameters").arg(locale.toString(*row.total_parameters)));
    if (row.active_parameters)
        add(badges, "models", tr("%1 active").arg(compactCount(*row.active_parameters)), tr("%1 active parameters").arg(locale.toString(*row.active_parameters)));
    if (row.architecture == ModelArchitecture::MixtureOfExperts)
        add(badges, "hub", tr("MoE"), tr("Mixture of experts · %1").arg(evidence(row.architecture_source)));
    for (const auto &op : row.advertised_operations) {
        for (const auto &mode : op.combinations)
            for (const auto &inputs : {mode.requiredInput, mode.optionalInput})
                if (std::ranges::find(inputs, Modality::Image) != inputs.end())
                    add(badges, "eye", tr("Vision"));
        for (const auto &feature : op.features) {
            if (feature.support != Support::Supported)
                continue;
            if (feature.feature == Feature::ToolCalling)
                add(badges, "tools", tr("Tools"));
            if (feature.feature == Feature::Reasoning)
                add(badges, "assistants", tr("Reasoning"));
        }
    }
    if (row.uncensored.support == Support::Supported)
        add(badges, "shield", tr("Uncensored"));
    if (row.abliterated.support == Support::Supported)
        add(badges, "shield", tr("Abliterated"));
    if (row.access == RepositoryModel::Access::Gated || row.access == RepositoryModel::Access::Private)
        add(badges, "shield", tr("Restricted access"));
    if (row.advertised_operations.empty()) {
        add(badges, "info", tr("? Capabilities unknown"));
    } else {
        for (const auto &rule : query_.capabilities) {
            if (rule.match != ModelFilterMatch::Exclude || !rule.feature)
                continue;
            const auto known = std::ranges::any_of(row.advertised_operations, [&](const auto &op) {
                return std::ranges::any_of(op.features, [&](const auto &item) {
                    return item.feature == *rule.feature && item.support != Support::Unknown;
                });
            });
            if (!known)
                add(badges, "info", tr("? %1").arg(feature_name(*rule.feature)));
        }
    }
    auto title = row.name.isEmpty() ? row.id.entry.section(u'/', -1) : row.name;
    static const QRegularExpression suffix{QStringLiteral(R"((?:[-_. ]+gguf)+$)"), QRegularExpression::CaseInsensitiveOption};
    title.remove(suffix);
    const auto identity = row.publisher.isEmpty() ? row.id.entry : row.publisher;
    const auto hash = QCryptographicHash::hash(identity.toCaseFolded().toUtf8(), QCryptographicHash::Sha256);
    static const QRegularExpression separators{QStringLiteral(R"([^\p{L}\p{N}]+)")};
    const auto words = identity.split(separators, Qt::SkipEmptyParts);
    auto initials = words.isEmpty() ? QStringLiteral("?") : words.front().left(1);
    if (words.size() > 1)
        initials += words.at(1).left(1);
    else
        for (const auto c : identity.mid(1))
            if (c.isUpper()) {
                initials += c;
                break;
            }
    return {{"publisher", row.publisher}, {"title", title}, {"initials", initials.toUpper()},
            {"avatar", int(quint8(hash.front()))}, {"badges", badges}, {"stats", stats},
            {"evidence", (metrics(row) + claims(row)).join(u'\n')}};
}

QString ModelHubModel::quickFit(const RepositoryModel &row, std::optional<quint64> package_size) const
{
    const auto *runtime = currentRuntime();
    if (!runtime || !runtime->default_ram_budget_bytes || !runtime->ram_bytes)
        return tr("RAM budget unavailable");
    const auto override = fit_request_.workload.value("ram_budget_gib").toDouble();
    constexpr double gib = 1024.0 * 1024 * 1024;
    const auto budget = override > 0 ? std::min(override * gib, double(*runtime->ram_bytes))
                                    : double(*runtime->default_ram_budget_bytes);
    if (!package_size && !row.total_parameters)
        return tr("Quick fit unknown · parameter count unavailable");
    // Two bytes per total parameter is a screening assumption for the listing.
    // Reserve half the budget for workload-dependent memory and estimation error.
    const auto weights = package_size ? double(*package_size) : 2.0 * double(*row.total_parameters);
    if (weights <= budget / 2 && budget > 0)
        return tr("Quick estimate · likely fits in RAM");
    if (package_size && weights > budget)
        return tr("Quick estimate · package size exceeds RAM budget");
    return tr("Quick estimate · verify memory fit");
}

QVariantMap ModelHubModel::card(const RepositoryModel &row) const
{
    auto map = presentation(row);
    map.insert("browser", !page(row.id.entry).isEmpty());
    map.insert("quickFit", quickFit(row));
    const auto cached = previews_.constFind(row.id.entry);
    auto description = row.description;
    if (description.isEmpty() && cached != previews_.cend() && cached->details)
        description = plain(cached->details->model.description);
    map.insert("description", description.simplified());
    if (cached == previews_.cend()) {
        return map;
    }
    map.insert("reason", cached->error);
    if (!cached->details || cached->details->packages.empty())
        return map;
    const auto &details = *cached->details;
    QHash<QString, int> counts;
    for (const auto &package : details.packages)
        ++counts[package.layout.quantization];
    auto best = recommend(cached->details, cached->fits);
    if (best.isEmpty()) {
        best = details.packages.front().id.variant;
        const auto fit = cached->fits.value(best);
        if (cached->error.isEmpty() && cached->fits.contains(best)) {
            auto reason = fit.compatibility_reason;
            if (placement(fit) == 1 && !fit.memory_reason.isEmpty())
                reason = fit.memory_reason;
            if (reason.isEmpty() || (fit.out_of_scope && fit.compatibility != Support::Unsupported))
                reason = plan(fit);
            map.insert("reason", reason);
        }
    }
    QVariantList choices;
    for (const auto &package : details.packages) {
        const auto &variant = package.id.variant;
        const auto fit = cached->fits.value(variant);
        const bool checked = cached->fits.contains(variant);
        const int rank = placement(fit);
        if (checked && rank == 0 && !show_unsuitable_)
            continue;
        auto choice = packageAction(package);
        const auto size = total(package.layout);
        const auto summary = fit_details(fit, currentRuntime());
        QStringList tip{plan(fit), summary.value("confidence").toString()};
        for (const auto &item : summary.value("memory").toList()) {
            const auto line = item.toMap();
            tip << line.value("label").toString() + " " + line.value("text").toString();
        }
        if (rank == 3 && !summary.value("hybrid").toString().isEmpty())
            tip << summary.value("hybrid").toString();
        if (!summary.value("workload").toString().isEmpty())
            tip << summary.value("workload").toString();
        choice.insert("tooltip", tip.join(u'\n'));
        choice.insert("variant", variant);
        const auto &quant = package.layout.quantization;
        choice.insert("name", quant.isEmpty() || counts.value(quant) > 1 ? variant : quant);
        choice.insert("size", size_text(size));
        choice.insert("display", tr("%1 · %2").arg(choice.value("name").toString(), size_text(size)));
        choice.insert("recommended", variant == best && rank >= 2 && size.has_value());
        choice.insert("possible", checked && rank && size.has_value());
        if (!checked)
            choice.insert("quickFit", quickFit(row, size));
        choice.insert("plan", plan(fit));
        choice.insert("risk", install_risk(fit));
        const auto &ram = rank == 3 ? fit.hybrid->ram : rank == 4 && fit.gpu_host_ram ? *fit.gpu_host_ram : fit.ram;
        const auto &gpu = rank == 3 ? fit.hybrid->vram : fit.vram;
        const auto indicator = [&](const ModelMemoryFit &usage, bool device) {
            auto status = usage.status;
            const auto &combined = rank == 3 ? fit.hybrid->shared_memory : fit.gpu_shared_memory;
            if ((device || rank >= 3) && combined && (combined->status == ModelFitStatus::Exceeds ||
                             (status == ModelFitStatus::Fits && combined->status == ModelFitStatus::Tight)))
                status = combined->status;
            auto label = fit_status(status);
            int tone = -1;
            if (fit.compatibility == Support::Unsupported) {
                label = tr("Incompatible");
            } else if (fit.out_of_scope && status == ModelFitStatus::Unknown) {
                label = tr("No placement fits");
                tone = int(Status::Error);
            } else if (device && rank == 3) {
                label = tr("Partial GPU offload");
                tone = int(Status::Orange);
            } else if (status == ModelFitStatus::Fits) {
                tone = int(Status::Success);
            } else if (status == ModelFitStatus::Tight) {
                label = tr("Tight fit");
                tone = int(Status::Yellow);
            } else if (status == ModelFitStatus::Exceeds) {
                tone = int(Status::Error);
            } else if (status == ModelFitStatus::Unknown) {
                label = tr("? Unknown fit");
            }
            return QVariantMap{{"text", label}, {"tone", tone}, {"icon", device ? "vram" : "ram"}};
        };
        QVariantList indicators{indicator(ram, false)};
        const auto *runtime = currentRuntime();
        const auto device = fit.device.isEmpty() && runtime
            ? (fit_request_.device.isEmpty() ? runtime->default_device : fit_request_.device) : fit.device;
        if (device != u"cpu" && (!device.isEmpty() || fit.vram.budget_bytes || fit.hybrid || fit.gpu_host_ram))
            indicators << indicator(gpu, true);
        if (checked)
            choice.insert("indicators", indicators);
        if (variant == best)
            choices.prepend(choice);
        else
            choices.append(choice);
    }
    for (const auto &item : choices) {
        const auto choice = item.toMap();
        if (choice.value("tab").toInt() == Downloads) {
            map.insert("activeVariant", choice.value("variant"));
            break;
        }
    }
    map.insert("revision", details.revision);
    map.insert("choices", choices);
    return map;
}

QString ModelHubModel::recommendedVariant() const
{
    return recommend(details_, fits_);
}

QString ModelHubModel::selectedVariant() const
{
    if (!chosen_variant_.isEmpty() && packageForKey(chosen_variant_))
        return chosen_variant_;
    const auto recommended = recommendedVariant();
    if (!recommended.isEmpty())
        return recommended;
    if (details_) {
        const auto candidate = std::ranges::find_if(details_->packages, [this](const auto &package) {
            return show_unsuitable_ || !unsuitable(package.id.variant);
        });
        if (candidate != details_->packages.end())
            return candidate->id.variant;
    }
    return {};
}

void ModelHubModel::selectVariant(const QString &value)
{
    LFLOG_DEBUG << "Model Hub selectVariant " << qHash(value);
    if (!packageForKey(value) || value == chosen_variant_ || (!show_unsuitable_ && unsuitable(value)))
        return;
    fit_stop_.request_stop();
    fit_busy_ = false;
    chosen_variant_ = value;
    emit detailChanged();
}

void ModelHubModel::setShowUnsuitable(bool show)
{
    LFLOG_DEBUG << "Model Hub setShowUnsuitable " << show;
    if (show == show_unsuitable_)
        return;
    show_unsuitable_ = show;
    updateRows();
    QTimer::singleShot(0, this, &ModelHubModel::pump);
    emit visibilityChanged();
    emit searchChanged();
    emit detailChanged();
}

QVariantList ModelHubModel::variants() const
{
    QVariantList list;
    if (!details_)
        return list;
    std::vector<quint64> sizes;
    for (const auto &package : details_->packages)
        if (const auto size = total(package.layout))
            sizes.push_back(*size);
    std::ranges::sort(sizes);
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    for (const auto &package : details_->packages) {
        const auto &key = package.id.variant;
        if (!show_unsuitable_ && unsuitable(key) && key != chosen_variant_)
            continue;
        const auto size = total(package.layout);
        QString tier;
        if (size && sizes.size() > 1) {
            if (*size == sizes.front())
                tier = tr("Small");
            else if (*size == sizes.back())
                tier = tr("Large");
            else
                tier = tr("Balanced");
        }
        auto name = package.layout.quantization;
        if (name.isEmpty() || std::ranges::count_if(details_->packages, [&name](const auto &other) {
                return other.layout.quantization == name;
            }) > 1)
            name = package.name.isEmpty() ? key : package.name;
        const auto label = tier.isEmpty() ? name : tr("%1 · %2").arg(tier, name);
        const auto position = fits_.constFind(key);
        const auto summary = position == fits_.cend() ? quickFit(details_->model, size) : plan(*position);
        list << QVariantMap{{"key", key}, {"label", label}, {"size", size_text(size)}, {"plan", summary}};
    }
    return list;
}

QVariantMap ModelHubModel::detail() const
{
    QVariantMap result{{"busy", detail_busy_}, {"fitBusy", fit_busy_}, {"actionBusy", action_busy_},
        {"error", detail_error_}, {"snapshotError", snapshot_error_}, {"selected", !selectedKey().isEmpty()},
        {"loading", tab_ == Installed ? installed_loading_ : tab_ == Downloads && downloads_loading_}};
    if (tab_ == Discover)
        result.insert("browser", !page(selectedKey()).isEmpty());
    if (details_ && tab_ == Discover) {
        const auto &model = details_->model;
        result.insert("title", model.name.isEmpty() ? model.id.entry : model.name);
        result.insert("publisher", model.publisher);
        result.insert("presentation", presentation(model));
        result.insert("restricted", model.access == RepositoryModel::Access::Gated ||
                                    model.access == RepositoryModel::Access::Private);
        result.insert("description", plain(model.description));
        QStringList technical;
        if (model.total_parameters)
            technical << tr("%1 total parameters").arg(QLocale().toString(*model.total_parameters));
        if (model.active_parameters)
            technical << tr("%1 active parameters").arg(QLocale().toString(*model.active_parameters));
        result.insert("technical", technical);
        result.insert("revision", details_->revision);
        auto info = metrics(model);
        info.append(claims(model));
        result.insert("facts", info);
        QVariantList other;
        for (const auto &file : details_->other_format_files) {
            const auto *selected_package = packageForKey(selectedVariant());
            if (selected_package && std::ranges::find(selected_package->layout.files, file.relative_path,
                    &ModelPackageFile::relative_path) != selected_package->layout.files.end())
                continue;
            other << QVariantMap{{"name", file.relative_path}, {"size", size_text(file.bytes)}, {"role", file.format}};
        }
        result.insert("otherFiles", other);
        result.insert("hiddenVariants", int(details_->packages.size()) - int(variants().size()));
        if (const auto *package = packageForKey(selectedVariant())) {
            result.insert(packageAction(*package));
            result.insert("possible", fits_.contains(package->id.variant) && placement(fits_.value(package->id.variant)) > 0 && total(package->layout).has_value());
            result.insert("total", size_text(total(package->layout)));
            result.insert("files", files(package->layout));
            result.insert("format", package->layout.format);
            result.insert("canVerify", currentRuntime() != nullptr);
            result.insert("checkedFit", fits_.contains(package->id.variant));
            if (fits_.contains(package->id.variant))
                result.insert("fit", fit_details(fits_.value(package->id.variant), currentRuntime()));
            else
                result.insert("quickFit", quickFit(model, total(package->layout)));
            result.insert("risk", install_risk(fits_.value(package->id.variant)));
            const auto installed = std::ranges::any_of(installed_, [package](const auto &row) {
                return row.available && row.source && *row.source == package->id;
            });
            result.insert("installed", installed);
        }
    } else if (const auto *installed = selectedInstalled()) {
        result.insert("title", installed->name);
        result.insert("available", installed->available);
        result.insert("facts", QStringList{origin_name(installed->origin),
            installed->available ? tr("Package files available") : tr("Package files unavailable")});
        if (installed->source) {
            result.insert("source", installed->source->model.entry);
            result.insert("revision", installed->source->revision);
        }
        result.insert("total", size_text(total(installed->layout)));
        result.insert("files", files(installed->layout));
        result.insert("format", installed->layout.format);
        if (installed->available)
            result.insert("fit", fit_details(fits_.value(selectedKey()), currentRuntime()));
    } else if (const auto *job = selectedDownload()) {
        result.insert("title", job->package.model.entry);
        result.insert("variant", job->package.variant);
        result.insert("revision", job->package.revision);
        result.insert(transferSummary(*job));
        result.insert("received", bytes(job->bytes_received));
        if (job->bytes_total) {
            result.insert("total", bytes(*job->bytes_total));
            result.insert("remaining", bytes(*job->bytes_total - std::min(*job->bytes_total, job->bytes_received)));
        }
        result.insert("pause", stoppable(job->state));
        result.insert("resume", job->state == State::Paused);
        result.insert("retry", job->state == State::Failed);
        result.insert("cancel", stoppable(job->state) || job->state == State::Paused || job->state == State::Failed);
        result.insert("error", job->error);
        if (job->missing_checksums)
            result.insert("verification", tr("The repository did not supply checksums for every file."));
        if (!job->binding_error.isEmpty())
            result.insert("bindingError", tr("Package installed. Runtime registration failed."));
    }
    return result;
}

void ModelHubModel::install(const QString &entry, const QString &revision, const QString &variant,
    bool riskAcknowledged)
{
    LFLOG_DEBUG << "Model Hub install " << qHash(entry) << " variant=" << qHash(variant);
    if (!active_ || action_busy_ || tab_ != Discover)
        return;
    const auto cached = previews_.constFind(entry);
    const auto selected = selectedKey() == entry && details_ && details_->revision == revision;
    const auto *source = selected ? &*details_ :
        cached != previews_.cend() && cached->details ? &*cached->details : nullptr;
    if (source && source->revision == revision && !(selected && fit_busy_)) {
        const auto &fits = selected ? fits_ : cached->fits;
        for (const auto &package : source->packages) {
            if (package.id.variant == variant && total(package.layout) &&
                fits.contains(variant) && placement(fits.value(variant)) &&
                (riskAcknowledged || install_risk(fits.value(variant)).isEmpty()) &&
                packageAction(package).isEmpty()) {
                setError({});
                track(enqueue(package.id, discoveryFitRequest(), riskAcknowledged));
                return;
            }
        }
    }
    setError(tr("This variant is no longer available. Review its details and try again."));
}

QCoro::Task<void> ModelHubModel::enqueue(ModelPackageId package, ModelFitRequest request, bool riskAcknowledged)
{
    LFLOG_DEBUG << "Model Hub enqueue, repository=" << key(package.model.repository.value).toStdString();
    auto status = showStatus(Status::Progress, tr("Queueing model download…"));
    action_busy_ = true;
    emit detailChanged();
    try {
        const auto job = co_await hub_.enqueueDiscoveryDownload(std::move(package), std::move(request), riskAcknowledged);
        status->update(Status::Success, tr("Model download queued."));
        invalidateSnapshots(true, true);
        if (active_ && tab_ == Discover) {
            selections_[Downloads] = key(job.value);
            setTab(Downloads);
        }
    } catch (const std::exception &) {
        const auto message = tr("Could not queue this package for installation.");
        status->update(Status::Error, message);
        // The status handle already logged the failure.
        displayError(message);
    }
    action_busy_ = false;
    emit detailChanged();
}

void ModelHubModel::deleteDownload(const QString &packageKey)
{
    if (!active_ || action_busy_ || QUuid{packageKey}.isNull())
        return;
    const InstalledPackageId package{QUuid{packageKey}};
    const auto job = std::ranges::find_if(downloads_, [package](const auto &row) {
        return row.state == State::Installed && row.installed == package;
    });
    if (job == downloads_.end()) {
        setError(tr("This download is no longer available."));
        return;
    }
    const auto jobKey = key(job->id.value);
    setError({});
    track(removeDownload(package, jobKey));
}

QCoro::Task<void> ModelHubModel::removeDownload(InstalledPackageId package, QString jobKey)
{
    LFLOG_DEBUG << "Model Hub delete download job=" << jobKey.toStdString();
    auto status = showStatus(Status::Progress, tr("Deleting downloaded model…"));
    action_busy_ = true;
    emit detailChanged();
    try {
        co_await hub_.deleteDownload(package);
        for (const auto tab : {Installed, Downloads}) {
            if (selections_[tab] == (tab == Installed ? key(package.value) : jobKey)) {
                if (tab_ == tab)
                    select({});
                else
                    selections_[tab].clear();
            }
        }
        status->update(Status::Success, tr("Downloaded model deleted."));
    } catch (const std::exception &) {
        const auto message = tr("Could not delete the model. Check whether it is in use or its files have moved.");
        status->update(Status::Error, message);
        displayError(message);
    }
    invalidateSnapshots(true, true);
    action_busy_ = false;
    emit detailChanged();
}

void ModelHubModel::controlDownload(const QString &action)
{
    controlJob(selectedDownload(), action);
}

void ModelHubModel::controlCardDownload(const QString &target, const QString &action)
{
    const auto it = std::ranges::find(downloads_, ModelDownloadId{QUuid{target}}, &ModelDownloadStatus::id);
    if (tab_ == Discover && it != downloads_.end())
        controlJob(&*it, action);
}

void ModelHubModel::controlJob(const ModelDownloadStatus *job, const QString &action)
{
    if (!active_ || action_busy_ || !job)
        return;
    const auto state = job->state;
    if ((action == u"pause" && stoppable(state)) ||
        (action == u"resume" && (state == State::Paused || state == State::Failed)) ||
        (action == u"cancel" && (stoppable(state) || state == State::Paused || state == State::Failed))) {
        const auto id = job->id;
        setError({});
        track(control(id, action));
    }
}

QCoro::Task<void> ModelHubModel::control(ModelDownloadId job, QString action)
{
    LFLOG_DEBUG << "Model Hub control " << action.toStdString() << " job=" << key(job.value).toStdString();
    action_busy_ = true;
    emit detailChanged();
    try {
        if (action == u"pause")
            co_await hub_.pauseDownload(job);
        else if (action == u"cancel")
            co_await hub_.cancelDownload(job);
        else
            co_await hub_.resumeDownload(job);
        invalidateSnapshots(false, true);
    } catch (const std::exception &) {
        setError(tr("Could not update this download."));
    }
    action_busy_ = false;
    emit detailChanged();
}

} // namespace gloriosus
