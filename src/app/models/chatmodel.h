#pragma once

#include <gloriosus/ieventsource.h>
#include <gloriosus/iconversationservice.h>
#include <gloriosus/imodelservice.h>
#include <gloriosus/ipromptservice.h>

#include <QAbstractListModel>
#include <QHash>
#include <QTimer>
#include <QProcess>
#include <QUrl>
#include <QVariantList>

class QSettings;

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
    Q_PROPERTY(bool workflow READ workflow CONSTANT FINAL)
    Q_PROPERTY(QString workflowInstructions READ workflowInstructions WRITE setWorkflowInstructions NOTIFY workflowInstructionsChanged FINAL)
    Q_PROPERTY(QVariantList draftAttachments READ draftAttachments NOTIFY draftAttachmentsChanged FINAL)
    Q_PROPERTY(bool generating READ generating NOTIFY executionChanged FINAL)
    Q_PROPERTY(bool stopping READ stopping NOTIFY executionChanged FINAL)
    Q_PROPERTY(bool commandPending READ commandPending NOTIFY commandPendingChanged FINAL)
    Q_PROPERTY(bool loadingModels READ loadingModels NOTIFY loadingModelsChanged FINAL)
    Q_PROPERTY(QString modelAvailability READ modelAvailability NOTIFY modelAvailabilityChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)

    Q_PROPERTY(QVariantMap composer READ composer NOTIFY composerChanged FINAL)
    Q_PROPERTY(QVariantList notes READ notes NOTIFY notesChanged FINAL)
    Q_PROPERTY(QString speakingAnswer READ speakingAnswer NOTIFY speechChanged FINAL)
    Q_PROPERTY(bool speechAvailable READ speechAvailable CONSTANT FINAL)

public:
    ChatModel(IConversationService &conversations, IModelService &models, IEventSource &events,
              IPromptService *prompts = nullptr, QSettings *profile = nullptr, bool workflow = false);
    QCoro::Task<void> shutdown();

    QVariantList chats() const { return chats_; }
    QVariantList models() const { return models_; }
    QString currentChat() const;
    QString currentModel() const;
    QVariantMap chatSettings() const { return chat_settings_; }
    QString draft() const;
    QVariantList draftAttachments() const;
    void setDraft(const QString &text);
    bool workflow() const { return workflow_; }
    QString workflowInstructions() const;
    void setWorkflowInstructions(const QString &text);
    bool generating() const;
    bool stopping() const;
    bool commandPending() const { return command_pending_; }
    bool loadingModels() const { return loading_models_; }
    QString modelAvailability() const { return model_availability_; }
    QString error() const { return error_; }

    QVariantMap composer() const { return composer_; }
    QVariantList notes() const { return notes_; }
    QString speakingAnswer() const { return speaking_answer_; }
    bool speechAvailable() const { return !speech_program_.isEmpty(); }

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void newChat(bool privateChat);
    Q_INVOKABLE void deleteChat(const QString &id);
    Q_INVOKABLE void copyChat(const QString &id);
    Q_INVOKABLE void selectChat(const QString &id);
    Q_INVOKABLE void selectModel(const QString &key);
    Q_INVOKABLE void saveChatSettings(const QVariantMap &values);
    Q_INVOKABLE void previewPrompt(int mode, const QString &text, const QString &assistantKey = {});
    Q_INVOKABLE void selectAssistant(const QString &key);
    Q_INVOKABLE void send();
    Q_INVOKABLE void saveWorkflowInstructions();
    Q_INVOKABLE void clearWorkflowHistory(const QString &id);
    Q_INVOKABLE void stop();
    Q_INVOKABLE void refreshComposer();
    Q_INVOKABLE void draftInsert(const QString &text);
    Q_INVOKABLE void insertTranscript(const QString &workflow, QString text, bool privateSource, bool confirmed);
    Q_INVOKABLE void cancelTranscriptHandoff();
    Q_INVOKABLE void attachFile(const QString &chat, const QString &model, const QUrl &file, int modality);
    Q_INVOKABLE void removeAttachment(int index);
    Q_INVOKABLE void insertTextFile(const QString &chat, const QUrl &file);
    Q_INVOKABLE void setComposerTool(int mask, int subset = 0);
    Q_INVOKABLE void setComposerParameter(const QString &name, const QVariant &value = {});
    Q_INVOKABLE void setContextPolicy(int policy);
    Q_INVOKABLE void retryContextMaintenance();
    Q_INVOKABLE void answerAction(const QString &chat, const QString &answer, const QString &action,
                                  const QVariant &argument = {});
    Q_INVOKABLE void exportAnswerFile(const QString &chat, const QString &answer, const QUrl &file, int format, bool thread);
    Q_INVOKABLE void stopSpeech();
    Q_INVOKABLE void reloadNotes();
    Q_INVOKABLE void saveNote(const QString &id, const QString &title, const QString &markdown,
                              const QString &origin = {}, const QString &answer = {});
    Q_INVOKABLE void deleteNote(const QString &id);

