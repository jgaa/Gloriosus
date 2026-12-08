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
    required property ApprovalModel approvalModel
    required property LogModel logModel
    required property ModelCatalog modelCatalog
    required property McpModel mcpModel
    required property string defaultInternalLevel
    readonly property var scales: [75, 100, 125, 150, 200]
    readonly property int scaleIndex: scales.includes(appearance.scale) ? scales.indexOf(appearance.scale) : 1
    readonly property real uiScale: scales[scaleIndex] / 100
    readonly property bool narrow: width < 720 * uiScale
    readonly property bool compact: narrow || appearance.sidebarCollapsed
    property string route: "chat"
    readonly property var featureDestinations: [
        { route: "translate", label: qsTr("Translate"), description: qsTr("Translate text between languages. This feature is being developed.") },
        { route: "image", label: qsTr("Image"), description: qsTr("Generate images from prompts. This feature is being developed.") },
        { route: "hub", label: qsTr("Hub"), description: qsTr("Organize workflows and scheduled tasks. This feature is being developed.") }
    ]
    readonly property var destinations: [{ route: "chat", label: qsTr("Chat") }].concat(featureDestinations, [
        { route: "tools", label: qsTr("Tools") },
        { route: "models", label: qsTr("Models") },
        { route: "log", label: qsTr("Log") },
        { route: "settings", label: qsTr("Settings") }
    ])

    width: 1366
    height: 768
    minimumWidth: Math.min(420, Screen.desktopAvailableWidth)
    minimumHeight: Math.min(320, Screen.desktopAvailableHeight)
    visible: true
    title: qsTr("Gloriosus")
    font.pointSize: baseFontPointSize * uiScale

    Settings {
        id: appearance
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
        id: mcpLayout
        location: window.preferencesUrl
        category: "mcp"
        property real sidebarWidth: 250
    }

    Action {
        id: settingsAction
        text: qsTr("Settings")
        shortcut: StandardKey.Preferences
        onTriggered: window.route = "settings"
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
        onTriggered: Qt.quit()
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
                description: qsTr("%n pending tool approval(s). Go to the next chat.", "", window.approvalModel.requests.length)
                onClicked: {
                    const next = window.approvalModel.nextChat()
                    if (next.length > 0) {
                        window.route = "chat"
                        window.chatModel.selectChat(next)
                    }
                }
            }
            Item { Layout.fillWidth: true }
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

                        Column {
                            id: railItems
                            width: rail.width
                            spacing: 4 * window.uiScale

                            Repeater {
                                model: window.destinations

                                NavigationButton {
                                    required property var modelData
                                    objectName: "nav-" + modelData.route
                                    width: railItems.width
                                    label: modelData.label
                                    icon.source: "icons/" + modelData.route + ".svg"
                                    compact: window.compact
                                    uiScale: window.uiScale
                                    highlighted: window.route === modelData.route
                                    onClicked: window.route = modelData.route
                                    onActiveFocusChanged: {
                                        if (activeFocus)
                                            rail.contentY = Math.max(y + height - rail.height,
                                                Math.min(rail.contentY, y), 0)
                                    }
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
                objectName: "pane-chat"
                chat: window.chatModel
                approvals: window.approvalModel
                sidebarWidth: chatLayout.sidebarWidth
                onSidebarWidthAdjusted: width => chatLayout.sidebarWidth = width
                uiScale: window.uiScale
                onOpenModelsRequested: window.route = "models"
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

            McpPane {
                objectName: "pane-tools"
                mcp: window.mcpModel
                uiScale: window.uiScale
                sidebarWidth: mcpLayout.sidebarWidth
                onSidebarWidthAdjusted: width => mcpLayout.sidebarWidth = width
            }

            ModelsPane {
                objectName: "pane-models"
                uiScale: window.uiScale
                catalog: window.modelCatalog
            }

            LogPane {
                objectName: "pane-log"
                uiScale: window.uiScale
                logModel: window.logModel
            }

            SettingsPane {
                approvals: window.approvalModel
                factoryRootPrompt: window.factoryRootPrompt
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
                onLogRequested: window.route = "log"
                onMcpRequested: window.route = "tools"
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
