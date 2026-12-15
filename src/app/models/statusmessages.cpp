#include "statusmessages.h"
#include "../theme_data.h"

#include <gloriosus/logging.h>

#include <QApplicationStatic>
#include <cmath>
#include <utility>

namespace gloriosus {
namespace {

double luminance(const QColor &color)
{
    const auto linear = [](double value) {
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

} // namespace

Q_APPLICATION_STATIC(StatusMessages, messages)

StatusMessages &StatusMessages::instance()
{
    return *messages;
}

StatusMessages::StatusMessages()
{
    minimum_.setSingleShot(true);
    minimum_.setTimerType(Qt::PreciseTimer);
    minimum_.setInterval(3000);
    connect(&minimum_, &QTimer::timeout, this, &StatusMessages::clearIfReleased);
}

std::unique_ptr<StatusMessages::Handle> showStatus(StatusMessages::Type type, QString text)
{
    return StatusMessages::instance().show(type, std::move(text));
}

std::unique_ptr<StatusMessages::Handle> StatusMessages::show(Type type, QString text)
{
    auto handle = std::unique_ptr<Handle>{new Handle{*this, ++latest_}};
    released_ = false;
    handle->update(type, std::move(text));
    return handle;
}

StatusMessages::Handle::Handle(StatusMessages &owner, quint64 id) : owner_{&owner}, id_{id} {}

void StatusMessages::Handle::update(Type type, QString text)
{
    // A newer status can supersede the display while an operation is still running.
    if (type == Type::Error) {
        LFLOG_ERROR << "Status: " << text.simplified().toStdString();
    } else {
        LFLOG_DEBUG << "Status: " << text.simplified().toStdString();
    }
    if (!owner_ || id_ != owner_->latest_)
        return;
    owner_->type_ = type;
    owner_->text_ = std::move(text);
    owner_->minimum_.start();
    emit owner_->changed();
}

StatusMessages::Handle::~Handle()
{
    if (owner_ && id_ == owner_->latest_) {
        owner_->released_ = true;
        owner_->clearIfReleased();
    }
}

void StatusMessages::clearIfReleased()
{
    if (released_ && !minimum_.isActive() && !text_.isEmpty()) {
        text_.clear();
        emit changed();
    }
}

QColor StatusMessages::colorFor(Type type, const QColor &background) const
{
    const double surface = luminance(background);
    const bool dark = surface < std::sqrt(1.05 * 0.05) - 0.05;
    const auto &colors = dark ? ui::status_dark : ui::status_light;
    QColor ink;
    switch (type) {
    case Type::Error: ink = QColor(colors.error); break;
    case Type::Success: ink = QColor(colors.success); break;
    case Type::Progress: ink = QColor(colors.progress); break;
    case Type::Yellow: ink = QColor(colors.yellow); break;
    case Type::Orange: ink = QColor(colors.orange); break;
    }
    // Native desktop palettes can have mid-tone surfaces. Preserve contrast there too.
    for (int step = 0; step < 16; ++step) {
        const double foreground = luminance(ink);
        const double ratio = dark ? (foreground + 0.05) / (surface + 0.05)
                                  : (surface + 0.05) / (foreground + 0.05);
        if (ratio >= 4.5)
            return ink;
        ink = dark ? ink.lighter(115) : ink.darker(115);
    }
    return dark ? Qt::white : Qt::black;
}

} // namespace gloriosus
