#pragma once

#include <gloriosus/ieventsource.h>
#include <gloriosus/imodelservice.h>

#include <QAbstractListModel>
#include <QVariantMap>

namespace gloriosus {

/** @brief Frontend model for provider settings and all configured models. */
class ModelCatalog final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QVariantList providerTypes READ providerTypes NOTIFY catalogChanged FINAL)
    Q_PROPERTY(QVariantList providers READ providers NOTIFY catalogChanged FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)
    Q_PROPERTY(QVariantList preview READ preview NOTIFY previewChanged FINAL)
    Q_PROPERTY(bool hasPreview READ hasPreview NOTIFY previewChanged FINAL)
    Q_PROPERTY(bool refreshing READ refreshing NOTIFY busyChanged FINAL)

public:
    ModelCatalog(IModelService &service, IEventSource &events);
    ~ModelCatalog() override;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QVariantList providerTypes() const;
    QVariantList providers() const;
    bool busy() const { return busy_; }
    QString error() const { return error_; }
    QVariantList preview() const;
    bool hasPreview() const { return preview_.has_value(); }
    bool refreshing() const { return cancellation_.has_value() && busy_; }

    Q_INVOKABLE QVariantMap modelSettings(int row) const;
    Q_INVOKABLE QVariantMap settingsForModel(const QString &provider, const QString &model) const;
    Q_INVOKABLE QVariantList modelGroups(const QString &provider) const;
    Q_INVOKABLE bool modelEnabled(const QString &provider, const QString &model) const;
    Q_INVOKABLE QVariantMap providerSettings(const QString &id) const;
    Q_INVOKABLE void saveModel(QVariantMap settings);
    Q_INVOKABLE void saveProvider(QVariantMap settings);
    Q_INVOKABLE void setModelEnabled(const QString &provider, const QString &model, bool enabled);
    Q_INVOKABLE void removeProvider(const QString &provider);
    Q_INVOKABLE void previewProvider(QVariantMap settings);
    Q_INVOKABLE void refreshProvider(const QString &id);
    Q_INVOKABLE void cancelRefresh();
    Q_INVOKABLE void discardPreview();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void chooseLocalFiles(const QString &provider, bool directory, const QString &locate = {});
    Q_INVOKABLE void removeLocalModel(const QString &provider, const QString &model);
    Q_INVOKABLE void setLocalModelLoaded(const QString &provider, const QString &model, bool loaded);
    Q_INVOKABLE QString localModelState(const QString &provider, const QString &model) const;
    Q_INVOKABLE QVariantList residencyGroups(const QString &provider) const;
    Q_INVOKABLE void saveResidencyGroup(const QString &provider, QVariantMap settings);
    Q_INVOKABLE void clearError();

    void stop();

signals:
    void catalogChanged();
    void modelAvailabilityChanged(const QString &provider, const QString &model);
    void busyChanged();
    void errorChanged();
    void saved();
    void providerAdded(const QString &id);
    void previewChanged();

private:
    struct Row {
        ModelRecord model;
        QString provider_name;
        bool provider_enabled;
    };

    QCoro::Task<void> run(std::optional<QCoro::Task<void>> command = std::nullopt,
                          bool editing = true, bool reload = true);
    QCoro::Task<void> load();
    QCoro::Task<void> importLocalFiles(ProviderId provider, bool directory, QString locate, std::stop_token stop);
    QCoro::Task<void> storeResidencyGroup(ProviderId provider, QVariantMap settings);
    QCoro::Task<void> storeModel(QVariantMap settings);
    QCoro::Task<void> storeProvider(QVariantMap settings);
    QCoro::Task<void> fetchPreview(QVariantMap settings, std::stop_token cancellation);
    QCoro::Task<void> fetchProvider(ProviderId id, std::stop_token cancellation);
    const ProviderConfig *findProvider(ProviderId id) const;
    const ModelRecord *findModel(const ModelId &id) const;
    void updateAvailability(const BackendEvent::ModelAvailabilityChanged &changed);
    void setError(QString value);

    IModelService &service_;
    std::vector<ProviderType> types_;
    std::vector<ProviderConfig> providers_;
    std::vector<Row> rows_;
    std::vector<ResidencyGroup> residency_groups_;
    std::optional<QCoro::Task<void>> task_;
    std::optional<std::stop_source> cancellation_;
    std::optional<std::vector<ModelDescriptor>> preview_;
    QVariantMap preview_connection_;
    QString error_;
    bool refresh_pending_ = false;
    bool loading_ = false;
    bool busy_ = false;
    bool stopping_ = false;
};

} // namespace gloriosus
