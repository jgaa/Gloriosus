#include "logmodel.h"

#include <QTimer>

#include <gloriosus/logging.h>

#include <mutex>
#include <sstream>

struct LogModel::Pending {
    std::mutex mutex;
    std::deque<QString> entries;
};

class LogModel::Handler final : public logfault::Handler
{
public:
    Handler(std::shared_ptr<Pending> pending, logfault::LogLevel level)
        : logfault::Handler(level), pending_(std::move(pending))
    {
    }

    void LogMessage(const logfault::Message &message) LOGFAULT_NOEXCEPT override
    {
        std::ostringstream stream;
        PrintMessage(stream, message);
        constexpr int maxLength = 4096;
        auto line = QString::fromStdString(stream.str());
        if (line.size() > maxLength)
            line = line.left(maxLength) + QChar(0x2026);

        const std::lock_guard lock(pending_->mutex);
        if (pending_->entries.size() == capacity)
            pending_->entries.pop_front();
        pending_->entries.push_back(std::move(line));
    }

private:
    std::shared_ptr<Pending> pending_;
};

LogModel::LogModel()
    : pending_(std::make_shared<Pending>())
{
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &LogModel::flush);
    timer->start(100);
}

std::unique_ptr<logfault::Handler> LogModel::makeHandler(logfault::LogLevel level) const
{
    return std::make_unique<Handler>(pending_, level);
}

int LogModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(entries_.size());
}

QVariant LogModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)
        || role != Qt::DisplayRole)
        return {};
    return entries_[index.row()];
}

void LogModel::clear()
{
    {
        const std::lock_guard lock(pending_->mutex);
        pending_->entries.clear();
    }
    beginResetModel();
    entries_.clear();
    endResetModel();
}

void LogModel::flush()
{
    std::deque<QString> batch;
    {
        const std::lock_guard lock(pending_->mutex);
        batch.swap(pending_->entries);
    }
    if (batch.empty())
        return;

    const int count = static_cast<int>(batch.size());
    const int excess = rowCount() + count - capacity;
    if (excess > 0) {
        beginRemoveRows({}, 0, excess - 1);
        entries_.erase(entries_.begin(), entries_.begin() + excess);
        endRemoveRows();
    }

    const int start = rowCount();
    beginInsertRows({}, start, start + count - 1);
    for (auto &entry : batch)
        entries_.push_back(std::move(entry));
    endInsertRows();
}
