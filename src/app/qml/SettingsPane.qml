pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore

Pane {
    id: pane

    required property real uiScale
    required property url preferencesUrl
    required property string defaultInternalLevel
    required property var scales
    required property int scaleIndex
    required property bool sidebarCollapsed
    required property string themeId
    required property int colorMode
    property bool enterToSend: true
    property ApprovalModel approvals
    property ProxyModel proxyModel
    property SearchModel searchModel
    property ModelHubModel modelHub
    property TranslateModel translator
    property VoiceModel voice
    property TranscriptCleanupSettings cleanupSettings
    property string proxySearchInstance: ""
    property bool permissionsReset: false
    property string builtInToolsMarkdown
    property bool luauAvailable: false
    property Component assistantsPage
    property Component mcpPage
    property Component modelsPage
    property Component logViewerPage

    Settings {
        id: searchLayout
        location: pane.preferencesUrl
        category: "webSearch"
        property real sidebarWidth: 250
    }

    readonly property bool compactNavigation: width < 460 * uiScale
    readonly property var themes: Themes.entries
    readonly property int themeIndex: Math.max(0, themes.findIndex(theme => theme.id === themeId))

    signal enterToSendRequested(bool enabled)
    signal scaleRequested(int value)
    signal sidebarRequested(bool collapsed)
    signal themeRequested(string themeId)
    signal colorModeRequested(int mode)

    property string section: "general"
    readonly property AssistantsPane assistantEditor: assistantsLoader.item as AssistantsPane
    readonly property bool sectionBusy: section === "assistants" && (assistantEditor?.catalog.busy ?? false)
    readonly property bool needsLeaveGuard: sectionBusy ||
        (section === "assistants" && (assistantEditor?.dirty ?? false))

    function leaveSection(action: var): void {
        if (needsLeaveGuard)
            assistantEditor.leave(action)
        else
            action()
    }

    function openSection(destination: string): void {
        if (section !== destination)
            leaveSection(() => pane.section = destination)
    }

    readonly property var sections: [
        { heading: qsTr("Preferences"), pages: [
            { id: "general", icon: "settings", name: qsTr("General") },
            { id: "network-proxy", icon: "network", name: qsTr("Network proxy") },
            { id: "inference", icon: "network", name: qsTr("Inference") },
            { id: "models", icon: "models", name: qsTr("Models") },
            { id: "hub", icon: "hub", name: qsTr("Models Hub") },
            { id: "assistants", icon: "assistants", name: qsTr("Assistants") },
            { id: "appearance", icon: "appearance", name: qsTr("Appearance") },
            { id: "notifications", icon: "notifications", name: qsTr("Notifications") },
            { id: "voice", icon: "voice", name: qsTr("Voice") },
            { id: "translate", icon: "translate", name: qsTr("Translate") },
            { id: "logging", icon: "log", name: qsTr("Logging") },
            { id: "log-viewer", icon: "terminal", name: qsTr("Log viewer") },
            { id: "events", icon: "events", name: qsTr("Events") },
            { id: "security", icon: "shield", name: qsTr("Security") },
            { id: "data", icon: "data", name: qsTr("Data") }
        ].filter(page => page.id !== "translate" || !!pane.translator) },
        { heading: qsTr("Tools"), pages: [
            { id: "mcp", icon: "mcp", name: qsTr("MCP") },
            { id: "search", icon: "network", name: qsTr("Web search") },
            { id: "skills", icon: "skills", name: qsTr("Skills") },
            { id: "built-in", icon: "tools", name: qsTr("Built-in") }
        ] }
    ]
    readonly property string sectionName: {
        for (const group of sections) {
            const page = group.pages.find(candidate => candidate.id === section)
            if (page)
                return page.name
        }
        return qsTr("Settings")
    }

    padding: 0

    SecurityDiagnostics { id: securityDiagnostics }

    Dialog {
        id: securityInfo
        readonly property Item overlay: Overlay.overlay
        anchors.centerIn: overlay
        width: Math.min(560 * pane.uiScale, Math.max(0, (overlay?.width ?? pane.width) - 24 * pane.uiScale))
        modal: true
        focus: true
        title: qsTr("Security checks")
        standardButtons: Dialog.Close

        contentItem: ScrollView {
            id: securityInfoScroll
            implicitHeight: Math.min(securityInfoCopy.implicitHeight,
                                     (securityInfo.overlay?.height ?? pane.height) * 0.6)
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            clip: true

            Label {
                id: securityInfoCopy
                width: securityInfoScroll.availableWidth
                text: qsTr("Red means Gloriosus can access this path. This is normal and expected when you run a non-Flatpak build directly without a sandbox. The app usually runs with your account’s permissions. If a model-driven tool can use those permissions, a malicious prompt or a rogue agent could cause it to read or disclose credentials, shell history, or private files. A sandbox can limit that access. Flatpak results depend on the permissions granted to this installation. For the Flatpak home row, red means the check found access beyond app data and KDE desktop integration. Green means the listed path was unavailable or the home check found no broader access. The home row identifies any readable KDE settings separately.")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
    }

    property string factoryRootPrompt: ""

    Settings {
        id: toolSettings
        location: pane.preferencesUrl
        category: "tools"
        property bool webEnabled: false
        property bool luauEnabled: true
    }

    Connections {
        target: pane.approvals
        function onGrantsReset(): void { pane.permissionsReset = true }
    }

    Dialog {
        id: resetPermissions
        objectName: "resetToolPermissionsDialog"
        anchors.centerIn: parent
        width: Math.min(pane.width, 460 * pane.uiScale)
        modal: true
        title: qsTr("Reset granted permissions?")
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: {
            pane.permissionsReset = false
            pane.approvals.resetGrants()
        }
        contentItem: Label {
            text: qsTr("Tools will ask again the next time they need one of these permissions.")
            wrapMode: Text.Wrap
        }
    }

    Dialog {
        id: builtInToolsDialog
        objectName: "builtInToolsDialog"
        readonly property Item overlay: Overlay.overlay
        anchors.centerIn: overlay
        width: Math.min(800 * pane.uiScale, Math.max(0, (overlay?.width ?? pane.width) - 24 * pane.uiScale))
        height: Math.min(540 * pane.uiScale, Math.max(0, (overlay?.height ?? pane.height) - 24 * pane.uiScale))
        padding: 12 * pane.uiScale
        modal: true
        focus: true
        title: qsTr("Built-in tools")
        standardButtons: Dialog.Close

        contentItem: ScrollView {
            id: toolsScroll
            clip: true
            contentWidth: Math.max(availableWidth, 520 * pane.uiScale)

            TextEdit {
                width: toolsScroll.contentWidth
                text: pane.builtInToolsMarkdown
                textFormat: TextEdit.MarkdownText
                color: builtInToolsDialog.palette.text
                selectionColor: builtInToolsDialog.palette.highlight
                selectedTextColor: builtInToolsDialog.palette.highlightedText
                font: builtInToolsDialog.font
                wrapMode: TextEdit.Wrap
                readOnly: true
                selectByMouse: true
                selectByKeyboard: true
                activeFocusOnTab: true
                Accessible.name: builtInToolsDialog.title
            }
        }
    }

    Settings {
        id: promptSettings
        location: pane.preferencesUrl
        category: "prompts"
        property int rootMode: 0
        property string rootTemplate: ""
    }

    Settings {
        id: logging
        location: pane.preferencesUrl
        category: "logging"
        property string consoleLevel: "info"
        property string fileLevel: "off"
        property string filePath: "run.log"
        property bool truncateFile: true
        property bool logToolDetails: false
        property string internalLevel: pane.defaultInternalLevel
    }

    Settings {
        id: inference
        location: pane.preferencesUrl
        category: "inference"
        property int httpTimeoutSeconds: 300
        property int answerTimeoutSeconds: 0
        property bool logPrivateData: false
        property bool logPrivateDataToFile: false
    }

    Settings {
        id: notifications
        location: pane.preferencesUrl
        category: "notifications"
        property int toolApprovalTimeoutSeconds: 300
    }

    component LogLevelBox: ComboBox {
        required property string savedLevel
        required property string defaultLevel
        readonly property var keys: ["off", "error", "warn", "notice", "info", "debug", "trace"]
        signal levelSelected(string level)

        model: [qsTr("None"), qsTr("Error"), qsTr("Warning"), qsTr("Notice"),
                qsTr("Info"), qsTr("Debug"), qsTr("Trace")]
        currentIndex: keys.indexOf(keys.includes(savedLevel) ? savedLevel : defaultLevel)
        onActivated: levelSelected(keys[currentIndex])
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        ToolBar {
            Layout.fillWidth: true

            contentItem: Label {
                verticalAlignment: Text.AlignVCenter
                leftPadding: 8 * pane.uiScale
                text: qsTr("Settings")
                font.bold: true
            }
        }

        RowLayout {
            Layout.fillHeight: true
            Layout.fillWidth: true
            spacing: 0

            ScrollView {
                id: navigation
                Layout.fillHeight: true
                Layout.preferredWidth: pane.compactNavigation ? 52 * pane.uiScale
                    : Math.min(196 * pane.uiScale, pane.width * 0.39)
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                clip: true

                Flickable {
                    id: rail
                    contentHeight: railItems.height
                    boundsBehavior: Flickable.StopAtBounds

                    Column {
                        id: railItems
                        width: rail.width
                        padding: 8 * pane.uiScale
                        spacing: 4 * pane.uiScale

                        Repeater {
                            model: pane.sections

                            Column {
                                id: group
                                required property var modelData
                                width: parent.width - 16 * pane.uiScale
                                spacing: 2 * pane.uiScale

                                Label {
                                    visible: !pane.compactNavigation
                                    text: group.modelData.heading
                                    font.bold: true
                                    padding: 6 * pane.uiScale
                                }

                                Repeater {
                                    model: group.modelData.pages

                                    NavigationButton {
                                        required property var modelData
                                        objectName: "settings-" + modelData.id
                                        width: group.width
                                        implicitHeight: Math.max(34 * pane.uiScale, implicitContentHeight + 2 * padding)
                                        label: modelData.name
                                        icon.source: "icons/" + modelData.icon + ".svg"
                                        icon.width: 18 * pane.uiScale
                                        icon.height: 18 * pane.uiScale
                                        uiScale: pane.uiScale
                                        compact: pane.compactNavigation
                                        highlighted: pane.section === modelData.id
                                        enabled: highlighted || !pane.sectionBusy
                                        onClicked: pane.openSection(modelData.id)
                                        onActiveFocusChanged: {
                                            if (activeFocus) {
                                                const top = group.y + y
                                                rail.contentY = Math.max(0,
                                                    Math.min(top, Math.max(rail.contentY, top + height - rail.height)))
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillHeight: true
                implicitWidth: 1
                color: pane.palette.mid
            }

            Item {
                Layout.fillHeight: true
                Layout.fillWidth: true
                clip: true

                Loader {
                    anchors.fill: parent
                    visible: pane.section === "mcp"
                    sourceComponent: pane.mcpPage
                }

                Loader {
                    id: assistantsLoader
                    anchors.fill: parent
                    visible: pane.section === "assistants"
                    sourceComponent: pane.assistantsPage
                }

                Loader {
                    anchors.fill: parent
                    visible: pane.section === "models"
                    sourceComponent: pane.modelsPage
                }

                Loader {
                    anchors.fill: parent
                    visible: pane.section === "search"
                    sourceComponent: pane.searchModel ? searchPage : undefined
                }

                Loader {
                    anchors.fill: parent
                    visible: pane.section === "log-viewer"
                    sourceComponent: pane.logViewerPage
                }

                Loader {
                    anchors.fill: parent
                    visible: pane.section === "hub"
                    active: pane.modelHub !== null
                    sourceComponent: ModelHubPane {
                        objectName: "pane-hub"
                        hub: pane.modelHub
                        uiScale: pane.uiScale
                    }
                }

                ScrollView {
                    id: content
                    anchors.fill: parent
                    visible: pane.section !== "mcp" && pane.section !== "models" && pane.section !== "assistants"
                        && pane.section !== "log-viewer" && pane.section !== "hub" && pane.section !== "search"
                    contentWidth: availableWidth
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    clip: true

                    ColumnLayout {
                        width: content.availableWidth
                        spacing: 12 * pane.uiScale

                        RowLayout {
                            id: sectionHeading
                            Layout.fillWidth: true
                            Layout.margins: 12 * pane.uiScale
                            spacing: 6 * pane.uiScale

                            Label {
                                Layout.maximumWidth: Math.max(0, sectionHeading.width -
                                    (securityInfoButton.visible ? securityInfoButton.implicitWidth + sectionHeading.spacing : 0))
                                text: pane.sectionName
                                font.bold: true
                                font.pointSize: pane.font.pointSize * 1.35
                                wrapMode: Text.Wrap
                            }

                            ToolButton {
                                id: securityInfoButton
                                visible: pane.section === "security"
                                icon.source: "icons/info.svg"
                                icon.width: 18 * pane.uiScale
                                icon.height: 18 * pane.uiScale
                                Accessible.name: qsTr("About Security checks")
                                onClicked: securityInfo.open()
                            }

                            Item { Layout.fillWidth: true }
                        }

                        Frame {
                            id: card
                            Layout.fillWidth: true
                            Layout.maximumWidth: 840 * pane.uiScale
                            Layout.leftMargin: 12 * pane.uiScale
                            Layout.rightMargin: 12 * pane.uiScale
                            Layout.bottomMargin: 12 * pane.uiScale
                            padding: 12 * pane.uiScale

                            background: Rectangle {
                                color: card.palette.base
                                border.color: card.palette.mid
                                radius: Themes.cornerRadius * pane.uiScale
                            }

                            Loader {
                                objectName: "settingsPreferencesPage"
                                width: card.availableWidth
                                sourceComponent: pane.section === "data" ? dataPage
                                    : pane.section === "security" && pane.visible ? securityPage
                                    : pane.section === "built-in" ? builtInPage
                                    : pane.section === "network-proxy" ? proxyPage
                                    : pane.section === "logging" ? loggingPage
                                    : pane.section === "inference" ? inferencePage
                                    : pane.section === "notifications" ? notificationsPage
                                    : pane.section === "voice" && pane.voice ? voicePage
                                    : pane.section === "translate" && pane.translator ? translatePage
                                    : pane.section === "appearance" ? appearancePage
                                    : pane.section === "general" ? generalPage : emptyPage
                            }
                        }
                    }
                }
            }
        }
    }

    Component {
        id: securityPage

        SecurityPane {
            diagnostics: securityDiagnostics
            preferencesUrl: pane.preferencesUrl
            uiScale: pane.uiScale
            statusBackground: pane.palette.base
        }
    }

    Component {
        id: voicePage

        VoicePane {
            voice: pane.voice
            cleanupSettings: pane.cleanupSettings
            uiScale: pane.uiScale
        }
    }

    Component {
        id: translatePage

        TranslateSettings {
            translator: pane.translator
            uiScale: pane.uiScale
        }
    }

    Component {
        id: dataPage

        ColumnLayout {
            Button {
                objectName: "resetToolPermissions"
                text: qsTr("Reset granted permissions")
                enabled: pane.approvals !== null && !pane.approvals.busy
                onClicked: resetPermissions.open()
            }
            Label {
                visible: text.length > 0
                Layout.fillWidth: true
                text: pane.permissionsReset ? qsTr("Granted tool permissions were reset.") : (pane.approvals?.error ?? "")
                wrapMode: Text.Wrap
            }
        }
    }

    Component {
        id: proxyPage

        ProxyPane {
            uiScale: pane.uiScale
            proxyModel: pane.proxyModel
            initialInstance: pane.proxySearchInstance
        }
    }

    Component {
        id: searchPage

        SearchPane {
            uiScale: pane.uiScale
            searchModel: pane.searchModel
            sidebarWidth: searchLayout.sidebarWidth
            onSidebarWidthAdjusted: width => searchLayout.sidebarWidth = width
            onProxyRequested: id => {
                pane.proxySearchInstance = id
                pane.openSection("network-proxy")
            }
        }
    }

    Component {
        id: builtInPage

        ColumnLayout {
            CheckBox {
                objectName: "enableLuau"
                text: qsTr("Enable Luau")
                checked: toolSettings.luauEnabled
                enabled: pane.luauAvailable
                onToggled: {
                    toolSettings.luauEnabled = checked
                    toolSettings.setValue("luauEnabled", checked)
                    toolSettings.sync()
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: pane.luauAvailable
                    ? qsTr("Chats can run short Luau programs in a sandbox.")
                    : qsTr("The Luau sandbox is unavailable on this system.")
            }
            CheckBox {
                objectName: "enableWebFetch"
                text: qsTr("Enable public web fetch")
                checked: toolSettings.webEnabled
                onToggled: {
                    toolSettings.webEnabled = checked
                    toolSettings.setValue("webEnabled", checked)
                    toolSettings.sync()
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Tool-capable chats can request text and data from public HTTPS pages. Requests require your approval or a matching remembered grant.")
            }
            Button {
                objectName: "viewAllTools"
                text: qsTr("View all Tools")
                onClicked: builtInToolsDialog.open()
            }
        }
    }

    Component {
        id: generalPage

        ColumnLayout {
            spacing: 8 * pane.uiScale

            CheckBox {
                objectName: "enterToSend"
                text: qsTr("Send chat messages with Enter")
                checked: pane.enterToSend
                onToggled: pane.enterToSendRequested(checked)
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Ctrl+Enter inserts a new line. Turn this off to use the Send button.")
                wrapMode: Text.Wrap
            }

            Label { text: qsTr("Default root prompt") }

            ComboBox {
                id: profileMode
                Layout.fillWidth: true
                Accessible.name: qsTr("Default root prompt mode")
                model: [qsTr("Use factory prompt"), qsTr("Extend factory prompt"), qsTr("Replace factory prompt")]
                currentIndex: promptSettings.rootMode
            }

            Label {
                Layout.fillWidth: true
                visible: profileMode.currentIndex === 0
                text: pane.factoryRootPrompt
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }

            TextArea {
                id: profilePrompt
                Layout.fillWidth: true
                visible: profileMode.currentIndex !== 0
                text: promptSettings.rootTemplate
                Accessible.name: qsTr("Default root prompt")
                wrapMode: TextEdit.Wrap
                textFormat: TextEdit.PlainText
                selectByMouse: true
            }

            Label {
                Layout.fillWidth: true
                visible: profilePrompt.visible && profilePrompt.length > 16384
                text: qsTr("The root prompt can contain up to 16,384 characters.")
                wrapMode: Text.Wrap
            }

            Button {
                text: qsTr("Save default root prompt")
                enabled: profilePrompt.length <= 16384 &&
                    (profileMode.currentIndex !== promptSettings.rootMode || profilePrompt.text !== promptSettings.rootTemplate)
                onClicked: {
                    promptSettings.rootMode = profileMode.currentIndex
                    promptSettings.rootTemplate = profilePrompt.text
                    promptSettings.sync()
                }
            }
        }
    }

    Component {
        id: notificationsPage

        ColumnLayout {
            spacing: 8 * pane.uiScale

            Label {
                Layout.fillWidth: true
                text: qsTr("Tool approval timeout (seconds)")
                wrapMode: Text.Wrap
            }

            SpinBox {
                objectName: "toolApprovalTimeoutSeconds"
                Layout.fillWidth: true
                Accessible.name: qsTr("Tool approval timeout in seconds")
                editable: true
                from: 1
                to: 3600
                value: notifications.toolApprovalTimeoutSeconds
                onValueModified: {
                    notifications.toolApprovalTimeoutSeconds = value
                    notifications.setValue("toolApprovalTimeoutSeconds", value)
                    notifications.sync()
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Applies to new tool approvals and web content reviews. A shorter chat answer deadline can end the wait sooner.")
                wrapMode: Text.Wrap
            }
        }
    }

    Component {
        id: inferencePage

        ColumnLayout {
            spacing: 8 * pane.uiScale

            Label {
                Layout.fillWidth: true
                text: qsTr("HTTP inactivity timeout (seconds)")
                wrapMode: Text.Wrap
            }

            SpinBox {
                objectName: "httpTimeoutSeconds"
                Layout.fillWidth: true
                Accessible.name: qsTr("HTTP inactivity timeout in seconds")
                editable: true
                from: 1
                to: 3600
                value: inference.httpTimeoutSeconds
                onValueModified: {
                    inference.httpTimeoutSeconds = value
                    inference.sync()
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Overall answer timeout (seconds, 0 for no limit)")
                wrapMode: Text.Wrap
            }

            SpinBox {
                objectName: "answerTimeoutSeconds"
                Layout.fillWidth: true
                Accessible.name: qsTr("Overall answer timeout in seconds")
                editable: true
                from: 0
                to: 3600
                value: inference.answerTimeoutSeconds
                onValueModified: {
                    inference.answerTimeoutSeconds = value
                    inference.sync()
                }
            }

            CheckBox {
                objectName: "logPrivateData"
                text: qsTr("Log private data in app")
                checked: inference.logPrivateData
                onToggled: {
                    inference.logPrivateData = checked
                    inference.sync()
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Set the in-app log level to Trace to see outbound inference data, model responses and reasoning in the Log viewer.")
                wrapMode: Text.Wrap
            }

            CheckBox {
                objectName: "logPrivateDataToFile"
                text: qsTr("Log private data to file")
                checked: inference.logPrivateDataToFile
                onToggled: {
                    inference.logPrivateDataToFile = checked
                    inference.sync()
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("For development and testing. Enable a log file in Logging or with --log-file. Trace can record prompts, chat history, model responses, reasoning and tool arguments, including denied calls. Debug includes chat names, usage and reported costs. Anyone with access to the file can read it. Turning this off stops new entries. Existing entries stay on disk.")
                wrapMode: Text.Wrap
            }
        }
    }

    Component {
        id: loggingPage

        GridLayout {
            id: loggingGrid
            columns: width >= 480 * pane.uiScale ? 2 : 1
            columnSpacing: 12 * pane.uiScale
            rowSpacing: 8 * pane.uiScale

            Label {
                Layout.columnSpan: loggingGrid.columns
                Layout.fillWidth: true
                text: qsTr("Log level, file path, and truncation changes take effect after restart. The in-app log retains up to 1,000 messages for the current session.")
                wrapMode: Text.Wrap
            }

            Label { text: qsTr("Stdout level") }
            LogLevelBox {
                Layout.fillWidth: true
                Accessible.name: qsTr("Stdout level")
                savedLevel: logging.consoleLevel
                defaultLevel: "info"
                onLevelSelected: level => {
                    logging.consoleLevel = level
                    logging.sync()
                }
            }

            Label { text: qsTr("File level") }
            LogLevelBox {
                Layout.fillWidth: true
                Accessible.name: qsTr("File level")
                savedLevel: logging.fileLevel
                defaultLevel: "off"
                onLevelSelected: level => {
                    logging.fileLevel = level
                    logging.sync()
                }
            }

            Label { text: qsTr("Log file path") }
            TextField {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: logging.filePath
                Accessible.name: qsTr("Log file path")
                onEditingFinished: {
                    logging.filePath = text.trim() || "run.log"
                    text = logging.filePath
                    logging.sync()
                }
            }

            Label {
                Layout.columnSpan: loggingGrid.columns
                Layout.fillWidth: true
                text: qsTr("Relative paths resolve under the profile’s log directory.")
                wrapMode: Text.Wrap
            }

            CheckBox {
                objectName: "truncateLogFile"
                Layout.columnSpan: loggingGrid.columns
                text: qsTr("Truncate existing log file at startup")
                checked: logging.truncateFile
                onToggled: {
                    logging.truncateFile = checked
                    logging.setValue("truncateFile", checked)
                    logging.sync()
                }
            }

            Label { text: qsTr("In-app level") }
            LogLevelBox {
                Layout.fillWidth: true
                Accessible.name: qsTr("In-app level")
                savedLevel: logging.internalLevel
                defaultLevel: pane.defaultInternalLevel
                onLevelSelected: level => {
                    logging.internalLevel = level
                    logging.sync()
                }
            }

            CheckBox {
                id: toolDetailsCheck
                objectName: "logToolDetails"
                Layout.columnSpan: loggingGrid.columns
                Layout.fillWidth: true
                text: qsTr("Log tool calls, output, and approvals")
                checked: logging.logToolDetails
                contentItem: Label {
                    text: toolDetailsCheck.text
                    wrapMode: Text.Wrap
                    verticalAlignment: Text.AlignVCenter
                    leftPadding: toolDetailsCheck.mirrored ? 0 : toolDetailsCheck.indicator.width + toolDetailsCheck.spacing
                    rightPadding: toolDetailsCheck.mirrored ? toolDetailsCheck.indicator.width + toolDetailsCheck.spacing : 0
                }
                onToggled: {
                    logging.logToolDetails = checked
                    logging.setValue("logToolDetails", checked)
                    logging.sync()
                }
            }

            Label {
                Layout.columnSpan: loggingGrid.columns
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("DANGER — Tool diagnostics can expose private text and secrets entered into tools. Enable Trace for the in-app or file log. Private and temporary chats also require the private file logging setting to write to disk. Turning this off leaves existing log entries in place.")
            }

            Button {
                Layout.columnSpan: loggingGrid.columns
                text: qsTr("Open log viewer")
                onClicked: pane.openSection("log-viewer")
            }
        }
    }

    Component {
        id: appearancePage

        ColumnLayout {
            spacing: 8 * pane.uiScale

            Label { text: qsTr("Color mode") }
            ComboBox {
                objectName: "colorModeSelector"
                Layout.fillWidth: true
                model: [qsTr("Auto"), qsTr("Light"), qsTr("Dark")]
                currentIndex: pane.colorMode >= 0 && pane.colorMode < count ? pane.colorMode : 0
                Accessible.name: qsTr("Color mode")
                onActivated: pane.colorModeRequested(currentIndex)
            }

            Label { text: qsTr("Theme") }
            ComboBox {
                objectName: "themeSelector"
                Layout.fillWidth: true
                model: pane.themes
                textRole: "name"
                currentIndex: pane.themeIndex
                Accessible.name: qsTr("Theme")
                onActivated: pane.themeRequested(pane.themes[currentIndex].id)
            }

            Label {
                Layout.fillWidth: true
                text: pane.themes[pane.themeIndex].description
                wrapMode: Text.Wrap
            }

            Label {
                Layout.fillWidth: true
                visible: pane.themes[pane.themeIndex].darkOnly
                text: qsTr("This theme has a dark palette only. Your color mode preference is kept for other themes.")
                wrapMode: Text.Wrap
            }

            Label {
                Layout.fillWidth: true
                visible: Themes.nativeVariantUnavailable
                text: qsTr("Your desktop does not provide the requested color mode. Native is using the available desktop palette.")
                wrapMode: Text.Wrap
            }

            Label { text: qsTr("Interface scale") }
            ComboBox {
                Layout.fillWidth: true
                model: pane.scales.map(scale => qsTr("%1%").arg(scale))
                currentIndex: pane.scaleIndex
                Accessible.name: qsTr("Interface scale")
                onActivated: pane.scaleRequested(pane.scales[currentIndex])
            }

            CheckBox {
                text: qsTr("Collapse main navigation")
                checked: pane.sidebarCollapsed
                onToggled: pane.sidebarRequested(checked)
            }
        }
    }

    Component {
        id: emptyPage

        Label {
            text: qsTr("No settings are available in this section yet.")
            wrapMode: Text.Wrap
        }
    }
}
