#pragma once

#include "assistant.h"
#include <QCoroTask>

namespace gloriosus::assistant {

/** @brief Profile-owned assistant and personality configuration.
 *  Mutations publish typed backend events after a successful commit.
 */
class IAssistantService {
public:
    virtual ~IAssistantService() = default;
    virtual QCoro::Task<Catalog> catalog() = 0;
    virtual QCoro::Task<Resolved> resolve(AssistantId id = {}) = 0;
    virtual QCoro::Task<AssistantId> save(Definition definition) = 0;
    virtual QCoro::Task<PersonalityId> save(Personality personality) = 0;
    virtual QCoro::Task<void> designateDefault(AssistantId id) = 0;
    virtual QCoro::Task<void> remove(AssistantId id) = 0;
    virtual QCoro::Task<void> remove(PersonalityId id) = 0;

    /** @brief Preview a draft with the same composition and macro expansion as execution. */
    virtual QCoro::Task<ExpandedPrompt> preview(Definition draft) = 0;

    /** @brief Write a bounded, versioned portable definition to a user-selected file. */
    virtual QCoro::Task<void> exportFile(AssistantId id, QString path) = 0;
    virtual QCoro::Task<void> exportFile(PersonalityId id, QString path) = 0;

    /** @brief Validate the whole file before committing fresh copies atomically. */
    virtual QCoro::Task<ImportResult> importFile(QString path, bool assistant) = 0;
};

} // namespace gloriosus::assistant
