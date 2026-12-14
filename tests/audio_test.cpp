#include "local_transcriber.h"
#include "microphone_recorder.h"
#include "model_download.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFileInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>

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
    const WhisperWeights asset{{}, {}, weights.size(), QCryptographicHash::hash(weights, QCryptographicHash::Sha256)};
    std::vector<int> progress;
    expect(verifyWhisperWeights(file, asset, {}, [&](int percent) { progress.push_back(percent); }),
        "Verification fixture did not pass.");
    expect(progress == std::vector<int>({0, 25, 50, 75, 100}),
        "Model verification did not report progress by bytes checked.");
    progress.clear();
    std::stop_source stop;
    const bool verified = verifyWhisperWeights(file, asset, stop.get_token(), [&](int percent) {
        progress.push_back(percent);
        if (percent == 25)
            stop.request_stop();
    });
    expect(!verified && progress == std::vector<int>({0, 25}),
        "Cancelled verification continued reporting progress.");
}

void check_download()
{
    QTemporaryDir directory;
    expect(directory.isValid(), "Cannot create model directory.");
    QTcpServer server;
    expect(server.listen(QHostAddress::LocalHost), "Cannot start model server fixture.");
    QEventLoop loop;
    ModelDownload download;
    const QByteArray weights("sample model data");
    const auto hash = QCryptographicHash::hash(weights, QCryptographicHash::Sha256);
    const WhisperWeights asset{QStringLiteral("fixture.bin"),
        QUrl(QStringLiteral("http://127.0.0.1:%1/weights").arg(server.serverPort())), weights.size(), hash};

    QByteArray request;
    QByteArray response;
    const auto connection = QObject::connect(&server, &QTcpServer::newConnection, &loop, [&] {
        auto *socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
            request += socket->readAll();
            if (!request.contains("\r\n\r\n"))
                return;
            socket->write(response);
            if (!response.endsWith("hold"))
                socket->disconnectFromHost();
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });

    bool installed = false;
    bool done = false;
    QString error;
    QObject::connect(&download, &ModelDownload::finished, &loop, [&](bool success, QString diagnostic) {
        installed = success;
        error = std::move(diagnostic);
        done = true;
        loop.quit();
    });
    const auto run = [&] {
        request.clear();
        done = false;
        expect(download.start(directory.path(), asset), "Cannot start model transfer.");
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(4000);
        loop.exec();
        expect(done, "Model transfer did not complete.");
    };
    const auto part_path = directory.filePath("fixture.bin.part");
    const auto final_path = directory.filePath("fixture.bin");
    const auto seed_partial = [&] {
        QFile partial(part_path);
        expect(partial.open(QIODevice::WriteOnly | QIODevice::Truncate) && partial.write(weights.first(4)) == 4,
            "Cannot seed a partial model file.");
    };

    // No HTTP range support: safely reset the partial file and install the full body.
    seed_partial();
    response = "HTTP/1.1 200 OK\r\nContent-Length: 17\r\nConnection: close\r\n\r\n" + weights;
    run();
    expect(installed && request.toLower().contains("range: bytes=4-") && !QFile::exists(part_path),
        "Full response did not replace an ignored range request.");
    expect(QFile::remove(final_path), "Cannot reset verified model fixture.");

    // A real 206 only appends after validating Content-Range.
    seed_partial();
    response = "HTTP/1.1 206 Partial Content\r\nContent-Length: 13\r\n"
        "Content-Range: bytes 4-16/17\r\nConnection: close\r\n\r\n" + weights.sliced(4);
    run();
    expect(installed && QFile::exists(final_path) && !QFile::exists(part_path),
        "Valid range did not resume and install the model.");
    QFile verified(final_path);
    expect(verifyWhisperWeights(verified, asset, {}) && verified.pos() == 0,
        "The verified installed model is not ready to load.");
    verified.close();
    expect(QFile::remove(final_path), "Cannot remove verified model fixture.");

    seed_partial();
    response = "HTTP/1.1 206 Partial Content\r\nContent-Length: 13\r\n"
        "Content-Range: bytes 5-17/18\r\nConnection: close\r\n\r\n" + weights.sliced(4);
    run();
    expect(!installed && !error.isEmpty() && QFileInfo(part_path).size() == 4,
        "Invalid range modified the resumable prefix.");

    response = "HTTP/1.1 200 OK\r\nContent-Length: 17\r\nConnection: close\r\n\r\n" + QByteArray(17, 'x');
    run();
    expect(!installed && !error.isEmpty() && !QFile::exists(final_path) && !QFile::exists(part_path),
        "A model with the wrong checksum was retained.");

    response = "HTTP/1.1 200 OK\r\nContent-Length: 17\r\n\r\nhold";
    QTimer canceller;
    QObject::connect(&canceller, &QTimer::timeout, &loop, [&] {
        if (QFileInfo(part_path).size() == 4)
            download.cancel();
    });
    // Take existing bytes out of the IO buffer before stopping the request.
    canceller.start(10);
    run();
    expect(!installed && error.isEmpty() && QFileInfo(part_path).size() == 4,
        "Cancelling did not keep the partial download for resume.");
    QObject::disconnect(connection);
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
        check_download();
    } catch (const std::exception &error) {
        qCritical("%s", error.what());
        return 1;
    }
    return 0;
}
