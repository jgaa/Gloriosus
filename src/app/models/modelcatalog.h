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

    Q_INVOKABLE QVariantMap modelSettings(int row) const;
    Q_INVOKABLE QVariantMap providerSettings(const QString &id) const;
    Q_INVOKABLE void saveModel(QVariantMap settings, QVariantMap newProvider);
    Q_INVOKABLE void saveProvider(QVariantMap settings);
    Q_INVOKABLE void removeModel(const QString &provider, const QString &model);
    Q_INVOKABLE void removeProvider(const QString &provider);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void clearError();

    void stop();

signals:
    void catalogChanged();
    void busyChanged();
    void errorChanged();
    void saved();

private:
    struct Row {
        ModelRecord model;
        QString provider_name;
        bool provider_enabled;
    };

    QCoro::Task<void> run(std::optional<QCoro::Task<void>> command = std::nullopt);
    QCoro::Task<void> load();
    QCoro::Task<void> storeModel(QVariantMap settings, QVariantMap newProvider);
    QCoro::Task<void> storeProvider(QVariantMap settings);
    const ProviderConfig *findProvider(ProviderId id) const;
    const ModelRecord *findModel(const ModelId &id) const;
    void setError(QString value);

    IModelService &service_;
    std::vector<ProviderType> types_;
    std::vector<ProviderConfig> providers_;
    std::vector<Row> rows_;
    std::optional<QCoro::Task<void>> task_;
    QString error_;
    bool refresh_pending_ = false;
    bool busy_ = false;
    bool stopping_ = false;
};

} // namespace gloriosus
