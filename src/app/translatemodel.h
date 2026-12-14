#pragma once

#include <gloriosus/itranslationservice.h>
#include <QTimer>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

class QImage;
class QSettings;

namespace gloriosus {

class IEventSource;

/** @brief Preferences and in-memory state for the Translate workspace. */
class TranslateModel final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("The application owns the translation model")
    Q_PROPERTY(QVariantList models READ models NOTIFY modelsChanged FINAL)
    Q_PROPERTY(QString modelKey READ modelKey WRITE setModelKey NOTIFY modelChanged FINAL)
    Q_PROPERTY(QString modelLabel READ modelLabel NOTIFY modelChanged FINAL)
    Q_PROPERTY(bool imageInput READ imageInput NOTIFY modelChanged FINAL)
    Q_PROPERTY(bool audioInput READ audioInput NOTIFY modelChanged FINAL)
    Q_PROPERTY(QVariantList languages READ languages CONSTANT FINAL)
    Q_PROPERTY(QVariantList enabledLanguages READ enabledLanguages NOTIFY languagesChanged FINAL)
    Q_PROPERTY(QStringList languageCodes READ languageCodes NOTIFY languagesChanged FINAL)
    Q_PROPERTY(QString preferredTarget READ preferredTarget NOTIFY languagesChanged FINAL)
    Q_PROPERTY(QStringList attachments READ attachments NOTIFY attachmentsChanged FINAL)
    Q_PROPERTY(QString result READ result NOTIFY resultChanged FINAL)
    Q_PROPERTY(QString detectedLanguage READ detectedLanguage NOTIFY resultChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)
    Q_PROPERTY(bool translating READ translating NOTIFY busyChanged FINAL)

public:
    TranslateModel(ITranslationService &service, IEventSource &events, QSettings &settings);
    QCoro::Task<void> shutdown();

    QVariantList models() const;
    QString modelKey() const;
    void setModelKey(const QString &key);
    QString modelLabel() const;
    bool imageInput() const;
    bool audioInput() const;
    QVariantList languages() const;
    QVariantList enabledLanguages() const;
    QStringList languageCodes() const;
    QString preferredTarget() const;
    QStringList attachments() const;
    QString result() const { return result_.text; }
    QString detectedLanguage() const { return result_.detected_language; }
    QString error() const { return error_; }
    bool busy() const { return busy_; }
    bool translating() const { return translating_; }

    Q_INVOKABLE QString languageName(const QString &code) const;
    Q_INVOKABLE void setLanguageCodes(const QStringList &codes);
    Q_INVOKABLE void addFiles(const QList<QUrl> &files);
    Q_INVOKABLE bool pasteImage();
    Q_INVOKABLE void removeAttachment(int index);
    Q_INVOKABLE void start(const QString &text, const QString &from, const QString &to);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void resetResult();
    Q_INVOKABLE void clear();
    Q_INVOKABLE void copyText(const QString &text);

signals:
    void modelsChanged();
    void modelChanged();
    void languagesChanged();
    void attachmentsChanged();
    void resultChanged();
    void errorChanged();
    void busyChanged();

private:
    const translation::Model *selectedModel() const;
    QVariantList languageRows(bool enabled_only) const;
    QCoro::Task<void> refresh();
    QCoro::Task<void> runTranslation(translation::Request request);
    QCoro::Task<void> attach(ModelId model, QList<QUrl> files, QImage clipboard);
    void setError(QString error);
    void setBusy(bool busy, bool translating = false);

    ITranslationService &service_;
    QSettings &settings_;
    QTimer refresh_timer_;
    std::optional<QCoro::Task<void>> refresh_task_;
    std::optional<QCoro::Task<void>> task_;
    std::stop_source stop_;
    std::stop_source refresh_stop_;
    std::vector<translation::Model> models_;
    std::vector<AttachmentContent> attachments_;
    translation::Result result_;
    QString error_;
    bool refreshing_ = false;
    bool models_dirty_ = true;
    bool busy_ = false;
    bool translating_ = false;
    bool closing_ = false;
};

} // namespace gloriosus
