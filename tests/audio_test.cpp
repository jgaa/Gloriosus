#include "local_transcriber.h"
#include "microphone_recorder.h"
#include "model_download.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QTemporaryFile>

#include <cmath>
#include <stdexcept>

using namespace gloriosus;

namespace {

void expect(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error(description);
}

void check_pcm()
{
    QAudioFormat stereo;
    stereo.setSampleFormat(QAudioFormat::Int16);
    stereo.setSampleRate(48000);
    stereo.setChannelCount(2);
    MicrophonePcm pcm(stereo);
    const qint16 frames[]{8192, 24576, 8192, 24576, 8192, 24576};
    const auto *bytes = reinterpret_cast<const char *>(frames);
    pcm.append(QByteArrayView(bytes, 5));
    const auto peak = pcm.append(QByteArrayView(bytes + 5, sizeof(frames) - 5));
    expect(pcm.samples().size() == 1 && std::abs(pcm.samples().front() - 0.5f) < 0.001f,
        "48 kHz stereo did not downmix and resample across incomplete frames.");
    expect(std::abs(peak - 0.75f) < 0.001f, "The signal meter did not see the strongest channel.");
    expect(pcm.take().size() == 1, "The recorder could not transfer PCM ownership.");
}

void check_verification_progress()
{
    QTemporaryFile file;
    const QByteArray weights(4 * 1024 * 1024, 'x');
    expect(file.open() && file.write(weights) == weights.size() && file.flush(),
        "Cannot create model verification fixture.");
    const ModelArtifact asset{{}, {}, weights.size(), QCryptographicHash::hash(weights, QCryptographicHash::Sha256)};
    std::vector<int> progress;
    expect(verifyModelArtifact(file, asset, {}, [&](int percent) { progress.push_back(percent); }),
        "Verification fixture did not pass.");
    expect(progress == std::vector<int>({0, 25, 50, 75, 100}),
        "Model verification did not report progress by bytes checked.");
    progress.clear();
    std::stop_source stop;
    const bool verified = verifyModelArtifact(file, asset, stop.get_token(), [&](int percent) {
        progress.push_back(percent);
        if (percent == 25)
            stop.request_stop();
    });
    expect(!verified && progress == std::vector<int>({0, 25}),
        "Cancelled verification continued reporting progress.");
}

}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    try {
        check_pcm();
        const auto languages = whisperLanguages();
        expect(languages.size() >= 99 && languages.contains({QStringLiteral("en"), QStringLiteral("English")}),
            "Language choices are not populated from Whisper.");
        check_verification_progress();
    } catch (const std::exception &error) {
        qCritical("%s", error.what());
        return 1;
    }
    return 0;
}
