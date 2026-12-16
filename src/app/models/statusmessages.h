#pragma once

#include <QColor>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <memory>

namespace gloriosus {

class StatusMessages : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString text READ text NOTIFY changed)
    Q_PROPERTY(Type type READ type NOTIFY changed)

public:
    enum class Type { Error, Success, Progress, Yellow, Orange };
    Q_ENUM(Type)

    class Handle final {
    public:
        ~Handle();
        Handle(const Handle &) = delete;
        Handle &operator=(const Handle &) = delete;

        /// Replace this operation's message only if it is still the latest.
        void update(Type type, QString text);

    private:
        friend class StatusMessages;
        Handle(StatusMessages &owner, quint64 id);
        QPointer<StatusMessages> owner_;
        quint64 id_;
    };

    StatusMessages();
    static StatusMessages &instance();
    QString text() const { return text_; }
    Type type() const { return type_; }
    Q_INVOKABLE QColor colorFor(Type type, const QColor &background) const;

    [[nodiscard]] std::unique_ptr<Handle> show(Type type, QString text);

signals:
    void changed();

private:
    void clearIfReleased();
    QTimer minimum_;
    QString text_;
    Type type_ = Type::Progress;
    quint64 latest_ = 0;
    bool released_ = false;
};

/// UI thread only. Keep the handle alive for the duration of the operation.
/// Releasing it early still leaves the message visible for three seconds.
[[nodiscard]] std::unique_ptr<StatusMessages::Handle> showStatus(StatusMessages::Type type, QString text);

} // namespace gloriosus
