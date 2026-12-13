#pragma once

#include "gloriosus.h"
#include "context.h"
#include "inferenceoptions.h"
#include "prompt.h"

#include <optional>
#include <vector>

namespace gloriosus::assistant {

using AssistantId = Id<struct AssistantTag>;
using PersonalityId = Id<struct PersonalityTag>;

inline const PersonalityId neutral_id{QUuid{"fd30cd40-4375-4ba0-bc21-77dd9e550001"}};

/** @brief Reusable communication instructions owned by the profile or application. */
struct Personality {
    PersonalityId id;
    QString name;
    QString description;
    QString instructions;
    bool packaged = false;
    qint64 created_at = 0;
    qint64 updated_at = 0;
};

/** @brief Reusable prompt and inference preferences, with no execution authority. */
struct Definition {
    AssistantId id;
    QString name;
    QString description;
    RootTemplate root;
    PersonalityId personality = neutral_id;
    std::optional<ModelId> preferred_model;
    InferenceOptions defaults;
    qint64 created_at = 0;
    qint64 updated_at = 0;
    ContextMode default_context_mode = ContextMode::FullHistory;
};

/** @brief Definitions copied together before prompt expansion. */
struct Resolved {
    Definition definition;
    Personality personality;
};

struct Catalog {
    AssistantId default_id;
    std::vector<Definition> assistants;
    std::vector<Personality> personalities;
    QString profile_template;
};

struct ImportResult {
    AssistantId assistant;
    PersonalityId personality;
    QStringList warnings;
};

} // namespace gloriosus::assistant
