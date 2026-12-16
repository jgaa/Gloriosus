#include "model_download.h"

#include <QCryptographicHash>
#include <QFile>
#include <gloriosus/pinnedmodels.h>

namespace gloriosus {

bool verifyModelArtifact(QFile &file, const ModelArtifact &weights, std::stop_token stop,
    const std::function<void(int)> &progress)
{
    if ((!file.isOpen() && !file.open(QIODevice::ReadOnly)) ||
        (weights.size >= 0 && file.size() != weights.size) || !file.seek(0))
        return false;
    if (stop.stop_requested() || (weights.sha256.isEmpty() && weights.git_blob_sha1.isEmpty()))
        return !stop.stop_requested();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QCryptographicHash git_hash(QCryptographicHash::Sha1);
    QByteArray block(1024 * 1024, Qt::Uninitialized);
    const auto total = file.size();
    if (!weights.git_blob_sha1.isEmpty())
        git_hash.addData("blob " + QByteArray::number(total) + '\0');
    qint64 remaining = total;
    int last_percent = 0;
    if (progress && !stop.stop_requested())
        progress(last_percent);
    while (remaining > 0 && !stop.stop_requested()) {
        const auto size = file.read(block.data(), std::min<qint64>(remaining, block.size()));
        if (size <= 0)
            return false;
        if (!weights.sha256.isEmpty())
            hash.addData(QByteArrayView(block.data(), size));
        if (!weights.git_blob_sha1.isEmpty())
            git_hash.addData(QByteArrayView(block.data(), size));
        remaining -= size;
        if (progress && !stop.stop_requested()) {
            const int percent = int(100.0 * double(total - remaining) / double(total));
            if (percent > last_percent) {
                last_percent = percent;
                progress(percent);
            }
        }
    }
    return !stop.stop_requested() && (weights.sha256.isEmpty() || hash.result() == weights.sha256) &&
        (weights.git_blob_sha1.isEmpty() || git_hash.result() == weights.git_blob_sha1) && file.seek(0);
}

ModelArtifact whisperWeights(WhisperModel model)
{
    struct Entry {
        const char *filename;
        qint64 size;
        const char *sha256;
    };
    // SHA-256 values are the Git LFS object IDs in ggerganov/whisper.cpp.
    static constexpr Entry catalog[]{
        {"ggml-small.bin", 487601967, "1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b"},
        {"ggml-medium.bin", 1533763059, "6c14d5adee5f86394037b4e4e8b59f1673b6cee10e3cf0b11bbdbee79c156208"},
        {"ggml-large-v3.bin", 3095033483, "64d182b440b98d5203c4f9bd541544d84c605196c4f7b845dfa11fb23594d1e2"}
    };
    const auto &entry = catalog[static_cast<int>(model)];
    const auto filename = QString::fromLatin1(entry.filename);
    return {filename, QUrl(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/")
            + QLatin1String(whisper_weights_revision) + u'/' + filename),
        entry.size, QByteArray::fromHex(entry.sha256)};
}

} // namespace gloriosus
