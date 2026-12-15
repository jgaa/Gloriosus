pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore

ApplicationWindow {
    id: window

    required property string factoryRootPrompt
    required property real baseFontPointSize
    required property url preferencesUrl
    required property string qtVersion
    required property ChatModel chatModel
    required property ChatModel workflowModel
    required property AssistantModel assistantModel
    required property ApprovalModel approvalModel
    required property LogModel logModel
    required property ModelCatalog modelCatalog
    property ModelHubModel modelHubModel
    property StatusMessages statusMessages
    required property McpModel mcpModel
    required property ProxyModel proxyModel
    required property SearchModel searchModel
    required property TranslateModel translateModel
    property VoiceModel voiceModel
    property TranscriptModel transcriptModel
    property TranscriptCleanupSettings transcriptCleanupSettings
    required property string defaultInternalLevel
    required property string builtInToolsMarkdown
    property bool luauAvailable: false
    readonly property var scales: [75, 100, 125, 150, 200]
    readonly property int scaleIndex: scales.includes(appearance.scale) ? scales.indexOf(appearance.scale) : 1
    readonly property real uiScale: scales[scaleIndex] / 100
    readonly property bool narrow: width < 720 * uiScale
    readonly property bool compact: narrow || appearance.sidebarCollapsed
    property string route: "chat"

    function navigate(destination: string, action: var): void {
        const open = () => {
            window.route = destination
            if (action)
                action()
        }
        if (route === "settings" && destination !== route)
            settingsPane.leaveSection(open)
        else if (route === "notes" && destination !== route)
            notesPane.leave(open)
        else
            open()
    }

    onClosing: close => {
        if (route === "settings" && settingsPane.needsLeaveGuard) {
            close.accepted = false
            settingsPane.leaveSection(() => Qt.callLater(window.close))
        } else if (route === "notes" && notesPane.dirty) {
            close.accepted = false
            notesPane.leave(() => Qt.callLater(window.close))
        } else if (transcriptPane.dirty) {
            close.accepted = false
            transcriptPane.leaveEdit(() => Qt.callLater(window.close))
        }
    }
    readonly property var featureDestinations: [
        { route: "image", label: qsTr("Image"), description: qsTr("Generate images from prompts. This feature is being developed.") }
    ]
    readonly property var primaryDestinations: [
        { route: "chat", label: qsTr("Chat") },
        { route: "workflows", icon: "skills", label: qsTr("Workflows") },
        { route: "translate", label: qsTr("Translate") }
    ].concat(featureDestinations, [
        { route: "dictation", icon: "voice", label: qsTr("Transcript") },
        { route: "notes", label: qsTr("Notes") }
    ])
    readonly property var destinations: primaryDestinations.concat([{ route: "settings" }])

    component RailButton: NavigationButton {
        width: railItems.width
        compact: window.compact
        uiScale: window.uiScale

        onActiveFocusChanged: {
            if (activeFocus) {
                const top = mapToItem(railItems, 0, 0).y
                rail.contentY = Math.max(top + height - rail.height, Math.min(rail.contentY, top), 0)
            }
        }
    }

    width: 1366
    height: 768
    minimumWidth: Math.min(420, Screen.desktopAvailableWidth)
    minimumHeight: Math.min(320, Screen.desktopAvailableHeight)
    visible: true
    title: qsTr("Gloriosus")
    font.pointSize: baseFontPointSize * uiScale

    Settings {
        id: appearance
        objectName: "appearanceSettings"
        location: window.preferencesUrl
        category: "appearance"
        property int scale: 100
        property bool sidebarCollapsed: false
        property string theme: "Native"
        property int mode: 0

        Component.onCompleted: Themes.apply(theme, mode)
        onThemeChanged: Themes.apply(theme, mode)
        onModeChanged: Themes.apply(theme, mode)
    }

    Settings {
        id: general
        location: window.preferencesUrl
        category: "general"
        property bool enterToSend: true
    }

    Settings {
        id: chatLayout
        location: window.preferencesUrl
        category: "chat"
        property real sidebarWidth: 250
        property alias composerHeight: chatPane.composerHeight
    }

    Settings {
        id: workflowLayout
        location: window.preferencesUrl
        category: "workflows"
        property real sidebarWidth: 250
        property alias composerHeight: workflowPane.composerHeight
    }

    Settings {
        id: mcpLayout
        location: window.preferencesUrl
        category: "mcp"
        property real sidebarWidth: 250
    }

    Settings {
        id: assistantsLayout
        location: window.preferencesUrl
        category: "assistants"
        property real sidebarWidth: 250
    }

    Action {
        id: settingsAction
        text: qsTr("Settings")
        shortcut: StandardKey.Preferences
        onTriggered: window.navigate("settings", null)
    }

    Action {
        id: collapseAction
        text: qsTr("Collapse navigation")
        enabled: !window.narrow
        checkable: true
        checked: appearance.sidebarCollapsed
        onTriggered: appearance.sidebarCollapsed = checked
    }

    Action {
        id: zoomOut
        text: qsTr("Zoom out")
        shortcut: StandardKey.ZoomOut
        enabled: window.scaleIndex > 0
        onTriggered: appearance.scale = window.scales[window.scaleIndex - 1]
    }

    Action {
        id: zoomIn
        text: qsTr("Zoom in")
        shortcut: StandardKey.ZoomIn
        enabled: window.scaleIndex < window.scales.length - 1
        onTriggered: appearance.scale = window.scales[window.scaleIndex + 1]
    }

    Action {
        id: resetScale
        text: qsTr("Reset scale to 100%")
        shortcut: "Ctrl+0"
        onTriggered: appearance.scale = 100
    }

    Action {
        id: quitAction
        text: qsTr("&Quit")
        shortcut: StandardKey.Quit
        onTriggered: window.close()
    }

    menuBar: MenuBar {
        Menu {
            title: qsTr("&File")
            MenuItem { action: settingsAction }
            MenuSeparator {}
            MenuItem { action: quitAction }
        }

        Menu {
            title: qsTr("&View")
            Menu {
                title: qsTr("Scale")
                MenuItem { action: zoomIn }
                MenuItem { action: zoomOut }
                MenuItem { action: resetScale }
            }
            MenuItem { action: collapseAction }
        }

        Menu {
            title: qsTr("&Help")
            MenuItem {
                objectName: "aboutMenuItem"
                text: qsTr("&About")
                onTriggered: aboutDialog.open()
            }
        }
    }

    footer: ToolBar {
        objectName: "statusBar"
        implicitHeight: 34 * window.uiScale

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 6 * window.uiScale
            anchors.rightMargin: 6 * window.uiScale
            spacing: 2 * window.uiScale

            ApprovalAlarm {
                objectName: "statusApprovalAlarm"
                visible: window.approvalModel.requests.length > 0
                uiScale: window.uiScale
                Layout.fillHeight: true
                description: qsTr("%n pending tool approval(s). Review the next request.", "", window.approvalModel.requests.length)
                onClicked: {
                    const next = window.approvalModel.nextChat()
                    if (next.length > 0) {
                        const workflow = window.workflowModel.chats.some(row => row.key === next)
                        const session = workflow ? window.workflowModel : window.chatModel
                        window.navigate(workflow ? "workflows" : "chat", () => session.selectChat(next))
                    }
                }
            }
            ToolButton {
                objectName: "transcript-recording-indicator"
                visible: (window.transcriptModel?.listening ?? false) || (window.transcriptModel?.paused ?? false)
                text: window.transcriptModel?.status ?? qsTr("Recording")
                icon.source: "icons/voice.svg"
                Accessible.name: qsTr("Return to Transcript recording controls")
                onClicked: window.navigate("dictation", null)
            }
            Label {
                id: statusMessage
                objectName: "statusMessage"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                leftPadding: 6 * window.uiScale
                rightPadding: 6 * window.uiScale
                text: window.statusMessages?.text ?? ""
                textFormat: Text.PlainText
                maximumLineCount: 1
                elide: Text.ElideRight
                color: window.statusMessages
                    ? window.statusMessages.colorFor(window.statusMessages.type, palette.window)
                    : palette.windowText
                background: Rectangle {
                    visible: !!statusMessage.text
                    color: statusMessage.palette.window
                    radius: Themes.cornerRadius * window.uiScale
                }
                Accessible.name: text
                HoverHandler { id: statusHover }
                RoundedToolTip {
                    uiScale: window.uiScale
                    visible: statusMessage.truncated && statusHover.hovered
                    text: statusMessage.text
                }
            }
            ToolButton {
                action: zoomOut
                text: "−"
                Accessible.name: zoomOut.text
                Layout.fillHeight: true
            }
            TextField {
                id: zoomPercentage
                objectName: "zoomPercentage"
                text: qsTr("%1%").arg(window.scales[window.scaleIndex])
                readOnly: true
                hoverEnabled: true
                horizontalAlignment: TextInput.AlignHCenter
                Layout.preferredWidth: 68 * window.uiScale
                Accessible.name: qsTr("UI scale")

                RoundedToolTip {
                    uiScale: window.uiScale
                    visible: zoomPercentage.hovered
                    text: qsTr("Double-click to reset scale to 100%")
                }

                MouseArea {
                    anchors.fill: parent
                    onDoubleClicked: resetScale.trigger()
                }
            }
            ToolButton {
                action: zoomIn
                text: "+"
                Accessible.name: zoomIn.text
                Layout.fillHeight: true
            }
        }
    }

    Item {
        // Cover the status bar as well as the scrollable content.
        parent: window.contentItem.parent
        anchors.fill: parent
        z: 1

        WheelHandler {
            acceptedModifiers: Qt.ControlModifier
            target: null

            property int remainder: 0

            onWheel: function(event) {
                remainder += event.angleDelta.y
                const steps = Math.trunc(remainder / 120)
                remainder -= steps * 120
                if (steps !== 0) {
                    const index = Math.max(0, Math.min(window.scales.length - 1, window.scaleIndex + steps))
                    appearance.scale = window.scales[index]
                }
            }
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Pane {
            id: navigationPane
            objectName: "navigationPane"
            Layout.fillHeight: true
            Layout.preferredWidth: (window.compact ? 56 : 184) * window.uiScale
            padding: 6 * window.uiScale

            background: Rectangle {
                color: navigationPane.palette.alternateBase
                border.color: navigationPane.palette.mid
            }

            ColumnLayout {
                anchors.fill: parent
                spacing: 6 * window.uiScale

                ToolButton {
                    id: navigationToggle
                    objectName: "navigationToggle"
                    Layout.preferredWidth: 36 * window.uiScale
                    Layout.preferredHeight: 36 * window.uiScale
                    icon.source: "icons/menu.svg"
                    icon.width: 22 * window.uiScale
                    icon.height: 22 * window.uiScale
                    enabled: collapseAction.enabled
                    hoverEnabled: true
                    Accessible.name: window.compact ? qsTr("Expand navigation") : collapseAction.text

                    RoundedToolTip {
                        uiScale: window.uiScale
                        visible: navigationToggle.hovered
                        text: navigationToggle.Accessible.name
                    }
                    onClicked: collapseAction.trigger()
                }

                ScrollView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: availableWidth
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                    Flickable {
                        id: rail
                        contentHeight: railItems.height
                        boundsBehavior: Flickable.StopAtBounds
                        clip: true

                        Column {
                            id: railItems
                            width: rail.width

                            Column {
                                id: primaryRailItems
                                width: parent.width
                                spacing: 4 * window.uiScale

                                Repeater {
                                    model: window.primaryDestinations

                                    RailButton {
                                        required property var modelData
                                        objectName: "nav-" + modelData.route
                                        label: modelData.label
                                        icon.source: "icons/" + (modelData.icon ?? modelData.route) + ".svg"
                                        highlighted: window.route === modelData.route
                                        enabled: window.route !== "settings" || !settingsPane.sectionBusy
                                        onClicked: window.navigate(modelData.route, null)
                                    }
                                }
                            }

                            Item {
                                width: parent.width
                                height: Math.max(20 * window.uiScale, rail.height - primaryRailItems.height - footerRailItems.height)
                            }

                            Column {
                                id: footerRailItems
                                width: parent.width
                                spacing: 4 * window.uiScale

                                RailButton {
                                    objectName: "nav-settings"
                                    label: settingsAction.text
                                    icon.source: "icons/gear.svg"
                                    highlighted: window.route === "settings"
                                    onClicked: settingsAction.trigger()
                                }

                                RailButton {
                                    objectName: "nav-github"
                                    label: qsTr("GitHub")
                                    icon.source: "icons/github.svg"
                                    onClicked: Qt.openUrlExternally("https://github.com/jgaa/Gloriosus")
                                }

                                RailButton {
                                    objectName: "nav-about"
                                    label: qsTr("About")
                                    icon.source: "icons/info.svg"
                                    onClicked: aboutDialog.open()
                                }
                            }
                        }
                    }
                }
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: window.destinations.findIndex(destination => destination.route === window.route)

            ChatPane {
                id: chatPane
                enterToSend: general.enterToSend
                onVisibleChanged: if (visible) window.chatModel.refreshComposer()
                objectName: "pane-chat"
                chat: window.chatModel
                assistants: window.assistantModel
                voice: window.voiceModel
                approvals: window.approvalModel
                sidebarWidth: chatLayout.sidebarWidth
                onSidebarWidthAdjusted: width => chatLayout.sidebarWidth = width
                uiScale: window.uiScale
                onOpenModelsRequested: window.navigate("settings", () => settingsPane.openSection("models"))
                onOpenAssistantsRequested: window.navigate("settings", () => settingsPane.openSection("assistants"))
                onOpenNoteRequested: (chatId, answerId, title, markdown, privateNote) =>
                    window.navigate("notes", () => notesPane.fromAnswer(chatId, answerId, title, markdown, privateNote))
            }

            ChatPane {
                id: workflowPane
                objectName: "pane-workflows"
                composerHeight: 255
                enterToSend: general.enterToSend
                onVisibleChanged: if (visible) window.workflowModel.refreshComposer()
                chat: window.workflowModel
                assistants: window.assistantModel
                voice: window.voiceModel
                approvals: window.approvalModel
                sidebarWidth: workflowLayout.sidebarWidth
                onSidebarWidthAdjusted: width => workflowLayout.sidebarWidth = width
                uiScale: window.uiScale
                onOpenModelsRequested: window.navigate("settings", () => settingsPane.openSection("models"))
                onOpenAssistantsRequested: window.navigate("settings", () => settingsPane.openSection("assistants"))
                onOpenNoteRequested: (workflowId, answerId, title, markdown, privateNote) =>
                    window.navigate("notes", () => notesPane.fromAnswer(workflowId, answerId, title, markdown, privateNote))
            }

            TranslatePane {
                objectName: "pane-translate"
                translator: window.translateModel
                voice: window.voiceModel
                uiScale: window.uiScale
                onOpenSettingsRequested: window.navigate("settings", () => settingsPane.openSection("translate"))
            }

            Repeater {
                model: window.featureDestinations

                FeaturePane {
                    required property var modelData
                    objectName: "pane-" + modelData.route
                    title: modelData.label
                    description: modelData.description
                    uiScale: window.uiScale
                }
            }

            TranscriptPane {
                id: transcriptPane
                objectName: "pane-dictation"
                transcript: window.transcriptModel
                workflows: window.workflowModel
                voice: window.voiceModel
                uiScale: window.uiScale
                onOpenVoiceRequested: window.navigate("settings", () => settingsPane.openSection("voice"))
                onOpenCleanupRequested: window.navigate("settings", () => settingsPane.openSection("voice"))
                onOpenWorkflowRequested: window.navigate("workflows", null)
            }

            NotesPane {
                id: notesPane
                objectName: "pane-notes"
                chat: window.chatModel
                uiScale: window.uiScale
            }

            SettingsPane {
                id: settingsPane
                proxyModel: window.proxyModel
                searchModel: window.searchModel
                modelHub: window.modelHubModel
                translator: window.translateModel
                voice: window.voiceModel
                cleanupSettings: window.transcriptCleanupSettings
                approvals: window.approvalModel
                factoryRootPrompt: window.factoryRootPrompt
                builtInToolsMarkdown: window.builtInToolsMarkdown
                luauAvailable: window.luauAvailable
                enterToSend: general.enterToSend
                onEnterToSendRequested: enabled => general.enterToSend = enabled
                objectName: "settingsPane"
                uiScale: window.uiScale
                preferencesUrl: window.preferencesUrl
                defaultInternalLevel: window.defaultInternalLevel
                scales: window.scales
                scaleIndex: window.scaleIndex
                themeId: appearance.theme
                colorMode: appearance.mode
                onThemeRequested: value => {
                    appearance.theme = value
                    appearance.sync()
                }
                onColorModeRequested: value => {
                    appearance.mode = value
                    appearance.sync()
                }
                sidebarCollapsed: appearance.sidebarCollapsed
                onScaleRequested: value => appearance.scale = value
                onSidebarRequested: collapsed => appearance.sidebarCollapsed = collapsed

                mcpPage: McpPane {
                    objectName: "pane-tools"
                    mcp: window.mcpModel
                    uiScale: window.uiScale
                    sidebarWidth: mcpLayout.sidebarWidth
                    onSidebarWidthAdjusted: width => mcpLayout.sidebarWidth = width
                }

                assistantsPage: AssistantsPane {
                    objectName: "pane-assistants"
                    catalog: window.assistantModel
                    models: window.chatModel.models
                    modelAvailability: window.chatModel.loadingModels ? "" : window.chatModel.modelAvailability
                    uiScale: window.uiScale
                    sidebarWidth: assistantsLayout.sidebarWidth
                    onSidebarWidthAdjusted: width => assistantsLayout.sidebarWidth = width
                    onOpenModelsRequested: settingsPane.openSection("models")
                }

                modelsPage: ModelsPane {
                    objectName: "pane-models"
                    uiScale: window.uiScale
                    catalog: window.modelCatalog
                }

                logViewerPage: LogPane {
                    objectName: "pane-log"
                    uiScale: window.uiScale
                    logModel: window.logModel
                }
            }
        }
    }

    AboutDialog {
        id: aboutDialog
        objectName: "aboutDialog"
        anchors.centerIn: parent
        width: Math.min(560 * window.uiScale, window.width - 24)
        height: Math.min(implicitHeight, window.height - 24)
        uiScale: window.uiScale
        qtVersion: window.qtVersion
    }
}
