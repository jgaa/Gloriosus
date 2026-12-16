#pragma once

#include "local_transcriber.h"
#include "microphone_recorder.h"
#include "pinnedmodeldownload.h"

#include <QMediaDevices>
#include <QSettings>
#include <QVariantList>
#include <QVariantMap>

namespace gloriosus {

class VoiceModel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY preferencesChanged)
    Q_PROPERTY(QVariantList models READ models CONSTANT)
    Q_PROPERTY(int selectedModel READ selectedModel WRITE setSelectedModel NOTIFY preferencesChanged)
    Q_PROPERTY(bool modelInstalled READ modelInstalled NOTIFY downloadChanged)
    Q_PROPERTY(bool gpuEnabled READ gpuEnabled WRITE setGpuEnabled NOTIFY preferencesChanged)
    Q_PROPERTY(QVariantMap offlineWhisper READ offlineWhisper NOTIFY preferencesChanged)
    Q_PROPERTY(bool verifyModelOnUse READ verifyModelOnUse WRITE setVerifyModelOnUse NOTIFY preferencesChanged)
    Q_PROPERTY(bool downloading READ downloading NOTIFY downloadChanged)
    Q_PROPERTY(double downloadProgress READ downloadProgress NOTIFY downloadChanged)
    Q_PROPERTY(QString downloadError READ downloadError NOTIFY downloadChanged)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)
    Q_PROPERTY(QString inputDevice READ inputDevice WRITE setInputDevice NOTIFY preferencesChanged)
    Q_PROPERTY(QVariantList languages READ languages CONSTANT)
    Q_PROPERTY(QVariantList enabledLanguages READ enabledLanguages NOTIFY preferencesChanged)
    Q_PROPERTY(QStringList languageCodes READ languageCodes NOTIFY preferencesChanged)
    Q_PROPERTY(QString defaultLanguage READ defaultLanguage WRITE setDefaultLanguage NOTIFY preferencesChanged)
    Q_PROPERTY(QString knownPhrases READ knownPhrases WRITE setKnownPhrases NOTIFY preferencesChanged)
    Q_PROPERTY(QString transcriptionStatus READ transcriptionStatus NOTIFY transcriptionProgressChanged)
    Q_PROPERTY(int transcriptionPercent READ transcriptionPercent NOTIFY transcriptionProgressChanged)
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged)
    Q_PROPERTY(bool paused READ paused NOTIFY recordingUpdated)
    Q_PROPERTY(bool atLimit READ atLimit NOTIFY recordingUpdated)
    Q_PROPERTY(int seconds READ seconds NOTIFY recordingUpdated)
    Q_PROPERTY(float level READ level NOTIFY recordingUpdated)

public:
    enum State { Idle, NeedsModel, WaitingForModel, RequestingPermission, Recording, Transcribing, Failed };
    Q_ENUM(State)

    VoiceModel(QSettings &settings, QString modelDirectory, MicrophoneLease *lease = nullptr,
        IModelHub *hub = nullptr, IEventSource *events = nullptr);
    QAudioDevice selectedInput() const;
    TranscriptionOptions transcriptionOptions(QString language) const;
    OfflineWhisperOptions offlineWhisperOptions() const;
    bool offlineGpuEnabled() const;
    QVariantMap offlineWhisper() const;
    Q_INVOKABLE void setOfflineWhisper(QString key, QVariant value);
    Q_INVOKABLE void resetOfflineWhisper();
    LocalTranscriber &localTranscriber() { return transcriber_; }
    QString modelDirectory() const { return directory_; }
    QCoro::Task<void> shutdown();

    bool enabled() const;
    void setEnabled(bool value);
    QVariantList models() const;
    int selectedModel() const;
    void setSelectedModel(int index);
    bool modelInstalled() const;
    bool gpuEnabled() const;
    void setGpuEnabled(bool value);
    bool verifyModelOnUse() const;
    void setVerifyModelOnUse(bool value);
    bool downloading() const { return download_.active(); }
    double downloadProgress() const { return progress_; }
    QString downloadError() const { return download_error_; }
    QVariantList devices() const;
    QString inputDevice() const;
    void setInputDevice(QString id);
    QVariantList languages() const { return languages_; }
    QVariantList enabledLanguages() const;
    QStringList languageCodes() const;
    Q_INVOKABLE void setLanguageCodes(QStringList codes);
    QString defaultLanguage() const;
    void setDefaultLanguage(QString code);
    QString knownPhrases() const;
    void setKnownPhrases(QString phrases);
    QString transcriptionStatus() const;
    int transcriptionPercent() const { return transcription_progress_.percent; }
    State state() const { return state_; }
    bool available() const { return state_ == Idle && !inference_active_; }
    QString error() const { return error_; }
    bool paused() const { return microphone_.paused(); }
    bool atLimit() const { return microphone_.atLimit(); }
    int seconds() const { return microphone_.seconds(); }
    float level() const { return microphone_.level(); }

    Q_INVOKABLE void downloadModel();
    Q_INVOKABLE void cancelDownload();
    Q_INVOKABLE void begin();
    Q_INVOKABLE void downloadForDictation();
    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void finish(QString language);
    Q_INVOKABLE void cancel();

signals:
    void preferencesChanged();
    void devicesChanged();
    void downloadChanged();
    void stateChanged();
    void transcriptionProgressChanged();
    void recordingUpdated();
    void transcribed(QString text);

private:
    void setPreference(const QString &key, const QVariant &value);
    void beginCapture();
    void setState(State state, QString error = {});
    QCoro::Task<void> recognize(std::vector<float> samples, TranscriptionOptions options);

    QSettings &settings_;
    QString directory_;
    LocalTranscriber transcriber_;
    PinnedModelDownload download_;
    QMediaDevices media_;
    MicrophoneRecorder microphone_;
    MicrophoneLease *lease_;
    QVariantList languages_;
    State state_ = Idle;
    TranscriptionProgress transcription_progress_;
    QString error_;
    QString download_error_;
    double progress_ = 0.0;
    bool download_from_dictation_ = false;
    bool inference_active_ = false;
    std::stop_source inference_stop_;
    quint64 permission_generation_ = 0;
};

} // namespace gloriosus
