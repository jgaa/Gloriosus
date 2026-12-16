#pragma once

#include <QCoroTask>
#include <QObject>
#include <QProcessEnvironment>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

namespace gloriosus {

class SecurityDiagnostics : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString detectedHome READ detected_home NOTIFY changed)
    Q_PROPERTY(QVariantMap rows READ rows NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QStringList environmentNames READ environment_names NOTIFY environmentChanged)

public:
    using QObject::QObject;

    enum Status { Unknown, Available, Unavailable };
    Q_ENUM(Status)

    QString detected_home() const { return detected_home_; }
    QVariantMap rows() const { return rows_; }
    bool busy() const { return busy_; }
    QStringList environment_names() const { return environment_names_; }

    Q_INVOKABLE bool isAbsoluteHome(const QString &path) const;
    Q_INVOKABLE void refreshEnvironment();
    Q_INVOKABLE void clearEnvironment();
    Q_INVOKABLE QString revealEnvironment(const QString &name) const;
    Q_INVOKABLE QVariantMap pendingRows(const QString &home) const;
    Q_INVOKABLE void detectHome();
    Q_INVOKABLE void runChecks(const QString &home);

signals:
    void changed();
    void environmentChanged();

private:
    QString detected_home_;
    QVariantMap rows_;
    bool busy_ = false;
    QCoro::Task<void> task_;
    QProcessEnvironment environment_;
    QStringList environment_names_;
};

} // namespace gloriosus
