#include "themes.h"

#include <QGuiApplication>
#include <QPalette>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QStyleHints>

#ifdef GLORIOSUS_KDE_COLOR_SCHEME
#include <KColorSchemeManager>
#include <QModelIndex>
#endif

#include <iostream>
#include <memory>

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QQuickStyle::setStyle("Fusion");
    Themes themes;
    const auto nativePalette = app.palette();
    const auto nativeColor = nativePalette.window().color();
    const auto scheme = app.styleHints()->colorScheme();
    const bool nativeDark = scheme == Qt::ColorScheme::Unknown
        ? nativeColor.lightnessF() < nativePalette.text().color().lightnessF()
        : scheme == Qt::ColorScheme::Dark;
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData(R"(
        import QtQuick
        import QtQuick.Controls
        ApplicationWindow {
            readonly property color windowColor: palette.window
            readonly property color controlColor: control.palette.window
            Button { id: control }
        }
    )", {});
    std::unique_ptr<QObject> window(component.create());
    if (!window) {
        std::cerr << component.errorString().toStdString() << '\n';
        return 1;
    }

    const auto expect = [&](const QColor &color, const char *description) {
        QCoreApplication::processEvents();
        if (app.palette().window().color() == color
            && window->property("windowColor").value<QColor>() == color
            && window->property("controlColor").value<QColor>() == color)
            return true;
        std::cerr << description << ": expected " << color.name().toStdString()
                  << ", got app " << app.palette().window().color().name().toStdString()
                  << ", window " << window->property("windowColor").value<QColor>().name().toStdString()
                  << ", control " << window->property("controlColor").value<QColor>().name().toStdString()
                  << '\n';
        return false;
    };

    themes.apply("Coffee", 1);
    if (!expect(QColor(0xf3ede3), "Coffee Light"))
        return 1;
    themes.apply("Coffee", 2);
    if (!expect(QColor(0x241e19), "Coffee Dark"))
        return 1;
    themes.apply("Matrix", 1);
    if (!expect(QColor(0x0d1410), "Dark-only theme in Light mode"))
        return 1;
    themes.apply("Coffee", 0);
    const auto coffeeAuto = nativeDark ? QColor(0x241e19) : QColor(0xf3ede3);
    if (!expect(coffeeAuto, "Coffee Auto after switching from a dark theme"))
        return 1;
    themes.apply("unknown", 0);
    if (!expect(nativeColor, "Fallback to Native Auto"))
        return 1;

#ifdef GLORIOSUS_KDE_COLOR_SCHEME
    auto *manager = KColorSchemeManager::instance();
    if (manager->indexForSchemeId("BreezeDark").isValid()
        && manager->indexForSchemeId("BreezeLight").isValid()) {
        themes.apply("Native", 2);
        if (themes.nativeVariantUnavailable() || manager->activeSchemeId() != "BreezeDark"
            || !expect(app.palette().window().color(), "Native Breeze Dark")) {
            std::cerr << "Native Dark did not apply Breeze Dark\n";
            return 1;
        }
        themes.apply("Native", 1);
        if (themes.nativeVariantUnavailable() || manager->activeSchemeId() != "BreezeLight"
            || !expect(app.palette().window().color(), "Native Breeze Light")) {
            std::cerr << "Native Light did not apply Breeze Light\n";
            return 1;
        }
        themes.apply("Native", 0);
        if (!expect(nativeColor, "Native Auto restored the desktop palette"))
            return 1;
    } else {
        std::cout << "Breeze color schemes unavailable; skipping KDE palette checks\n";
    }
#endif
    return 0;
}
