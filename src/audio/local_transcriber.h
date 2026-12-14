#pragma once

#include <gloriosus/audio.h>

#include <QFile>
#include <QThreadPool>
#include <QUrl>

namespace gloriosus {

struct WhisperWeights {
    QString filename;
    QUrl url;
    qint64 size;
    QByteArray sha256;
};

WhisperWeights whisperWeights(WhisperModel model);
QList<std::pair<QString, QString>> whisperLanguages();
bool verifyWhisperWeights(QFile &file, const WhisperWeights &weights, std::stop_token stop,
    const std::function<void(int)> &progress = {});

class LocalTranscriber final : public ITranscriber {
public:
    explicit LocalTranscriber(QString directory);
    QCoro::Task<TranscriptionResult> transcribe(WhisperModel model, std::vector<float> samples,
        TranscriptionOptions options, std::stop_token stop = {},
        TranscriptionProgressCallback progress = {}) override;

private:
    QString directory_;
    QThreadPool worker_;
};

} // namespace gloriosus
