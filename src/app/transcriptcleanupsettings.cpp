#include "transcriptcleanupsettings.h"

#include <gloriosus/ieventsource.h>
#include <gloriosus/logging.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QSet>
#include <QCoroFuture>
#include <QtConcurrentRun>
#include <qcoro/core/qcorosignal.h>

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace gloriosus {
namespace {
constexpr auto preference = "voice/cleanupModel";

struct Preset {
    const char *key;
    const char *label;
    TranscriptCleanupPrompt prompt;
    ModelArtifact artifact;
};

const auto &presets()
{
    // Artifact sizes and SHA-256 values are the LFS metadata at these exact revisions.
    static const Preset values[]{
        {"preset/s1-mini", QT_TRANSLATE_NOOP("TranscriptCleanupSettings", "S1-mini by Superwhisper · Q4_K_M"),
            TranscriptCleanupPrompt::Superwhisper,
            {QStringLiteral("s1-mini-q4_k_m.gguf"),
             QUrl(QStringLiteral("https://huggingface.co/superwhisper/s1-mini-GGUF/resolve/34add00a48a2e5d24e5a4ee5405a99620a3a240c/s1-mini-q4_k_m.gguf")),
             484219808, QByteArray::fromHex("3b41ebe2502cbd03e811d5d16b022f5ab551eda58d62597d152f89535003c634")}},
        {"preset/openwhispr", QT_TRANSLATE_NOOP("TranscriptCleanupSettings", "OpenWhispr Cleanup · Text Edit 2B Q4_K_M"),
            TranscriptCleanupPrompt::OpenWhispr,
            {QStringLiteral("openwhispr-text-edit-2b-v1-Q4_K_M.gguf"),
             QUrl(QStringLiteral("https://huggingface.co/OpenWhispr/openwhispr-text-edit-2b-GGUF/resolve/c4bd05d030210d4da0389a15e17e991e0d932c1b/openwhispr-text-edit-2b-v1-Q4_K_M.gguf")),
             1274396960, QByteArray::fromHex("2e5df29a27a68d005b2fc32cc65c879f36b0f3cedf1d38f2e82bc838b6723f98")}}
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
    QSettings &settings, QString directory)
    : service_(service), settings_(settings), directory_(std::move(directory))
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
    connect(&download_, &ModelDownload::progress, this, [this](qint64 bytes, qint64 total) {
        progress_ = total > 0 ? double(bytes) / double(total) : -1;
        emit changed();
    });
    connect(&download_, &ModelDownload::finished, this, &TranscriptCleanupSettings::downloadFinished);
    const auto key = selected();
    LFLOG_DEBUG << "Loaded Transcript cleanup preference, selected " << !key.isEmpty()
                << ", preset " << bool(preset(key)) << ", settings status " << int(settings_.status());
    refreshModels();
}

QCoro::Task<void> TranscriptCleanupSettings::shutdown()
{
    closing_ = true;
    refresh_timer_.stop();
    download_.cancel();
    install_stop_.request_stop();
    while (downloading())
        co_await qCoro(this, &TranscriptCleanupSettings::changed);
    if (install_task_)
        co_await *install_task_;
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
                    const QFileInfo file(directory.filePath(value.artifact.filename));
                    if (file.exists())
                        watch.append(file.absoluteFilePath());
                    if (file.isFile() && file.size() == value.artifact.size)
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
    if (closing_ || downloading() || registering_ || selected() == key)
        return;
    if (!key.isEmpty() && !preset(key) && std::ranges::none_of(catalog_.models, [&](const auto &item) {
            return modelKey(item.id) == key;
        }))
        return;
    settings_.setValue(preference, key);
    error_.clear();
    LFLOG_DEBUG << "Changed Transcript cleanup preference, preset " << bool(preset(key))
                << ", selected " << !key.isEmpty();
    emit changed();
}

bool TranscriptCleanupSettings::presetSelected() const { return preset(selected()) != nullptr; }

bool TranscriptCleanupSettings::downloadAvailable() const
{
    return !closing_ && !registering_ && !downloading() && presetSelected() && catalog_.embedded_provider;
}

QString TranscriptCleanupSettings::status() const
{
    const auto key = selected();
    if (key.isEmpty())
        return tr("Select a model to enable formatting in Transcript.");
    if (downloading())
        return progress_ < 0 ? tr("Verifying cleanup model…") : tr("Downloading cleanup model…");
    if (registering_)
        return tr("Registering cleanup model…");
    if (ready())
        return tr("Ready to format transcripts");
    if (const auto *value = preset(key)) {
        if (!catalog_.embedded_provider)
            return tr("Model download requires a build with embedded llama.cpp.");
        if (installed_.contains(key))
            return tr("Enable the installed model in Settings → Models or verify and register it again.");
        return tr("Download size %1 MiB").arg(value->artifact.size / (1024 * 1024));
    }
    return tr("The selected model is unavailable for private text generation.");
}

std::optional<TranscriptCleanupSelection> TranscriptCleanupSettings::selection() const
{
    const auto key = selected();
    if (key.isEmpty())
        return {};
    const auto *value = preset(key);
    if (value && (!installed_.contains(key) || transfer_ == key))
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
    const auto key = selected();
    const auto *value = preset(key);
    error_.clear();
    progress_ = 0;
    if (download_.start(directory_, value->artifact)) {
        transfer_ = key;
        LFLOG_DEBUG << "Started verified cleanup model download " << value->artifact.filename.toStdString();
        emit changed();
    }
}

void TranscriptCleanupSettings::cancelDownload() { download_.cancel(); }

void TranscriptCleanupSettings::downloadFinished(bool installed, QString error)
{
    if (closing_ || !installed) {
        transfer_.clear();
        error_ = std::move(error);
        refreshModels();
        emit changed();
        return;
    }
    install_stop_ = std::stop_source{};
    install_task_.emplace(registerDownloaded(transfer_));
}

QCoro::Task<void> TranscriptCleanupSettings::registerDownloaded(QString key)
{
    const auto *value = preset(key);
    registering_ = true;
    emit changed();
    try {
        const auto model = co_await service_.registerDownload(QDir(directory_).filePath(value->artifact.filename),
            install_stop_.get_token());
        if (!model.provider.isValid())
            throw std::runtime_error("No cleanup model registration was returned.");
        settings_.setValue(registrationKey(key), modelKey(model));
        LFLOG_DEBUG << "Registered verified managed cleanup model " << value->artifact.filename.toStdString();
    } catch (const std::exception &error) {
        LFLOG_WARN << "Cleanup model registration failed: " << error.what();
        if (!closing_)
            error_ = tr("Could not register the downloaded cleanup model. See the log for details.");
    }
    registering_ = false;
    transfer_.clear();
    refreshModels();
    emit changed();
}

} // namespace gloriosus
