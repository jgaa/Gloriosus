#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

#include <iostream>

namespace {

bool launch(const QString &program, QStringList args, const QString &root,
            const QProcessEnvironment &environment, bool append = false)
{
    const QDir profile(root);
    if (!QDir().mkpath(profile.filePath("config")) || !QDir().mkpath(profile.filePath("data/logs")))
        return false;
    {
        QFile settings(profile.filePath("config/preferences.ini"));
        QByteArray content = "[logging]\nconsoleLevel=off\nfileLevel=debug\nfilePath=startup.log\n";
        if (append)
            content += "truncateFile=false\n";
        if (!settings.open(QIODevice::WriteOnly) || settings.write(content) != content.size() ||
            !settings.flush())
            return false;
    }

    const QByteArray previous_log = "previous log entry\n";
    QFile log(profile.filePath("data/logs/startup.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Truncate) || log.write(previous_log) != previous_log.size())
        return false;
    log.close();

    QProcess process;
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, args);
    if (!process.waitForStarted(2000))
        return false;

    QElapsedTimer timer;
    timer.start();
    bool loaded = false;
    bool previous_log_preserved = false;
    while (process.state() != QProcess::NotRunning && timer.elapsed() < 5000) {
        if (log.open(QIODevice::ReadOnly)) {
            const auto contents = log.readAll();
            loaded = contents.contains("Application window loaded");
            previous_log_preserved = contents.startsWith(previous_log);
            log.close();
            if (loaded)
                break;
        }
        process.waitForFinished(50);
    }
    if (process.state() != QProcess::NotRunning) {
        process.terminate();
        if (!process.waitForFinished(1000)) {
            process.kill();
            process.waitForFinished(1000);
        }
    }
    if (profile.exists("data/whisper")) {
        std::cerr << "Starting the app created a model download directory without a user request\n";
        return false;
    }
    if (!loaded || !profile.exists("data/gloriosus.sqlite3")) {
        std::cerr << "Profile startup failed\n" << process.readAll().toStdString();
        return false;
    }
    if (previous_log_preserved != append) {
        std::cerr << "Unexpected log file mode at startup\n";
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 2)
        return 1;
    const QString program = app.arguments().at(1);
    const QTemporaryDir directory;
    if (!directory.isValid())
        return 1;

    auto environment = QProcessEnvironment::systemEnvironment();
    const auto explicit_root = directory.filePath("explicit");
    if (!launch(program, {"--profile", explicit_root}, explicit_root, environment) ||
        !launch(program, {"--profile", explicit_root}, explicit_root, environment, true))
        return 1;

#ifdef Q_OS_LINUX
    // Keep named profiles wholly inside the temporary test directory.
    const auto data_home = directory.filePath("xdg-data");
    environment.insert("XDG_DATA_HOME", data_home);
    const auto named_root = QDir(data_home).filePath("Gloriosus/Gloriosus/profiles");
    if (!launch(program, {"-p", "one"}, QDir(named_root).filePath("one"), environment) ||
        !launch(program, {"--profile=two"}, QDir(named_root).filePath("two"), environment) ||
        QFile::exists(QDir(data_home).filePath("Gloriosus/Gloriosus/gloriosus.sqlite3")))
        return 1;
#endif
    return 0;
}
