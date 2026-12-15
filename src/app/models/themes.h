#pragma once

#include <QColor>
#include <QObject>
#include <QString>
#include <QVariantList>

class Themes : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QColor avatarText READ avatarText CONSTANT)
    Q_PROPERTY(QVariantList entries READ entries CONSTANT)
    Q_PROPERTY(int cornerRadius READ cornerRadius NOTIFY changed)
    Q_PROPERTY(bool nativeVariantUnavailable READ nativeVariantUnavailable NOTIFY changed)

public:
    explicit Themes(QObject *parent = nullptr);

    QVariantList entries() const;
    int cornerRadius() const;
    bool nativeVariantUnavailable() const;
    QColor avatarText() const;
    Q_INVOKABLE QColor avatarColor(unsigned index, const QColor &surface) const;
    Q_INVOKABLE QColor statusColor(int tone, const QColor &surface) const;
    Q_INVOKABLE void apply(const QString &themeId, int mode);

signals:
    void changed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void refresh();
    int themeIndex_ = 0;
    int mode_ = 0;
    bool nativeDark_;
};
