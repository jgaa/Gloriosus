#include "themes.h"
#include "statusmessages.h"
#include "../theme_data.h"

#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QPalette>
#include <QStyleHints>

#ifdef GLORIOSUS_KDE_COLOR_SCHEME
#include <KColorSchemeManager>
#include <QModelIndex>
#endif

namespace {

using gloriosus::ui::themes;

enum Mode { Automatic, Light, Dark };

bool paletteIsDark()
{
    const auto palette = QGuiApplication::palette();
    return palette.window().color().lightnessF() < palette.text().color().lightnessF();
}

QPalette makePalette(const gloriosus::ui::ThemeColors &colors)
{
    const QColor text(colors.text);
    const QColor button(colors.raised);
    const QColor accent(colors.accent);
    const QColor secondary(colors.secondary);
    QPalette palette(button);

    palette.setColor(QPalette::Window, QColor(colors.window));
    palette.setColor(QPalette::WindowText, text);
    palette.setColor(QPalette::Base, QColor(colors.surface));
    palette.setColor(QPalette::AlternateBase, QColor(colors.sidebar));
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::Button, button);
    palette.setColor(QPalette::ButtonText, text);
    palette.setColor(QPalette::BrightText, QColor(colors.selected_text));
    palette.setColor(QPalette::Highlight, accent);
    palette.setColor(QPalette::HighlightedText, QColor(colors.selected_text));
    palette.setColor(QPalette::Accent, accent);
    palette.setColor(QPalette::Link, accent);
    palette.setColor(QPalette::LinkVisited, accent);
    palette.setColor(QPalette::PlaceholderText, secondary);
    palette.setColor(QPalette::ToolTipBase, button);
    palette.setColor(QPalette::ToolTipText, text);
    palette.setColor(QPalette::Light, button.lighter(120));
    palette.setColor(QPalette::Midlight, button.lighter(110));
    palette.setColor(QPalette::Mid, QColor(colors.border));
    palette.setColor(QPalette::Dark, button.darker(130));
    palette.setColor(QPalette::Shadow, QColor(colors.border).darker(150));

    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText,
                            QPalette::PlaceholderText, QPalette::HighlightedText}) {
        palette.setColor(QPalette::Disabled, role, secondary);
    }
    palette.setColor(QPalette::Disabled, QPalette::Highlight, button);
    return palette;
}

} // namespace

Themes::Themes(QObject *parent) : QObject(parent), nativeDark_(paletteIsDark())
{
    qGuiApp->installEventFilter(this);
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &Themes::refresh);
}

QVariantList Themes::entries() const
{
    QVariantList items;
    for (const auto &theme : themes) {
        items.append(QVariantMap{
            {"id", QString::fromLatin1(theme.id)},
            {"name", QCoreApplication::translate("Appearance", theme.name)},
            {"description", QCoreApplication::translate("Appearance", theme.description)},
            {"darkOnly", theme.dark_only},
        });
    }
    return items;
}

int Themes::cornerRadius() const
{
    return themes[themeIndex_].corner_radius;
}

bool Themes::nativeVariantUnavailable() const
{
    if (themeIndex_ != 0 || mode_ == Automatic)
        return false;
    return (mode_ == Dark) != paletteIsDark();
}

void Themes::apply(const QString &themeId, int mode)
{
    int index = 0;
    for (std::size_t i = 0; i < themes.size(); ++i) {
        if (themeId == QLatin1String(themes[i].id)) {
            index = static_cast<int>(i);
            break;
        }
    }

    const int validatedMode = mode == Light || mode == Dark ? mode : Automatic;
    if (index == themeIndex_ && validatedMode == mode_)
        return;

    const bool wasNative = themeIndex_ == 0;
    themeIndex_ = index;
    mode_ = validatedMode;

    auto *hints = QGuiApplication::styleHints();
    const int nativeMode = themeIndex_ == 0 ? mode_ : Automatic;
    if (themeIndex_ == 0 || wasNative) {
        hints->setColorScheme(nativeMode == Light ? Qt::ColorScheme::Light
                            : nativeMode == Dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Unknown);
        // Clear our previous palette before asking the platform or KDE for a native one.
        QPalette nativePalette;
        nativePalette.setResolveMask(0);
        QGuiApplication::setPalette(nativePalette);

#ifdef GLORIOSUS_KDE_COLOR_SCHEME
        auto *manager = KColorSchemeManager::instance();
        // Keep the choice in the current Gloriosus profile.
        manager->setAutosaveChanges(false);
        const auto id = nativeMode == Light ? QStringLiteral("BreezeLight")
                      : nativeMode == Dark ? QStringLiteral("BreezeDark") : QString();
        const auto scheme = manager->indexForSchemeId(id);
        if (!id.isEmpty() && scheme.isValid()) {
            manager->activateScheme(scheme);
        } else if (!manager->activeSchemeId().isEmpty()) {
            manager->activateScheme(QModelIndex());
            QGuiApplication::setPalette(nativePalette);
        }
#endif
        if (nativeMode == Automatic)
            nativeDark_ = paletteIsDark();
    }
    refresh();
}

bool Themes::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == qGuiApp && event->type() == QEvent::ApplicationPaletteChange && themeIndex_ == 0) {
        if (mode_ == Automatic)
            nativeDark_ = paletteIsDark();
        emit changed();
    }
    return QObject::eventFilter(watched, event);
}

void Themes::refresh()
{
    if (themeIndex_ != 0) {
        const auto &theme = themes[themeIndex_];
        const auto scheme = QGuiApplication::styleHints()->colorScheme();
        const bool systemDark = scheme == Qt::ColorScheme::Unknown
            ? nativeDark_ : scheme == Qt::ColorScheme::Dark;
        const bool dark = theme.dark_only || mode_ == Dark || (mode_ == Automatic && systemDark);
        QGuiApplication::setPalette(makePalette(dark ? theme.dark : theme.light));
    }
    emit changed();
}

QColor Themes::avatarText() const
{
    return QColor(gloriosus::ui::avatar_text);
}

QColor Themes::avatarColor(unsigned index, const QColor &surface) const
{
    const auto &colors = surface.lightnessF() < 0.5 ? gloriosus::ui::avatar_dark : gloriosus::ui::avatar_light;
    return QColor(colors[index % colors.size()]);
}

QColor Themes::statusColor(int tone, const QColor &surface) const
{
    using Messages = gloriosus::StatusMessages;
    return Messages::instance().colorFor(static_cast<Messages::Type>(tone), surface);
}
