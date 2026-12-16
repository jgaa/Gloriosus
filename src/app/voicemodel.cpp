#include "voicemodel.h"

#include <gloriosus/pinnedmodels.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPermissions>
#include <qcoro/core/qcorosignal.h>

#include <algorithm>

namespace gloriosus {
namespace {
constexpr int max_model_index = int(WhisperModel::Large);
QVariant languageRow(const QString &code, const QString &name)
{
    return QVariantMap{{"code", code}, {"name", name}};
}
}

VoiceModel::VoiceModel(QSettings &settings, QString modelDirectory, MicrophoneLease *lease,
    IModelHub *hub, IEventSource *events)
    : settings_(settings), directory_(std::move(modelDirectory)), transcriber_(directory_),
      download_(hub, events), lease_(lease)
{
    for (const auto &[code, name] : whisperLanguages())
        languages_.append(languageRow(code, name));

    connect(&media_, &QMediaDevices::audioInputsChanged, this, &VoiceModel::devicesChanged);
    connect(&microphone_, &MicrophoneRecorder::updated, this, &VoiceModel::recordingUpdated);
    connect(&microphone_, &MicrophoneRecorder::failed, this,
        [this](const QString &error) { setState(Failed, error); });
    connect(&download_, &PinnedModelDownload::changed, this, [this] {
        const auto &status = download_.status();
        progress_ = status && status->state == ModelDownloadStatus::State::Verifying ? -1.0 :
            (status && status->bytes_total.value_or(0) > 0
                ? double(status->bytes_received) / double(*status->bytes_total) : 0.0);
        download_error_ = download_.error();
        emit downloadChanged();
        if (!downloading()) {
            download_from_dictation_ = false;
            if (state_ == WaitingForModel) {
                if (status && status->state == ModelDownloadStatus::State::Installed && modelInstalled())
                    beginCapture();
                else
                    setState(NeedsModel);
            }
        }
    });
    download_.watch(whisperPackage(WhisperModel(selectedModel())));
}

QCoro::Task<void> VoiceModel::shutdown()
{
    download_from_dictation_ = false;
    cancel();
    while (inference_active_)
        co_await qCoro(this, &VoiceModel::stateChanged);
    co_await download_.shutdown();
}

void VoiceModel::setPreference(const QString &key, const QVariant &value)
{
    settings_.setValue(QStringLiteral("voice/") + key, value);
    emit preferencesChanged();
}

bool VoiceModel::enabled() const
{
    return settings_.value("voice/enabled", true).toBool();
}

void VoiceModel::setEnabled(bool value)
{
    if (!value) {
        cancel();
        cancelDownload();
    }
    setPreference("enabled", value);
}

QVariantList VoiceModel::models() const
{
    return {tr("Small (488 MB)"), tr("Medium (1.53 GB)"), tr("Large v3 (3.10 GB)")};
}

int VoiceModel::selectedModel() const
{
    return std::clamp(settings_.value("voice/model", 0).toInt(), 0, max_model_index);
}

void VoiceModel::setSelectedModel(int index)
{
    if (state_ != Idle || downloading() || index < 0 || index > max_model_index)
        return;
    download_error_.clear();
    setPreference("model", index);
    download_.watch(whisperPackage(WhisperModel(index)));
    emit downloadChanged();
}

bool VoiceModel::modelInstalled() const
{
    const auto weights = whisperWeights(WhisperModel(selectedModel()));
    const QFileInfo file(QDir(directory_).filePath(weights.filename));
    return file.isFile() && file.size() == weights.size;
}

bool VoiceModel::gpuEnabled() const
{
    return settings_.value("voice/gpuEnabled", true).toBool();
}

void VoiceModel::setGpuEnabled(bool value)
{
    setPreference("gpuEnabled", value);
}

QVariantMap VoiceModel::offlineWhisper() const
{
    const OfflineWhisperOptions defaults;
    QVariantMap options{{"vocabularyHints", defaults.vocabulary_hints}, {"beamSearch", defaults.beam_search},
        {"carryInitialPrompt", defaults.carry_initial_prompt}, {"decoderContext", defaults.decoder_context},
        {"tokenTimestamps", defaults.token_timestamps}, {"flashAttention", defaults.flash_attention},
        {"diagnosticLogging", defaults.diagnostic_logging}};
    for (auto it = options.begin(); it != options.end(); ++it)
        it.value() = settings_.value(QStringLiteral("voice/offlineWhisper/") + it.key(), it.value()).toBool();
    options.insert("backend", std::clamp(settings_.value("voice/offlineWhisper/backend", 0).toInt(), 0, 2));
    return options;
}

void VoiceModel::setOfflineWhisper(QString key, QVariant value)
{
    if (offlineWhisper().contains(key))
        setPreference(QStringLiteral("offlineWhisper/") + key, value);
}

void VoiceModel::resetOfflineWhisper()
{
    settings_.remove("voice/offlineWhisper");
    emit preferencesChanged();
}

bool VoiceModel::offlineGpuEnabled() const
{
    const auto backend = offlineWhisper().value("backend").toInt();
    return backend == 0 ? gpuEnabled() : backend == 2;
}

OfflineWhisperOptions VoiceModel::offlineWhisperOptions() const
{
    const auto options = offlineWhisper();
    return {.vocabulary_hints = options.value("vocabularyHints").toBool(),
        .beam_search = options.value("beamSearch").toBool(),
        .carry_initial_prompt = options.value("carryInitialPrompt").toBool(),
        .decoder_context = options.value("decoderContext").toBool(),
        .token_timestamps = options.value("tokenTimestamps").toBool(),
        .flash_attention = options.value("flashAttention").toBool(),
        .diagnostic_logging = options.value("diagnosticLogging").toBool()};
}

bool VoiceModel::verifyModelOnUse() const
{
    return settings_.value("voice/verifyModelOnUse", false).toBool();
}

void VoiceModel::setVerifyModelOnUse(bool value)
{
    setPreference("verifyModelOnUse", value);
}

QVariantList VoiceModel::devices() const
{
    QVariantList devices{QVariantMap{{"id", QString()}, {"name", tr("System default")}}};
    const auto selected = inputDevice();
    bool found = selected.isEmpty();
    for (const auto &device : QMediaDevices::audioInputs()) {
        const auto id = QString::fromLatin1(device.id().toHex());
        found |= id == selected;
        devices.append(QVariantMap{{"id", id}, {"name", device.description()}});
    }
    if (!found)
        devices.append(QVariantMap{{"id", selected}, {"name", tr("Selected microphone (unavailable)")}});
    return devices;
}

QString VoiceModel::inputDevice() const
{
    return settings_.value("voice/device").toString();
}

void VoiceModel::setInputDevice(QString id)
{
    if (id.isEmpty() || std::ranges::any_of(QMediaDevices::audioInputs(),
            [&id](const QAudioDevice &device) { return device.id().toHex() == id.toLatin1(); }))
        setPreference("device", id);
}

QStringList VoiceModel::languageCodes() const
{
    return settings_.value("voice/languages", QStringList{QStringLiteral("en")}).toStringList();
}

QVariantList VoiceModel::enabledLanguages() const
{
    QVariantList result{languageRow({}, tr("Auto (detect language)"))};
    const auto codes = languageCodes();
    for (const auto &language : languages_) {
        if (codes.contains(language.toMap().value("code").toString()))
            result.append(language);
    }
    return result;
}

void VoiceModel::setLanguageCodes(QStringList codes)
{
    QStringList enabled;
    for (const auto &language : languages_) {
        const auto code = language.toMap().value("code").toString();
        if (codes.contains(code))
            enabled.append(code);
    }
    setPreference("languages", enabled);
}

QString VoiceModel::defaultLanguage() const
{
    auto code = settings_.value("voice/language").toString();
    return languageCodes().contains(code) ? code : QString();
}

void VoiceModel::setDefaultLanguage(QString code)
{
    if (code.isEmpty() || languageCodes().contains(code))
        setPreference("language", code);
}

QString VoiceModel::knownPhrases() const
{
    return settings_.value("voice/knownPhrases").toString();
}

void VoiceModel::setKnownPhrases(QString phrases)
{
    setPreference("knownPhrases", phrases.left(4096));
}

QString VoiceModel::transcriptionStatus() const
{
    using Stage = TranscriptionProgress::Stage;
    const auto [stage, percent] = transcription_progress_;
    switch (stage) {
    case Stage::VerifyingModel:
        return percent < 0 ? tr("Checking Whisper model…") : tr("Checking Whisper model… %1%").arg(percent);
    case Stage::LoadingModel:
        return percent < 0 ? tr("Loading Whisper model…") : tr("Loading Whisper model… %1%").arg(percent);
    case Stage::Transcribing:
        return percent < 0 ? tr("Transcribing on this device…") : tr("Transcribing on this device… %1%").arg(percent);
    }
    return {};
}

void VoiceModel::setState(State state, QString error)
{
    if (lease_ && state != Recording)
        lease_->release(this);
    state_ = state;
    error_ = std::move(error);
    emit stateChanged();
    emit recordingUpdated();
}

void VoiceModel::downloadModel()
{
    if (!enabled() || downloading())
        return;
    progress_ = 0.0;
    download_error_.clear();
    download_.start();
    emit downloadChanged();
}

void VoiceModel::cancelDownload()
{
    download_.cancel();
}

void VoiceModel::begin()
{
    if (!enabled() || !available())
        return;
    if (downloading())
        setState(WaitingForModel);
    else if (!modelInstalled())
        setState(NeedsModel);
    else
        beginCapture();
}

void VoiceModel::downloadForDictation()
{
    if (state_ != NeedsModel || !enabled())
        return;
    download_from_dictation_ = !downloading();
    setState(WaitingForModel);
    downloadModel();
}

void VoiceModel::beginCapture()
{
    const QMicrophonePermission permission;
    switch (qApp->checkPermission(permission)) {
    case Qt::PermissionStatus::Undetermined: {
        setState(RequestingPermission);
        const auto generation = ++permission_generation_;
        qApp->requestPermission(permission, this, [this, generation](const QPermission &result) {
            if (state_ != RequestingPermission || generation != permission_generation_)
                return;
            if (result.status() == Qt::PermissionStatus::Granted)
                beginCapture();
            else
                setState(Failed, tr("Microphone permission was denied."));
        });
        return;
    }
    case Qt::PermissionStatus::Denied:
        setState(Failed, tr("Microphone permission is denied. Check your system settings."));
        return;
    case Qt::PermissionStatus::Granted:
        break;
    }

    const auto selected = selectedInput();
    if (selected.isNull() && !inputDevice().isEmpty()) {
        setState(Failed, tr("The selected microphone is unavailable. Choose a device in Settings → Voice."));
        return;
    }
    if (lease_ && !lease_->acquire(this)) {
        setState(Failed, tr("Transcript is using the microphone."));
        return;
    }
    if (microphone_.start(selected))
        setState(Recording);
}

QAudioDevice VoiceModel::selectedInput() const
{
    const auto id = QByteArray::fromHex(inputDevice().toLatin1());
    if (id.isEmpty())
        return QMediaDevices::defaultAudioInput();
    const auto inputs = QMediaDevices::audioInputs();
    const auto found = std::ranges::find(inputs, id, &QAudioDevice::id);
    return found == inputs.end() ? QAudioDevice{} : *found;
}

TranscriptionOptions VoiceModel::transcriptionOptions(QString language) const
{
    TranscriptionOptions options;
    options.verify_model_on_use = verifyModelOnUse();
    options.use_gpu = gpuEnabled();
    if (languageCodes().contains(language))
        options.language = std::move(language);
    for (const auto &line : knownPhrases().split(u'\n')) {
        auto phrase = line.trimmed();
        if (!phrase.isEmpty())
            options.known_words_and_phrases.append(std::move(phrase));
    }
    return options;
}

void VoiceModel::togglePause()
{
    if (state_ == Recording)
        microphone_.togglePause();
}

void VoiceModel::finish(QString language)
{
    if (state_ != Recording)
        return;
    auto samples = microphone_.finish();
    auto options = transcriptionOptions(std::move(language));
    inference_stop_ = std::stop_source{};
    inference_active_ = true;
    transcription_progress_ = {options.verify_model_on_use ? TranscriptionProgress::Stage::VerifyingModel
        : TranscriptionProgress::Stage::LoadingModel, -1};
    emit transcriptionProgressChanged();
    setState(Transcribing);
    recognize(std::move(samples), std::move(options));
}

QCoro::Task<void> VoiceModel::recognize(std::vector<float> samples, TranscriptionOptions options)
{
    TranscriptionResult result;
    try {
        const auto stop = inference_stop_.get_token();
        result = co_await transcriber_.transcribe(WhisperModel(selectedModel()), std::move(samples),
            std::move(options), stop, [this, stop](TranscriptionProgress progress) {
                QMetaObject::invokeMethod(this, [this, stop, progress] {
                    if (state_ != Transcribing || stop.stop_requested() || stop != inference_stop_.get_token())
                        return;
                    transcription_progress_ = progress;
                    emit transcriptionProgressChanged();
                }, Qt::QueuedConnection);
            });
    } catch (const std::exception &) {
        result.error = tr("Local transcription failed. Check available memory.");
    }
    inference_active_ = false;
    if (inference_stop_.stop_requested()) {
        emit stateChanged();
        co_return;
    }
    if (!result.error.isEmpty()) {
        setState(Failed, std::move(result.error));
        co_return;
    }
    QString text;
    for (const auto &segment : result.transcript.segments) {
        if (!text.isEmpty())
            text += u' ';
        text += segment.text.trimmed();
    }
    if (text.trimmed().isEmpty()) {
        setState(Failed, tr("No speech was recognized."));
        co_return;
    }
    setState(Idle);
    emit transcribed(text.trimmed());
}

void VoiceModel::cancel()
{
    if (download_from_dictation_)
        cancelDownload();
    download_from_dictation_ = false;
    if (inference_active_)
        inference_stop_.request_stop();
    microphone_.cancel();
    setState(Idle);
}

} // namespace gloriosus
