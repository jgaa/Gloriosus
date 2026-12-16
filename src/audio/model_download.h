#pragma once

#include <gloriosus/audio.h>
#include <QUrl>

#include <functional>
#include <stop_token>

class QFile;

namespace gloriosus {

struct ModelArtifact {
    QString filename;
    QUrl url;
    qint64 size;
    QByteArray sha256;
    QByteArray git_blob_sha1;
};

bool verifyModelArtifact(QFile &file, const ModelArtifact &artifact, std::stop_token stop,
    const std::function<void(int)> &progress = {});

ModelArtifact whisperWeights(WhisperModel model);

} // namespace gloriosus
