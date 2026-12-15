#pragma once

#include <gloriosus/imodelhub.h>
#include <gloriosus/imodelrepository.h>
#include <gloriosus/ilocalmodelruntime.h>

#include <memory>

namespace gloriosus::storage {
class Database;
}

namespace gloriosus::packages {

struct FileReference {
    ModelPackageFile component;
    QString path;
};

struct References {
    std::vector<FileReference> files;
    [[nodiscard]] bool available() const;
};

struct Registration {
    InstalledModelPackage package;
    References references;
    QString directory;
    QString fingerprint;
    QString file_identity;
    qint64 reference_revision = 0;
};

[[nodiscard]] QString key(InstalledPackageId id);
[[nodiscard]] References decode_references(const QString &json);
[[nodiscard]] std::optional<Registration> read(storage::Database &db, InstalledPackageId id);

// Synchronous store operations share the caller's profile database transaction.
void insert(storage::Database &db, const Registration &entry);
void replace_references(storage::Database &db, const Registration &entry);

class Store {
public:
    explicit Store(QString database_path);

    [[nodiscard]] QCoro::Task<std::vector<InstalledModelPackage>> installedPackages() const;
    [[nodiscard]] QCoro::Task<std::optional<References>> resolve(InstalledPackageId id) const;
    [[nodiscard]] QCoro::Task<std::optional<ModelFitPackage>> resolveFit(InstalledPackageId id) const;

    // The installer has verified these files and moved the completed directory
    // into the store. Only the backend ever sees that directory or its root.
    [[nodiscard]] QCoro::Task<InstalledPackageId> publishManaged(ModelPackage package,
        QString install_directory, bool specialist = false) const;
    [[nodiscard]] const QString &root() const { return root_; }

private:
    QString database_path_;
    QString root_;
};

} // namespace gloriosus::packages

namespace gloriosus {
class IEventSource;
class IModelService;

[[nodiscard]] std::unique_ptr<IModelHub> make_model_hub(QString database_path,
    IEventSource *events = nullptr, IModelService *models = nullptr);
[[nodiscard]] std::unique_ptr<IModelHub> make_model_hub(QString database_path,
    std::vector<std::unique_ptr<IModelRepository>> repositories,
    IEventSource *events = nullptr, IModelService *models = nullptr,
    std::vector<std::unique_ptr<ILocalModelRuntime>> runtimes = {});
}
