#pragma once

#include <QString>
#include <QStringList>

namespace gloriosus {

/** @brief Composition of user-owned prompt templates. */
enum class PromptMode { Inherit = 0, Extend = 1, Replace = 2 };

struct RootTemplate {
    PromptMode mode = PromptMode::Inherit;
    QString text;
};

/** @brief Factory template; upgrades never overwrite customized templates. */
inline const QString factory_root_prompt = QStringLiteral(
    "You are a helpful AI assistant.\n\n{tool-discovery}\n\n{current-timeinfo}");

/** @brief Expanded preview or execution snapshot, subject to privacy policy. */
struct ExpandedPrompt {
    QString text;
    QStringList warnings;
    QString effective_template;
    QStringList context;
    QString parent_template; ///< Effective template before the edited layer.
};

} // namespace gloriosus
