#include "local_profile.h"

#include <QHash>
#include <QSet>

#include <stdexcept>

namespace gloriosus::local_llama {
namespace {

void require(bool valid, const char *reason)
{
    if (!valid)
        throw std::invalid_argument{reason};
}

int integer(const QJsonValue &value, int minimum, int maximum)
{
    const auto number = value.toInt(minimum - 1);
    require(number >= minimum && number <= maximum, "A local llama.cpp load option is outside its supported range.");
    return number;
}

void apply_load_options(LoadOptions &options, const QJsonObject &values)
{
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (it.key() == u"context")
            options.context = integer(it.value(), 1, 1'048'576);
        else if (it.key() == u"threads")
            options.threads = integer(it.value(), 1, 256);
        else if (it.key() == u"gpu_layers")
            options.gpu_layers = integer(it.value(), -2, 1024);
        else if (it.key() == u"slots")
            options.slot_count = integer(it.value(), 1, 64);
        else if (it.key() == u"flash_attention") {
            using Flash = LoadOptions::FlashAttention;
            const auto value = it.value().toString();
            if (value == u"auto")
                options.flash_attention = Flash::Auto;
            else if (value == u"on")
                options.flash_attention = Flash::Enabled;
            else if (value == u"off")
                options.flash_attention = Flash::Disabled;
            else
                throw std::invalid_argument{"Invalid flash attention mode."};
        } else {
            throw std::invalid_argument{"Unknown local llama.cpp load option."};
        }
    }
}

} // namespace

Profile default_profile(ProviderId provider)
{
    require(provider.isValid(), "Select a configured local provider.");
    const ResidencyGroupId id{QUuid::createUuid()};
    return {provider, id, {}, {{id, provider, QStringLiteral("Default")}}, {}};
}

void validate_profile(const Profile &profile)
{
    require(profile.provider.isValid() && profile.default_group.isValid(), "The local provider is missing its default residency group.");
    LoadOptions parsed;
    apply_load_options(parsed, profile.load_defaults);
    QHash<QUuid, const ResidencyGroup *> groups;
    for (const auto &group : profile.groups) {
        require(group.id.isValid() && group.provider == profile.provider && !groups.contains(group.id.value),
                "A residency group has an invalid or foreign identifier.");
        require(!group.name.trimmed().isEmpty() && group.name.size() <= 256 && !group.name.contains(QChar::Null),
                "Enter a residency group name.");
        require(group.max_loaded_models > 0, "Residency group capacity must be positive.");
        require(!group.idle_timeout || group.idle_timeout->count() > 0, "Residency idle timeout must be positive.");
        apply_load_options(parsed, group.load_defaults);
        groups.insert(group.id.value, &group);
    }
    require(groups.contains(profile.default_group.value), "The default residency group cannot be removed.");
    QSet<QString> models;
    QHash<QUuid, int> preloads;
    for (const auto &model : profile.models) {
        require(model.id.provider == profile.provider && !model.id.model.trimmed().isEmpty() &&
                    !models.contains(model.id.model), "A local model has an invalid or foreign identifier.");
        const auto group = groups.value(model.residency_group.value);
        require(group != nullptr, "Assign each local model to a residency group on the same provider.");
        require(!model.preload || ++preloads[model.residency_group.value] <= group->max_loaded_models,
                "A residency group has more preload models than capacity.");
        apply_load_options(parsed, model.load_overrides);
        models.insert(model.id.model);
    }
}

LoadOptions resolve_load_options(const QJsonObject &provider, const QJsonObject &group, const QJsonObject &model)
{
    LoadOptions options;
    apply_load_options(options, provider);
    apply_load_options(options, group);
    apply_load_options(options, model);
    return options;
}

} // namespace gloriosus::local_llama
