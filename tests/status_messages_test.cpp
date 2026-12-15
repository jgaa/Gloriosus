#include "statusmessages.h"
#include "../src/app/theme_data.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <iostream>

namespace {

double luminance(const QColor &color)
{
    const auto linear = [](double value) {
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    using namespace gloriosus;
    using Type = StatusMessages::Type;
    auto &messages = StatusMessages::instance();
    for (const auto &theme : ui::themes) {
        for (const auto &palette : {theme.light, theme.dark}) {
            if (!palette.window)
                continue;
            const QColor surface(palette.window);
            QSet<QRgb> colors;
            for (const auto type : {Type::Error, Type::Success, Type::Progress, Type::Yellow, Type::Orange}) {
                const auto color = messages.colorFor(type, surface);
                const auto a = luminance(color) + 0.05;
                const auto b = luminance(surface) + 0.05;
                if (std::max(a, b) / std::min(a, b) < 4.5 || colors.contains(color.rgb())) {
                    std::cerr << "Indistinct status color in " << theme.id << '\n';
                    return 1;
                }
                colors.insert(color.rgb());
            }
        }
    }

    auto old = showStatus(Type::Progress, "First");
    auto current = showStatus(Type::Progress, "Second");
    old->update(Type::Error, "Late error");
    old.reset();
    if (messages.text() != "Second" || messages.type() != Type::Progress) {
        std::cerr << "An obsolete status handle changed the current message\n";
        return 1;
    }

    QElapsedTimer elapsed;
    elapsed.start();
    current->update(Type::Success, "Complete");
    current.reset();
    if (messages.text() != "Complete" || messages.type() != Type::Success) {
        std::cerr << "Short-lived status disappeared on release\n";
        return 1;
    }
    QEventLoop loop;
    QObject::connect(&messages, &StatusMessages::changed, &loop, &QEventLoop::quit);
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    loop.exec();
    if (!messages.text().isEmpty() || elapsed.elapsed() < 3000) {
        std::cerr << "Released status did not respect its minimum display time\n";
        return 1;
    }
    return 0;
}
