#pragma once

#include <gloriosus/conversation.h>
#include <gloriosus/iinferenceservice.h>

namespace gloriosus {

class IModelService;
namespace execution { class Registry; }

struct TranscriptCleanupResult {
    QString text;
    QString warning;
};

enum class TranscriptCleanupPrompt { General, Superwhisper, OpenWhispr };

struct TranscriptCleanupModel {
    ModelId id;
    QString name;
    QString provider;
};

struct TranscriptCleanupCatalog {
    std::vector<TranscriptCleanupModel> models;
    bool embedded_provider = false;
};

/** Tool-free text formatting using an explicitly selected private model. */
class TranscriptCleanup {
public:
    using Checkpoint = std::function<QCoro::Task<void>(qsizetype, QString, bool)>;

    TranscriptCleanup(IInferenceService &inference, IModelService &models, execution::Registry &registry,
        std::function<InferenceTimeouts()> timeouts);
    QCoro::Task<TranscriptCleanupCatalog> catalog();
    QCoro::Task<ModelId> registerDownload(QString file, std::stop_token stop);
    QCoro::Task<TranscriptCleanupResult> format(ModelId model, TranscriptCleanupPrompt prompt, QStringList blocks,
        QList<std::pair<QString, bool>> completed, bool remove_fillers, std::stop_token stop,
        StoragePolicy policy, Checkpoint checkpoint, std::function<void(int)> progress);

private:
    IInferenceService &inference_;
    IModelService &models_;
    execution::Registry &registry_;
    std::function<InferenceTimeouts()> timeouts_;
};

bool validTranscriptFormatting(QStringView source, QStringView formatted, bool remove_fillers);

} // namespace gloriosus
