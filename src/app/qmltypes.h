#pragma once

#include "approvalmodel.h"
#include "assistantmodel.h"
#include "chatmodel.h"
#include "logmodel.h"
#include "modelcatalog.h"
#include "modelhubmodel.h"
#include "mcpmodel.h"
#include "themes.h"
#include "statusmessages.h"
#include "proxymodel.h"
#include "searchmodel.h"
#include "voicemodel.h"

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

struct AssistantModelQml {
    Q_GADGET
    QML_FOREIGN(AssistantModel)
    QML_NAMED_ELEMENT(AssistantModel)
    QML_UNCREATABLE("The application owns the assistant model")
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

struct ModelHubModelQml {
    Q_GADGET
    QML_FOREIGN(ModelHubModel)
    QML_NAMED_ELEMENT(ModelHubModel)
    QML_UNCREATABLE("The application owns the Model Hub")
};

struct ProxyModelQml {
    Q_GADGET
    QML_FOREIGN(ProxyModel)
    QML_NAMED_ELEMENT(ProxyModel)
    QML_UNCREATABLE("The application owns the proxy model")
};

struct SearchModelQml {
    Q_GADGET
    QML_FOREIGN(SearchModel)
    QML_NAMED_ELEMENT(SearchModel)
    QML_UNCREATABLE("The application owns the search model")
};

struct VoiceModelQml {
    Q_GADGET
    QML_FOREIGN(VoiceModel)
    QML_NAMED_ELEMENT(VoiceModel)
    QML_UNCREATABLE("The application owns the voice model")
};

struct StatusMessagesQml {
    Q_GADGET
    QML_FOREIGN(StatusMessages)
    QML_NAMED_ELEMENT(StatusMessages)
    QML_UNCREATABLE("The application owns the status messages")
};

struct ThemesQml {
    Q_GADGET
    QML_FOREIGN(Themes)
    QML_NAMED_ELEMENT(Themes)
    QML_SINGLETON
};

} // namespace gloriosus
