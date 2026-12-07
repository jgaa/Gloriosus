#include "logmodel.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>

#include <gloriosus/logging.h>

#include <iostream>
#include <thread>

namespace {

bool expect(bool condition, const char *description)
{
    if (!condition)
        std::cerr << description << '\n';
    return condition;
}

void waitForFlush(const LogModel &model)
{
    QEventLoop loop;
    QObject::connect(&model, &QAbstractItemModel::rowsInserted, &loop, &QEventLoop::quit);
    QTimer::singleShot(1000, &loop, &QEventLoop::quit);
    loop.exec();
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    LogModel model;
    auto &logger = logfault::LogManager::Instance();
    logger.AddHandler(model.makeHandler(logfault::LogLevel::INFO));

    LFLOG_DEBUG << "Filtered debug message";
    std::thread producer([] {
        for (int i = 0; i <= LogModel::capacity; ++i)
            LFLOG_INFO << "event " << i;
    });
    producer.join();
    waitForFlush(model);

    const auto entry = [&model](int row) {
        return model.data(model.index(row, 0), Qt::DisplayRole).toString();
    };
    if (!expect(model.rowCount() == LogModel::capacity, "Worker burst must be capped")
        || !expect(entry(0).endsWith("event 1"), "Oldest pending entry must be evicted")
        || !expect(entry(model.rowCount() - 1).endsWith("event 1000"), "Newest entry must be retained"))
        return 1;

    LFLOG_DEBUG << "Another filtered debug message";
    LFLOG_WARN << "New warning";
    waitForFlush(model);
    if (!expect(model.rowCount() == LogModel::capacity, "Visible buffer must be capped")
        || !expect(entry(0).endsWith("event 2"), "Only the oldest visible entry must be evicted")
        || !expect(entry(model.rowCount() - 1).endsWith("New warning"), "New entry must be visible"))
        return 1;

    LFLOG_INFO << "Pending event";
    model.clear();
    LFLOG_INFO << "Event after clear";
    waitForFlush(model);
    return expect(model.rowCount() == 1 && entry(0).endsWith("Event after clear"),
                  "Clear must discard displayed and pending entries") ? 0 : 1;
}
