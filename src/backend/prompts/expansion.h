#pragma once

#include <gloriosus/model.h>
#include <gloriosus/prompt.h>
#include <gloriosus/tools.h>

#include <QDateTime>
#include <span>

namespace gloriosus::prompts {

QString compose(const QString &parent, const RootTemplate &local);

struct Context {
    QDateTime clock; ///< Invalid if clock data is unauthorized.
    std::optional<ModelDescriptor> model;
    std::span<const AdvertisedTool> tools;
};

ExpandedPrompt expand(QString root, const Context &context);

} // namespace gloriosus::prompts
