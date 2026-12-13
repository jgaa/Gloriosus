#pragma once

#include <gloriosus/iassistantservice.h>
#include <gloriosus/ieventsource.h>

#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariantList>

namespace gloriosus {

/** @brief QML projection of the profile assistant catalog and editor commands. */
class AssistantModel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList assistants READ assistants NOTIFY catalogChanged FINAL)
    Q_PROPERTY(QVariantList personalities READ personalities NOTIFY catalogChanged FINAL)
    Q_PROPERTY(QString neutralKey READ neutralKey CONSTANT FINAL)
    Q_PROPERTY(QString profileTemplate READ profileTemplate NOTIFY catalogChanged FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)

public:
    AssistantModel(assistant::IAssistantService &service, IEventSource &events);
    QCoro::Task<void> shutdown();

    QVariantList assistants() const { return assistants_; }
    QVariantList personalities() const { return personalities_; }
    QString neutralKey() const;
    QString profileTemplate() const { return catalog_.profile_template; }
    bool busy() const { return busy_; }
    QString error() const { return error_; }

    Q_INVOKABLE void save(bool personality, const QVariantMap &draft);
    Q_INVOKABLE void remove(bool personality, const QString &id);
    Q_INVOKABLE void designateDefault(const QString &id);
    Q_INVOKABLE void preview(const QVariantMap &draft);
    Q_INVOKABLE void exportFile(bool personality, const QString &id, const QUrl &file);
    Q_INVOKABLE void importFile(bool personality, const QUrl &file);
    Q_INVOKABLE void clearError();
    Q_INVOKABLE void refreshCatalog();

signals:
    void catalogChanged();
    void busyChanged();
    void errorChanged();
    void saved(const QString &id);
    void imported(const QString &id, const QString &warning);
    void previewReady(const QVariantMap &result);

private:
    QCoro::Task<void> command(QCoro::Task<void> task);
    QCoro::Task<void> refresh();
    QCoro::Task<void> saveDraft(bool personality, QVariantMap draft);
    QCoro::Task<void> previewDraft(QVariantMap draft);
    QCoro::Task<void> importDefinition(bool personality, QString path);
    assistant::Definition definition(const QVariantMap &draft) const;
    void setError(QString message);

    assistant::IAssistantService &service_;
    assistant::Catalog catalog_;
    QVariantList assistants_;
    QVariantList personalities_;
    QTimer refresh_timer_;
    std::optional<QCoro::Task<void>> refresh_task_;
    std::optional<QCoro::Task<void>> command_task_;
    QString error_;
    bool busy_ = false;
    bool stopping_ = false;
};

} // namespace gloriosus
