#pragma once

#include "logmodel.h"
#include "modelcatalog.h"
#include "themes.h"

#include <QtQml/qqmlregistration.h>

namespace gloriosus {

struct LogModelQml {
    Q_GADGET
    QML_FOREIGN(LogModel)
    QML_NAMED_ELEMENT(LogModel)
    QML_UNCREATABLE("The application owns the log model")
};

struct ModelCatalogQml {
    Q_GADGET
    QML_FOREIGN(ModelCatalog)
    QML_NAMED_ELEMENT(ModelCatalog)
    QML_UNCREATABLE("The application owns the model catalog")
};

struct ThemesQml {
    Q_GADGET
    QML_FOREIGN(Themes)
    QML_NAMED_ELEMENT(Themes)
    QML_SINGLETON
};

} // namespace gloriosus
