#include "expansion.h"

#include <QLocale>
#include <QRegularExpression>
#include <QTimeZone>

#include <algorithm>
#include <stdexcept>

namespace gloriosus::prompts {

QString compose(const QString &parent, const RootTemplate &local)
{
    switch (local.mode) {
    case PromptMode::Inherit: return parent;
    case PromptMode::Replace: return local.text;
    case PromptMode::Extend:
        if (parent.isEmpty() || local.text.isEmpty())
            return parent + local.text;
        return parent + u'\n' + local.text;
    }
    throw std::invalid_argument{"Invalid root prompt mode."};
}

ExpandedPrompt expand(QString root, const Context &context)
{
    ExpandedPrompt expanded;
    expanded.effective_template = std::move(root);
    const auto &clock = context.clock;
    QHash<QString, QString> values{
        {"tool-discovery", {}}, {"tool-list", {}}, {"model-info", {}},
        {"current-timeinfo", {}}, {"current-date", {}}, {"current-time", {}},
        {"current-datetime", {}}, {"current-weekday", {}}, {"timezone", {}}, {"utc-offset", {}}
    };
    if (clock.isValid()) {
        const auto day = clock.date().toString(Qt::ISODate);
        const auto weekday = QLocale::c().dayName(clock.date().dayOfWeek(), QLocale::LongFormat);
        const auto zone = QString::fromUtf8(clock.timeZone().id());
        values["current-date"] = day;
        values["current-time"] = clock.time().toString(Qt::ISODate);
        values["current-datetime"] = clock.toString(Qt::ISODate);
        values["current-weekday"] = weekday;
        values["timezone"] = zone;
        values["utc-offset"] = clock.toString("ttt");
        values["current-timeinfo"] = QStringLiteral("Today is %1, %2 (%3).").arg(weekday, day, zone);
        expanded.context << QStringLiteral("Clock zone: %1").arg(zone);
    }
    if (context.model) {
        const auto &model = *context.model;
        QStringList features;
        const std::pair<OperationDescriptor::Feature, const char *> known[]{
            {OperationDescriptor::Feature::ToolCalling, "tool calling"},
            {OperationDescriptor::Feature::Reasoning, "reasoning"},
            {OperationDescriptor::Feature::StreamingOutput, "streaming output"},
            {OperationDescriptor::Feature::StructuredOutput, "structured output"}
        };
        for (const auto &operation : model.operations)
            if (operation.operation == Operation::Generate)
                for (const auto &[feature, name] : known)
                    if (std::ranges::any_of(operation.features, [feature](const auto &entry) {
                            return entry.feature == feature && entry.support == Support::Supported;
                        }))
                        features << QString::fromLatin1(name);
        values["model-info"] = model.id.model;
        if (!features.isEmpty())
            values["model-info"] += QStringLiteral(" (supports %1)").arg(features.join(", "));
        expanded.context << QStringLiteral("Model: %1").arg(model.id.model);
    }
    if (!context.tools.empty()) {
        QStringList names;
        QStringList descriptions;
        for (const auto &tool : context.tools) {
            names << tool.definition.name;
            descriptions << QStringLiteral("%1: %2").arg(tool.definition.name, tool.definition.description);
            if (clock.isValid() && tool.descriptor.id == ToolId{QStringLiteral("native.time"), QStringLiteral("get_current_time")})
                values["current-timeinfo"] += QStringLiteral(" For the current time, use %1.").arg(tool.definition.name);
        }
        values["tool-discovery"] = QStringLiteral("Available tools: %1.").arg(names.join(", "));
        values["tool-list"] = descriptions.join(u'\n');
        expanded.context << values["tool-discovery"];
    } else {
        expanded.context << QStringLiteral("No tools advertised.");
    }

    // Consume escapes and complete macros together. Inserted values never pass through the matcher.
    static const QRegularExpression token{QStringLiteral(R"(\{\{([a-z][a-z0-9-]*)\}\}|\{([a-z][a-z0-9-]*)\})")};
    qsizetype start = 0;
    for (const auto &match : token.globalMatch(expanded.effective_template)) {
        expanded.text += QStringView(expanded.effective_template).mid(start, match.capturedStart() - start);
        start = match.capturedEnd();
        if (match.hasCaptured(1)) {
            expanded.text += match.capturedView().sliced(1, match.capturedLength() - 2);
            continue;
        }
        const auto name = match.captured(2);
        const auto value = values.constFind(name);
        if (value == values.cend()) {
            expanded.warnings << QStringLiteral("Unknown macro: %1").arg(name);
            expanded.text += match.capturedView();
        } else {
            if (value->isEmpty() && name != "tool-discovery" && name != "tool-list")
                expanded.warnings << QStringLiteral("Unavailable macro: %1").arg(name);
            expanded.text += *value;
        }
    }
    expanded.text += QStringView(expanded.effective_template).mid(start);
    expanded.warnings.removeDuplicates();
    return expanded;
}

} // namespace gloriosus::prompts
