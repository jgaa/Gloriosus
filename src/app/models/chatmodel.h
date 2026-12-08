#pragma once

#include <gloriosus/ieventsource.h>
#include <gloriosus/iconversationservice.h>
#include <gloriosus/imodelservice.h>
#include <gloriosus/ipromptservice.h>

#include <QAbstractListModel>
#include <QHash>
#include <QTimer>
#include <QVariantList>

namespace gloriosus {

/** The selected transcript is a projection of backend state. Drafts are local UI state. */
class ChatModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QVariantList chats READ chats NOTIFY chatsChanged FINAL)
    Q_PROPERTY(QVariantList models READ models NOTIFY modelsChanged FINAL)
    Q_PROPERTY(QString currentChat READ currentChat NOTIFY currentChatChanged FINAL)
    Q_PROPERTY(QString currentModel READ currentModel NOTIFY currentModelChanged FINAL)
    Q_PROPERTY(QVariantMap chatSettings READ chatSettings NOTIFY chatSettingsChanged FINAL)
    Q_PROPERTY(QString draft READ draft WRITE setDraft NOTIFY draftChanged FINAL)
    Q_PROPERTY(bool generating READ generating NOTIFY executionChanged FINAL)
    Q_PROPERTY(bool stopping READ stopping NOTIFY executionChanged FINAL)
    Q_PROPERTY(bool commandPending READ commandPending NOTIFY commandPendingChanged FINAL)
    Q_PROPERTY(bool loadingModels READ loadingModels NOTIFY loadingModelsChanged FINAL)
    Q_PROPERTY(QString modelAvailability READ modelAvailability NOTIFY modelAvailabilityChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)

public:
    ChatModel(IConversationService &conversations, IModelService &models, IEventSource &events, IPromptService *prompts = nullptr);
    QCoro::Task<void> shutdown();

    QVariantList chats() const { return chats_; }
    QVariantList models() const { return models_; }
    QString currentChat() const;
    QString currentModel() const;
    QVariantMap chatSettings() const { return chat_settings_; }
    QString draft() const;
    void setDraft(const QString &text);
    bool generating() const;
    bool stopping() const;
    bool commandPending() const { return command_pending_; }
    bool loadingModels() const { return loading_models_; }
    QString modelAvailability() const { return model_availability_; }
    QString error() const { return error_; }

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void newChat(bool privateChat);
    Q_INVOKABLE void deleteChat(const QString &id);
    Q_INVOKABLE void copyChat(const QString &id);
    Q_INVOKABLE void selectChat(const QString &id);
    Q_INVOKABLE void selectModel(const QString &key);
    Q_INVOKABLE void saveChatSettings(const QVariantMap &values);
    Q_INVOKABLE void previewPrompt(int mode, const QString &text);
    Q_INVOKABLE void send();
    Q_INVOKABLE void stop();

signals:
    void chatsChanged();
    void modelsChanged();
    void currentChatChanged();
    void currentModelChanged();
    void chatSettingsChanged();
    void chatSettingsSaved();
    void promptPreviewReady(int mode, const QString &text, const QVariantMap &preview);
    void draftChanged();
    void executionChanged();
    void commandPendingChanged();
    void loadingModelsChanged();
    void modelAvailabilityChanged();
    void errorChanged();

private:
    struct Row {
        MessageId id;
        bool user;
        QString answer;
        QString reasoning;
        QString status;
        bool operator==(const Row &) const = default;
    };

    QCoro::Task<void> run(QCoro::Task<void> command);
    QCoro::Task<void> create(StoragePolicy storage);
    QCoro::Task<void> copy(ConversationId id);
    QCoro::Task<void> remove(ConversationId id);
    QCoro::Task<void> update(ConversationId id, QVariantMap values);
    QCoro::Task<void> preview(ConversationId id, PromptMode mode, QString text);
    QCoro::Task<void> updateModel(ConversationId id, ModelId model);
    QCoro::Task<void> submit(ConversationId id, ModelId model, QString text);
    QCoro::Task<void> refresh();
    QCoro::Task<void> loadModels();
    void refreshSoon();
    void setChat(ConversationId id);
    void show(Conversation snapshot);
    void setError(QString error);
    void setChatSettings(QVariantMap settings);

    IConversationService &conversations_;
    IModelService &model_service_;
    IPromptService *prompts_;
    QVariantList chats_;
    QVariantList models_;
    QHash<QString, ModelId> model_ids_;
    QHash<QUuid, QString> model_choices_;
    QHash<QUuid, QString> drafts_;
    ConversationId selected_;
    std::optional<ConversationExecution> execution_;
    std::vector<Row> rows_;
    QString model_availability_;
    QString error_;
    QVariantMap chat_settings_;
    QTimer update_;
    QTimer reasoning_period_;
    bool reasoning_dirty_ = false;
    bool list_dirty_ = true;
    bool models_dirty_ = true;
    bool loading_models_ = true;
    bool command_pending_ = false;
    bool shutting_down_ = false;
    std::optional<QCoro::Task<void>> refresh_task_;
    std::optional<QCoro::Task<void>> command_task_;
};

} // namespace gloriosus
