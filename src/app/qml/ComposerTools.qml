pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

RowLayout {
    id: tools

    required property ChatModel chat
    required property real uiScale
    required property string helperName
    signal configureHelpers()
    signal pasteRequested()
    readonly property var state: chat.composer
    readonly property int availableTools: state.availableTools ?? 0
    readonly property int enabledTools: state.enabledTools ?? 0
    readonly property bool compact: parent && parent.width < (offersEffort ? 345 : 265) * uiScale
    readonly property bool webOn: (enabledTools & availableTools & 3) !== 0
    readonly property int subset: webOn ? enabledTools & availableTools & 3 : (state.webSubset ?? 3) & availableTools
    readonly property int assistantPolicy: state.assistantContextPolicy ?? 0
    readonly property int policyOverride: chat.chatSettings.contextPolicyOverride ?? -1
    readonly property int lockedPolicy: chat.chatSettings.lockedContextPolicy ?? -1
    readonly property int activePolicy: lockedPolicy >= 0 ? lockedPolicy : policyOverride >= 0 ? policyOverride : assistantPolicy
    readonly property string activePolicyLabel: ContextPolicies.label(activePolicy)
    readonly property bool idle: !chat.commandPending && !chat.generating
    readonly property var groups: [
        { mask: 4 | 8, name: qsTr("Safe tools"), icon: "icons/tools.svg" },
        { mask: 16, name: qsTr("Code execution"), icon: "icons/terminal.svg" },
        { mask: 32, name: qsTr("MCP tools"), icon: "icons/mcp.svg" }
    ]
    readonly property var effort: state.effort ?? ({})
    readonly property bool offersEffort: (effort.schema?.enum?.length ?? 0) > 0
    spacing: 2 * uiScale

    function webLabel(mask: int): string {
        if (mask === 3)
            return qsTr("Search and fetch")
        if (mask === 2)
            return qsTr("Fetch")
        if (mask === 1)
            return qsTr("Search")
        return qsTr("Unavailable")
    }

    function effortLabel(value: string): string {
        switch (value) {
        case "none": return qsTr("Disable reasoning")
        case "minimal": return qsTr("Minimal")
        case "low": return qsTr("Low")
        case "medium": return qsTr("Medium")
        case "high": return qsTr("High")
        case "xhigh": return qsTr("Extra high")
        case "max": return qsTr("Maximum")
        default: return value
        }
    }

    component ComposerButton: ToolButton {
        id: control
        property string help: Accessible.name
        property bool tooltipHovered: hovered
        implicitWidth: Math.max(implicitContentWidth + leftPadding + rightPadding, 28 * tools.uiScale)
        implicitHeight: Math.max(implicitContentHeight + topPadding + bottomPadding, 28 * tools.uiScale)
        display: AbstractButton.IconOnly
        flat: true
        Accessible.name: text
        icon.color: palette.buttonText
        RoundedToolTip {
            uiScale: tools.uiScale
            visible: control.tooltipHovered || control.visualFocus
            text: control.help
        }
    }

    ComposerButton {
        id: insertButton
        objectName: "chatInsert"
        text: "+"
        display: AbstractButton.TextOnly
        Accessible.name: qsTr("Insert into draft")
        help: tools.state.attachmentError || Accessible.name
        onClicked: insertMenu.popup(insertButton, 0, -insertMenu.implicitHeight)
        Menu {
            id: insertMenu
            objectName: "chatInsertMenu"
            title: qsTr("Insert")
            Repeater {
                model: (tools.state.attachmentTypes ?? []).map(type => ({
                    type: type,
                    label: type === 1 ? qsTr("Images…") : type === 3 ? qsTr("Videos…") : qsTr("Audio…"),
                    filter: type === 1 ? qsTr("Images (*.png *.jpg *.jpeg *.gif *.bmp)")
                        : type === 3 ? qsTr("Videos (*.mp4 *.webm)") : qsTr("Audio (*.wav *.mp3 *.flac)")
                }))
                MenuItem {
                    required property var modelData
                    text: modelData.label
                    enabled: tools.idle
                    onTriggered: {
                        mediaFile.chatId = tools.chat.currentChat
                        mediaFile.modelId = tools.state.model
                        mediaFile.attachmentType = modelData.type
                        mediaFile.nameFilters = [modelData.filter]
                        mediaFile.open()
                    }
                }
            }
            MenuItem {
                text: qsTr("Paste text")
                onTriggered: tools.pasteRequested()
            }
            MenuItem {
                text: qsTr("Insert UTF-8 text file…")
                onTriggered: {
                    textFile.chatId = tools.chat.currentChat
                    textFile.open()
                }
            }
        }
    }

    ComposerButton {
        id: settingsButton
        objectName: "chatModelParameters"
        visible: !tools.compact
        text: qsTr("Model settings")
        display: AbstractButton.IconOnly
        icon.source: "icons/settings.svg"
        icon.width: 17 * tools.uiScale
        icon.height: 17 * tools.uiScale
        enabled: tools.idle && !!tools.state.model
        onClicked: parameters.showAt(settingsButton)
    }

    ComposerButton {
        id: webButton
        objectName: "chatWebToggle"
        visible: !tools.compact
        text: tools.webOn ? "✓" : "○"
        icon.source: "icons/network.svg"
        icon.width: 17 * tools.uiScale
        icon.height: 17 * tools.uiScale
        checkable: true
        checked: tools.webOn
        enabled: (tools.availableTools & 3) !== 0 && !tools.chat.commandPending
        Accessible.name: qsTr("Web access")
        help: (tools.webOn ? qsTr("Web access on") : qsTr("Web access off")) + " · " + tools.webLabel(tools.subset)
            + (tools.webOn && tools.chat.generating ? qsTr(". Turning off stops this reply.") : "")
        onClicked: tools.chat.setComposerTool(3)
    }
    ComposerButton {
        id: webDisclosure
        visible: !tools.compact && (tools.availableTools & 3) === 3
        display: AbstractButton.TextOnly
        text: "▾"
        Accessible.name: qsTr("Web access options")
        onClicked: webMenu.popup(webDisclosure, 0, -webMenu.implicitHeight)
    }

    ComposerButton {
        id: brain
        objectName: "chatContextManagement"
        visible: !tools.chat.workflow
        icon.source: "icons/context.svg"
        icon.width: 17 * tools.uiScale
        icon.height: 17 * tools.uiScale
        Accessible.name: qsTr("Context policy")
        Accessible.description: help
        help: (tools.lockedPolicy >= 0 ? qsTr("%1 · Locked").arg(tools.activePolicyLabel) : tools.activePolicyLabel)
            + (tools.state.contextError ? "\n" + tools.state.contextError : tools.state.managingContext
                ? "\n" + qsTr("Managing context…") : "")
        onClicked: contextMenu.popup(brain, 0, -contextMenu.implicitHeight)
    }

    Menu {
        id: contextMenu
        objectName: "chatContextPolicyMenu"
        MenuItem {
            visible: tools.lockedPolicy >= 0
            height: visible ? implicitHeight : 0
            text: qsTr("%1 · Locked").arg(tools.activePolicyLabel)
            enabled: false
        }
        Repeater {
            model: tools.lockedPolicy < 0
                ? [{value: -1, label: qsTr("Assistant default (%1)").arg(ContextPolicies.label(tools.assistantPolicy))}]
                    .concat(ContextPolicies.choices)
                : []
            MenuItem {
                required property var modelData
                objectName: "chatContextPolicyChoice" + modelData.value
                text: modelData.label
                checkable: true
                checked: tools.policyOverride === modelData.value
                enabled: tools.idle && tools.chat.currentChat.length > 0
                onTriggered: tools.chat.setContextPolicy(modelData.value)
            }
        }
        MenuItem {
            visible: tools.activePolicy === 4 && tools.helperName.length === 0
            height: visible ? implicitHeight : 0
            text: qsTr("Configure Smart helper…")
            enabled: tools.idle
            onTriggered: tools.configureHelpers()
        }
    }

    Repeater {
        model: tools.groups
        Item {
            id: group
            required property var modelData
            visible: !tools.compact
            implicitWidth: button.implicitWidth
            implicitHeight: button.implicitHeight

            HoverHandler { id: groupHover }

            ComposerButton {
                id: button
                anchors.fill: parent
                icon.source: group.modelData.icon
                icon.width: 14 * tools.uiScale
                icon.height: 14 * tools.uiScale
                checkable: true
                checked: enabled && (tools.enabledTools & tools.availableTools & group.modelData.mask) !== 0
                enabled: (tools.availableTools & group.modelData.mask) !== 0 && !tools.chat.commandPending
                Accessible.name: group.modelData.name
                tooltipHovered: groupHover.hovered
                help: !enabled ? qsTr("%1 is unavailable").arg(group.modelData.name)
                    : checked ? qsTr("%1 on").arg(group.modelData.name) : qsTr("%1 off").arg(group.modelData.name)
                onClicked: tools.chat.setComposerTool(group.modelData.mask)
            }
        }
    }

    ComposerButton {
        id: overflow
        visible: tools.compact
        objectName: "chatComposerMore"
        display: AbstractButton.TextOnly
        text: "⋯"
        Accessible.name: qsTr("More composer controls")
        onClicked: more.popup(overflow, 0, -more.implicitHeight)

        Menu {
            id: more
            title: qsTr("Composer controls")

            MenuItem {
                text: qsTr("Model settings…")
                enabled: tools.idle && !!tools.state.model
                onTriggered: parameters.showAt(overflow)
            }
            MenuItem {
                text: qsTr("Web access")
                checkable: true
                checked: tools.webOn
                enabled: !tools.chat.commandPending && (tools.availableTools & 3) !== 0
                onTriggered: tools.chat.setComposerTool(3)
            }
            MenuItem {
                text: qsTr("Web access options…")
                enabled: (tools.availableTools & 3) === 3 && !tools.chat.commandPending
                onTriggered: webMenu.popup(overflow, 0, -webMenu.implicitHeight)
            }
            MenuItem {
                text: qsTr("Configure helpers…")
                enabled: tools.idle
                onTriggered: tools.configureHelpers()
            }
            Repeater {
                model: tools.groups
                MenuItem {
                    required property var modelData
                    text: modelData.name
                    checkable: true
                    checked: enabled && (tools.enabledTools & tools.availableTools & modelData.mask) !== 0
                    enabled: (tools.availableTools & modelData.mask) !== 0 && !tools.chat.commandPending
                    onTriggered: tools.chat.setComposerTool(modelData.mask)
                }
            }
            MenuItem {
                visible: tools.offersEffort
                text: qsTr("Effort…")
                enabled: tools.idle
                onTriggered: effortMenu.popup(overflow, 0, -effortMenu.implicitHeight)
            }
        }
    }

    Item { Layout.fillWidth: true; Layout.minimumWidth: 0 }

    ComposerButton {
        id: effortButton
        objectName: "chatEffort"
        Layout.maximumWidth: 145 * tools.uiScale
        visible: !tools.compact && tools.offersEffort
        text: tools.effort.value ? tools.effortLabel(tools.effort.value) : qsTr("Default")
        Accessible.name: qsTr("Reasoning effort")
        Accessible.description: text
        contentItem: RowLayout {
            spacing: 4 * tools.uiScale
            Canvas {
                id: effortGauge
                readonly property color ink: effortButton.palette.buttonText
                Layout.preferredWidth: 15 * tools.uiScale
                Layout.preferredHeight: 15 * tools.uiScale
                onInkChanged: requestPaint()
                onWidthChanged: requestPaint()
                onHeightChanged: requestPaint()
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.reset()
                    ctx.scale(width / 15, height / 15)
                    ctx.strokeStyle = ink
                    ctx.lineWidth = 1.15
                    ctx.lineCap = "round"
                    ctx.beginPath()
                    ctx.arc(7.5, 8.5, 5.4, Math.PI * 0.82, Math.PI * 2.18)
                    ctx.stroke()
                    ctx.beginPath()
                    ctx.moveTo(7.5, 8.5)
                    ctx.lineTo(10.3, 5.7)
                    ctx.stroke()
                }
            }
            Label {
                text: effortButton.text
                elide: Text.ElideRight
                Layout.fillWidth: true
            }
            Label { text: "⌄" }
        }
        help: tools.effort.value ? qsTr("Chat override") : tools.effort.inherited
            ? qsTr("Inherited effort: %1").arg(tools.effortLabel(tools.effort.inherited)) : qsTr("Model default")
        enabled: tools.idle
        onClicked: effortMenu.popup(effortButton, 0, -effortMenu.implicitHeight)
    }

    Menu {
        id: webMenu
        title: qsTr("Web access options")
        Repeater {
            model: [1, 2, 3]
            MenuItem {
                required property int modelData
                text: tools.webLabel(modelData)
                checkable: true
                checked: tools.subset === modelData
                enabled: (tools.availableTools & modelData) === modelData && !tools.chat.commandPending
                onTriggered: tools.chat.setComposerTool(3, modelData)
            }
        }
    }

    Menu {
        id: effortMenu
        title: qsTr("Reasoning effort")
        MenuItem {
            text: tools.effort.inherited
                ? qsTr("Default (%1)").arg(tools.effortLabel(tools.effort.inherited)) : qsTr("Default")
            checkable: true
            checked: !tools.effort.value
            onTriggered: tools.chat.setComposerParameter(tools.effort.key, null)
        }
        Repeater {
            model: tools.effort.schema?.enum ?? []
            MenuItem {
                required property string modelData
                text: tools.effortLabel(modelData)
                checkable: true
                checked: tools.effort.value === modelData
                onTriggered: tools.chat.setComposerParameter(tools.effort.key, modelData)
            }
        }
    }

    ComposerParameters {
        id: parameters
        chat: tools.chat
        uiScale: tools.uiScale
    }

    FileDialog {
        id: textFile
        property string chatId
        title: qsTr("Insert text file")
        nameFilters: [qsTr("Text and Markdown (*.txt *.md)"), qsTr("All files (*)")]
        onAccepted: tools.chat.insertTextFile(chatId, selectedFile)
    }

    FileDialog {
        id: mediaFile
        property string chatId
        property string modelId
        property int attachmentType
        title: qsTr("Select an attachment")
        onAccepted: tools.chat.attachFile(chatId, modelId, selectedFile, attachmentType)
    }

    Connections {
        target: tools.chat
        function onCurrentChatChanged() {
            insertMenu.close()
            more.close()
            webMenu.close()
            contextMenu.close()
            parameters.close()
            effortMenu.close()
        }
    }
}
