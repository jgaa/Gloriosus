#pragma once

#include "audio.h"
#include "modelpackage.h"

namespace gloriosus {

inline const ModelRepositoryId pinned_model_repository{QUuid{"33c07925-0181-4a80-8053-7aa4fe6229d4"}};
inline constexpr auto whisper_weights_revision = "5359861c739e955e79d9a303bcbc70fb988958b1";

inline ModelPackageId whisperPackage(WhisperModel model)
{
    static constexpr const char *variants[] = {"small", "medium", "large-v3"};
    return {{pinned_model_repository, QStringLiteral("whisper")},
        QString::fromLatin1(whisper_weights_revision), QString::fromLatin1(variants[static_cast<int>(model)])};
}

inline ModelPackageId cleanupPackage(const QString &selection)
{
    if (selection == u"preset/s1-mini")
        return {{pinned_model_repository, QStringLiteral("cleanup/s1-mini")},
            QStringLiteral("34add00a48a2e5d24e5a4ee5405a99620a3a240c"), QStringLiteral("Q4_K_M")};
    if (selection == u"preset/openwhispr")
        return {{pinned_model_repository, QStringLiteral("cleanup/openwhispr")},
            QStringLiteral("c4bd05d030210d4da0389a15e17e991e0d932c1b"), QStringLiteral("Q4_K_M")};
    return {};
}

} // namespace gloriosus
