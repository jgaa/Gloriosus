#include "transcriptcleanupsettings.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/logging.h>
#include <gloriosus/pinnedmodels.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QSet>
#include <QCoroFuture>
#include <QtConcurrentRun>

#include <algorithm>
#include <iterator>
#include <utility>

namespace gloriosus {
namespace {
constexpr auto preference = "voice/cleanupModel";

struct Preset {
    const char *key;
    const char *label;
    TranscriptCleanupPrompt prompt;
    const char *filename;
    qint64 size;
};

const auto &presets()
{
    static const Preset values[]{
        {"preset/s1-mini", QT_TRANSLATE_NOOP("TranscriptCleanupSettings", "S1-mini by Superwhisper · Q4_K_M"),
            TranscriptCleanupPrompt::Superwhisper, "s1-mini-q4_k_m.gguf", 484219808},
        {"preset/openwhispr", QT_TRANSLATE_NOOP("TranscriptCleanupSettings", "OpenWhispr Cleanup · Text Edit 2B Q4_K_M"),
            TranscriptCleanupPrompt::OpenWhispr, "openwhispr-text-edit-2b-v1-Q4_K_M.gguf", 1274396960}
    };
    return values;
}

const Preset *preset(const QString &key)
{
    const auto &values = presets();
    const auto found = std::ranges::find_if(values, [&](const auto &value) { return key == QLatin1String(value.key); });
    return found == std::end(values) ? nullptr : found;
}

QString modelKey(const ModelId &id)
{
    return id.provider.value.toString(QUuid::WithoutBraces) + u'/' + id.model;
}

QString registrationKey(const QString &key)
{
    return QStringLiteral("voice/cleanupInstall/") + key;
}

QString presetLabel(const Preset &preset)
{
    return QCoreApplication::translate("TranscriptCleanupSettings", preset.label);
}
} // namespace

TranscriptCleanupSettings::TranscriptCleanupSettings(TranscriptCleanup &service, IEventSource &events,
    QSettings &settings, QString directory, IModelHub &hub)
    : service_(service), settings_(settings), directory_(std::move(directory)), download_(&hub, &events)
{
    refresh_timer_.setSingleShot(true);
    connect(&refresh_timer_, &QTimer::timeout, this, [this] {
        if (!refreshing_)
            refresh_task_.emplace(refresh());
    });
    connect(&events, &IEventSource::eventReceived, this, [this](const BackendEvent &event) {
        if (std::holds_alternative<BackendEvent::ProvidersChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::ModelsChanged>(event.payload) ||
            std::holds_alternative<BackendEvent::ModelAvailabilityChanged>(event.payload))
            refreshModels();
    });
    connect(&file_watcher_, &QFileSystemWatcher::directoryChanged, this, &TranscriptCleanupSettings::refreshModels);
    connect(&file_watcher_, &QFileSystemWatcher::fileChanged, this, &TranscriptCleanupSettings::refreshModels);
    connect(&download_, &PinnedModelDownload::changed, this, [this] {
        const auto &status = download_.status();
        progress_ = status && status->state == ModelDownloadStatus::State::Verifying ? -1.0 :
            (status && status->bytes_total.value_or(0) > 0
                ? double(status->bytes_received) / double(*status->bytes_total) : 0.0);
        error_ = download_.error();
        if (status && status->runtime_model && status->state == ModelDownloadStatus::State::Installed) {
            const auto key = registrationKey(selected());
            const auto model = modelKey(*status->runtime_model);
            if (settings_.value(key).toString() != model)
                settings_.setValue(key, model);
        }
        if (!download_.active())
            refreshModels();
        emit changed();
    });
    const auto key = selected();
    download_.watch(cleanupPackage(key));
    LFLOG_DEBUG << "Loaded Transcript cleanup preference, selected " << !key.isEmpty()
                << ", preset " << bool(preset(key)) << ", settings status " << int(settings_.status());
    refreshModels();
}

QCoro::Task<void> TranscriptCleanupSettings::shutdown()
{
    closing_ = true;
    refresh_timer_.stop();
    co_await download_.shutdown();
    if (refresh_task_)
        co_await *refresh_task_;
}

void TranscriptCleanupSettings::refreshModels()
{
    if (!closing_) {
        refresh_pending_ = true;
        refresh_timer_.start();
    }
}

QCoro::Task<void> TranscriptCleanupSettings::refresh()
{
    refreshing_ = true;
    while (!closing_ && std::exchange(refresh_pending_, false)) {
        try {
            auto catalog = co_await service_.catalog();
            auto files = QtConcurrent::run([directory = QDir(directory_)] {
                QSet<QString> installed;
                QStringList watch;
                if (directory.exists())
                    watch.append(directory.absolutePath());
                for (const auto &value : presets()) {
                    const QFileInfo file(directory.filePath(QString::fromLatin1(value.filename)));
                    if (file.exists())
                        watch.append(file.absoluteFilePath());
                    if (file.isFile() && file.size() == value.size)
                        installed.insert(QString::fromLatin1(value.key));
                }
                return std::pair{std::move(installed), std::move(watch)};
            });
            auto [installed, watch] = co_await qCoro(files).takeResult();
            catalog_ = std::move(catalog);
            installed_ = std::move(installed);
            const auto watching = file_watcher_.directories() + file_watcher_.files();
            watch.removeIf([&](const auto &path) { return watching.contains(path); });
            if (!watch.isEmpty())
                file_watcher_.addPaths(watch);
            const auto key = selected();
            const bool managed = preset(key) != nullptr;
            LFLOG_TRACE << "Loaded Transcript cleanup choices, private models " << catalog_.models.size()
                        << ", local downloads " << installed_.size() << ", selection ready " << ready()
                        << ", selected preset installed " << (managed && installed_.contains(key))
                        << ", selected preset registered "
                        << (managed && !settings_.value(registrationKey(key)).toString().isEmpty());
        } catch (const std::exception &) {
            catalog_ = {};
            LFLOG_WARN << "Could not read the Transcript cleanup model catalog";
        }
        emit changed();
    }
    refreshing_ = false;
}

QVariantList TranscriptCleanupSettings::models() const
{
    QVariantList rows{QVariantMap{{"key", QString{}}, {"name", tr("None")}}};
    QSet<QString> managed;
    for (const auto &value : presets()) {
        const auto key = QString::fromLatin1(value.key);
        rows.append(QVariantMap{{"key", key}, {"name", presetLabel(value)}});
        managed.insert(settings_.value(registrationKey(key)).toString());
    }
    for (const auto &item : catalog_.models) {
        const auto key = modelKey(item.id);
        if (!managed.contains(key))
            rows.append(QVariantMap{{"key", key}, {"name", tr("%1 · %2").arg(item.name, item.provider)}});
    }
    const auto key = selected();
    if (!key.isEmpty() && !preset(key) && std::ranges::none_of(rows, [&](const auto &row) {
            return row.toMap().value("key").toString() == key;
        }))
        rows.append(QVariantMap{{"key", key}, {"name", tr("Unavailable model")}});
    return rows;
}

QString TranscriptCleanupSettings::selected() const { return settings_.value(preference).toString(); }

void TranscriptCleanupSettings::setSelected(const QString &key)
{
    if (closing_ || downloading() || registering() || selected() == key)
        return;
    if (!key.isEmpty() && !preset(key) && std::ranges::none_of(catalog_.models, [&](const auto &item) {
            return modelKey(item.id) == key;
        }))
        return;
    settings_.setValue(preference, key);
    download_.watch(cleanupPackage(key));
    error_.clear();
    LFLOG_DEBUG << "Changed Transcript cleanup preference, preset " << bool(preset(key))
                << ", selected " << !key.isEmpty();
    emit changed();
}

bool TranscriptCleanupSettings::presetSelected() const { return preset(selected()) != nullptr; }

bool TranscriptCleanupSettings::downloadAvailable() const
{
    return !closing_ && !registering() && !downloading() && presetSelected() && catalog_.embedded_provider;
}

QString TranscriptCleanupSettings::status() const
{
    const auto key = selected();
    if (key.isEmpty())
        return tr("Select a model to enable formatting in Transcript.");
    if (downloading())
        return progress_ < 0 ? tr("Verifying cleanup model…") : tr("Downloading cleanup model…");
    if (registering())
        return tr("Registering cleanup model…");
    if (ready())
        return tr("Ready to format transcripts");
    if (const auto *value = preset(key)) {
        if (!catalog_.embedded_provider)
            return tr("Model download requires a build with embedded llama.cpp.");
        if (installed_.contains(key))
            return tr("Enable the installed model in Settings → Models or verify and register it again.");
        return tr("Download size %1 MiB").arg(value->size / (1024 * 1024));
    }
    return tr("The selected model is unavailable for private text generation.");
}

std::optional<TranscriptCleanupSelection> TranscriptCleanupSettings::selection() const
{
    const auto key = selected();
    if (key.isEmpty())
        return {};
    const auto *value = preset(key);
    if (value && (!installed_.contains(key) || download_.active()))
        return {};
    const auto id = value ? settings_.value(registrationKey(key)).toString() : key;
    const auto found = std::ranges::find_if(catalog_.models, [&](const auto &item) {
        return modelKey(item.id) == id;
    });
    if (found == catalog_.models.end())
        return {};
    return TranscriptCleanupSelection{found->id, value ? value->prompt : TranscriptCleanupPrompt::General};
}

void TranscriptCleanupSettings::downloadSelected()
{
    if (!downloadAvailable())
        return;
    error_.clear();
    progress_ = 0;
    download_.start();
}

bool TranscriptCleanupSettings::registering() const
{
    const auto &status = download_.status();
    return status && status->state == ModelDownloadStatus::State::Installing;
}

void TranscriptCleanupSettings::cancelDownload() { download_.cancel(); }

} // namespace gloriosus
