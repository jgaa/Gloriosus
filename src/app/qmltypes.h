#pragma once

#include "approvalmodel.h"
#include "chatmodel.h"
#include "logmodel.h"
#include "modelcatalog.h"
#include "mcpmodel.h"
#include "themes.h"

#include <QFont>
#include <QtQml/qqmlregistration.h>

namespace gloriosus {

class ChatMarkdown : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    using QObject::QObject;

    Q_INVOKABLE QString render(const QString &source, const QFont &font) const;
};

struct ApprovalModelQml {
    Q_GADGET
    QML_FOREIGN(ApprovalModel)
    QML_NAMED_ELEMENT(ApprovalModel)
    QML_UNCREATABLE("The application owns the approval model")
};

struct ChatModelQml {
    Q_GADGET
    QML_FOREIGN(ChatModel)
    QML_NAMED_ELEMENT(ChatModel)
    QML_UNCREATABLE("The application owns the chat model")
};

struct LogModelQml {
    Q_GADGET
    QML_FOREIGN(LogModel)
    QML_NAMED_ELEMENT(LogModel)
    QML_UNCREATABLE("The application owns the log model")
};

struct McpModelQml {
    Q_GADGET
    QML_FOREIGN(McpModel)
    QML_NAMED_ELEMENT(McpModel)
    QML_UNCREATABLE("The application owns the MCP model")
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
