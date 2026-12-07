#pragma once

#include <QAbstractListModel>
#include <QtQml/qqmlregistration.h>

#include <deque>
#include <memory>

namespace logfault {
class Handler;
enum class LogLevel;
}

class LogModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("The application owns the log model")

public:
    static constexpr int capacity = 1000;

    LogModel();
    std::unique_ptr<logfault::Handler> makeHandler(logfault::LogLevel level) const;
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    Q_INVOKABLE void clear();

private:
    struct Pending;
    class Handler;
    void flush();

    std::shared_ptr<Pending> pending_;
    std::deque<QString> entries_;
};