signals:
    void transcriptHandoffFinished(bool inserted, const QString &error);
    void composerChanged();
    void draftAttachmentsChanged();
    void notesChanged();
    void noteSaved(const QString &id);
    void noteDeleted(const QString &id);
    void answerInfoReady(const QString &chat, const QString &answer, const QVariantMap &info);
    void translationReady(const QString &chat, const QString &answer, const QString &text);
    void noteDraftReady(const QString &chat, const QString &answer, const QString &title,
                        const QString &markdown, bool privateNote);
    void speechChanged();
    void chatsChanged();
    void modelsChanged();
    void currentChatChanged();
    void currentModelChanged();
    void chatSettingsChanged();
    void chatSettingsSaved();
    void promptPreviewReady(int mode, const QString &text, const QVariantMap &preview);
    void draftChanged();
    void workflowInstructionsChanged();
    void executionChanged();
    void commandPendingChanged();
    void loadingModelsChanged();
    void modelAvailabilityChanged();
    void errorChanged();

private:
    QCoro::Task<void> checkTranscriptHandoff(ConversationId id, QString text, bool private_source,
        bool confirmed, quint64 generation);
    struct Row {
        MessageId id;
        bool user;
        QString answer;
        QString reasoning;
        QString status;
        bool restricted = false;
        bool completed = false;
        QVariantList alternatives;
        QString model;
        QString model_key;
        bool regeneration_available = false;
        bool operator==(const Row &) const = default;
    };

    QCoro::Task<void> run(QCoro::Task<void> command);
    QCoro::Task<void> create(StoragePolicy storage);
    QCoro::Task<void> copy(ConversationId id);
    QCoro::Task<void> remove(ConversationId id);
    QCoro::Task<void> update(ConversationId id, QVariantMap values);
    QCoro::Task<void> preview(ConversationId id, PromptMode mode, QString text, assistant::AssistantId assistant);
    QCoro::Task<void> updateModel(ConversationId id, std::optional<ModelId> model);
    QCoro::Task<void> updateAssistant(ConversationId id, assistant::AssistantId assistant);
    QCoro::Task<void> submit(ConversationId id, QString text);
    QCoro::Task<void> saveInstructions(ConversationId id, QString instructions);
    QCoro::Task<void> refresh();
    QCoro::Task<void> updateComposer(quint64 revision, ConversationId id, QString draft);
    QCoro::Task<void> actOnAnswer(ConversationId id, MessageId answer, QString action, QVariant argument);
    QCoro::Task<void> attach(ConversationId id, QUrl file, Modality type, ModelId model);
    QCoro::Task<void> insertFile(ConversationId id, QString path);
    QCoro::Task<void> exportFile(ConversationId id, MessageId answer, QUrl file, int format, bool thread);
    QCoro::Task<void> createNote(Note note, ConversationId origin, MessageId answer);
    QCoro::Task<void> removeNote(DocumentId id);
    QCoro::Task<void> readNotes();
    QCoro::Task<void> updateTools(ConversationId id, quint32 enabled, quint32 subset);
    std::optional<ModelId> fallbackModel() const;
    QString modelLabel(const ModelId &id) const;
    void changeComposer(QVariantMap state);
    QCoro::Task<void> loadModels();
    void refreshSoon();
    void setChat(ConversationId id);
    void show(Conversation snapshot);
    void setError(QString error);
    void setChatSettings(QVariantMap settings);

    IConversationService &conversations_;
    IModelService &model_service_;
    IPromptService *prompts_;
    QSettings *profile_;
    const bool workflow_;
    QString last_used_model_;
    QVariantList chats_;
    QVariantList models_;
    QHash<QString, ModelId> model_ids_;
    QHash<QUuid, QString> drafts_;
    QHash<QUuid, QString> instruction_drafts_;
    QHash<QUuid, std::vector<AttachmentContent>> draft_attachments_;
    ConversationId selected_;
    struct ExecutionState {
        ExecutionId id;
        std::optional<Outcome> outcome;
        bool cancellation_requested;
    };
    std::optional<ExecutionState> execution_;
    std::vector<Row> rows_;
    QString model_availability_;
    QString error_;
    QVariantMap chat_settings_;
    QVariantMap composer_;
    QVariantList notes_;
    quint64 composer_revision_ = 0;
    quint64 handoff_generation_ = 0;
    QTimer composer_debounce_;
    std::optional<QCoro::Task<void>> composer_task_;
    std::stop_source translation_stop_;
    QProcess speech_;
    QByteArray speech_input_;
    QString speech_program_;
    QString speaking_answer_;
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
