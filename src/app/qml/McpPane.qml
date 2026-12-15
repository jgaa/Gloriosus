pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property McpModel mcp
    required property real uiScale
    property real sidebarWidth: 250
    property string serverKey: ""
    property bool adding: false
    readonly property var server: mcp.servers.find(row => row.key === serverKey) ?? null
    signal sidebarWidthAdjusted(real width)

    padding: 12 * uiScale

    function edit(key: string): void {
        serverKey = key
        adding = key.length === 0
        nameField.text = server?.label ?? ""
        transport.currentIndex = server?.transport ?? 0
        program.text = server?.executable ?? ""
        args.text = server?.arguments ?? "[]"
        environment.text = server?.environment ?? ""
        urlField.text = server?.endpoint ?? ""
        auth.currentIndex = server?.auth ?? 0
        username.text = server?.username ?? ""
        secret.text = ""
        if (adding)
            nameField.forceActiveFocus()
    }

    Connections {
        target: pane.mcp
        function onServersChanged(): void {
            if (!pane.adding && !pane.server) {
                if (pane.mcp.servers.length)
                    pane.edit(pane.mcp.servers[0].key)
                else
                    pane.serverKey = ""
            }
        }
        function onSaved(id: string): void { pane.edit(id) }
    }

    Component.onCompleted: {
        if (mcp.servers.length)
            edit(mcp.servers[0].key)
    }

    component Field: TextField {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        selectByMouse: true
    }

    component MultiField: TextArea {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: TextEdit.PlainText
        wrapMode: TextEdit.WrapAnywhere
        selectByMouse: true
    }

    ResizableSidebar {
        anchors.fill: parent
        preferredWidth: pane.sidebarWidth
        uiScale: pane.uiScale
        onWidthAdjusted: width => pane.sidebarWidthAdjusted(width)

        sidebar: ColumnLayout {
            anchors.fill: parent
            spacing: 6 * pane.uiScale

            Button {
                id: addServer
                objectName: "addMcpServer"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                display: width < 130 * pane.uiScale ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
                text: qsTr("Add MCP server")
                icon.source: "icons/new-chat.svg"
                enabled: !pane.mcp.busy
                onClicked: pane.edit("")
                RoundedToolTip {
                    uiScale: pane.uiScale
                    visible: addServer.hovered && addServer.display === AbstractButton.IconOnly
                    text: addServer.text
                }
            }

            SidebarList {
                id: list
                objectName: "mcpServerList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                uiScale: pane.uiScale
                model: pane.mcp.servers
                selectedKey: pane.serverKey
                settingsVisible: false
                onActivated: key => {
                    if (!pane.mcp.busy)
                        pane.edit(key)
                }
                onMenuRequested: (key, label, position) => {
                    if (!pane.mcp.busy) {
                        serverMenu.targetKey = key
                        serverMenu.targetName = label
                        serverMenu.popup(pane, list.mapToItem(pane, position))
                    }
                }
            }
        }

        detail: ScrollView {
            id: scroll
            anchors.fill: parent
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            clip: true

            ColumnLayout {
                width: scroll.availableWidth
                spacing: 8 * pane.uiScale

                Label {
                    Layout.fillWidth: true
                    visible: !pane.adding && !pane.server
                    text: qsTr("Add an MCP server to discover and configure its tools.")
                    wrapMode: Text.Wrap
                }

                ColumnLayout {
                    visible: pane.adding || pane.server !== null
                    Layout.fillWidth: true
                    spacing: 5 * pane.uiScale

                    Label { text: qsTr("Name") }
                    Field { id: nameField; objectName: "mcpServerName"; Accessible.name: qsTr("Name") }

                    Label { text: qsTr("Transport") }
                    ComboBox {
                        id: transport
                        objectName: "mcpTransport"
                        Layout.fillWidth: true
                        model: [qsTr("Stdio"), qsTr("Network")]
                        Accessible.name: qsTr("Transport")
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: transport.currentIndex === 0
                        Label { text: qsTr("Executable") }
                        Field {
                            id: program
                            placeholderText: qsTr("/absolute/path/to/server")
                            Accessible.name: qsTr("Executable")
                        }
                        Label { text: qsTr("Arguments (JSON array)") }
                        MultiField { id: args; Accessible.name: qsTr("Arguments (JSON array)") }
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Environment variable names (one per line)")
                            wrapMode: Text.Wrap
                        }
                        MultiField { id: environment; Accessible.name: qsTr("Environment variable names") }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: transport.currentIndex === 1
                        Label { text: qsTr("MCP endpoint") }
                        Field {
                            id: urlField
                            objectName: "mcpEndpoint"
                            placeholderText: "https://example.com/mcp"
                            Accessible.name: qsTr("MCP endpoint")
                        }
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Stateless Streamable HTTP (2026-07-28)")
                            wrapMode: Text.Wrap
                        }
                        Label { text: qsTr("Authentication") }
                        ComboBox {
                            id: auth
                            Layout.fillWidth: true
                            model: [qsTr("None"), qsTr("API key (X-API-Key)"), qsTr("API key (Bearer)"), qsTr("Basic authentication")]
                            Accessible.name: qsTr("Authentication")
                        }
                        Label { visible: auth.currentIndex === 3; text: qsTr("Username") }
                        Field { id: username; visible: auth.currentIndex === 3; Accessible.name: qsTr("Username") }
                        Label {
                            visible: auth.currentIndex > 0
                            text: auth.currentIndex === 3 ? qsTr("Password") : qsTr("API key")
                        }
                        Field {
                            id: secret
                            visible: auth.currentIndex > 0
                            echoMode: TextInput.Password
                            placeholderText: pane.server?.hasSecret ? qsTr("Leave blank to keep saved credentials") : ""
                            Accessible.name: auth.currentIndex === 3 ? qsTr("Password") : qsTr("API key")
                        }
                    }

                    Button {
                        objectName: "saveMcpServer"
                        text: qsTr("Save server")
                        enabled: !pane.mcp.busy && nameField.text.trim().length > 0
                        onClicked: {
                            pane.mcp.save({
                                key: pane.serverKey, name: nameField.text, transport: transport.currentIndex,
                                executable: program.text, arguments: args.text, environment: environment.text,
                                endpoint: urlField.text, auth: auth.currentIndex, username: username.text,
                                secret: transport.currentIndex === 1 ? secret.text : ""
                            })
                            secret.text = ""
                        }
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: pane.mcp.error
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    Accessible.role: Accessible.AlertMessage
                }

                ColumnLayout {
                    visible: pane.server !== null
                    Layout.fillWidth: true
                    spacing: 5 * pane.uiScale

                    Switch {
                        objectName: "mcpServerEnabled"
                        text: qsTr("Enable server")
                        checked: pane.server?.enabled ?? false
                        enabled: !pane.mcp.busy
                        onClicked: {
                            const requested = checked
                            checked = Qt.binding(() => pane.server?.enabled ?? false)
                            pane.mcp.setServerEnabled(pane.serverKey, requested)
                        }
                    }

                    Button {
                        objectName: "refreshMcpTools"
                        text: qsTr("Refresh tools")
                        enabled: !pane.mcp.busy && (pane.server?.enabled ?? false)
                        onClicked: pane.mcp.refresh(pane.serverKey)
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: pane.server?.stale ?? false
                        text: qsTr("Tool metadata needs refresh. Saved selections apply after discovery.")
                        wrapMode: Text.Wrap
                    }
                    Label {
                        visible: (pane.server?.tools.length ?? 0) === 0 && !(pane.server?.stale ?? true)
                        text: qsTr("This server reported no tools.")
                    }
                    Repeater {
                        model: pane.server?.tools ?? []

                        ColumnLayout {
                            id: tool
                            required property var modelData
                            Layout.fillWidth: true
                            Switch {
                                id: toolSwitch
                                objectName: "mcpToolEnabled"
                                Layout.fillWidth: true
                                text: tool.modelData.name
                                checked: tool.modelData.enabled
                                enabled: !pane.mcp.busy && (tool.modelData.supported || tool.modelData.enabled)
                                contentItem: Label {
                                    text: toolSwitch.text
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    verticalAlignment: Text.AlignVCenter
                                    leftPadding: toolSwitch.mirrored ? 0 : toolSwitch.indicator.width + toolSwitch.spacing
                                    rightPadding: toolSwitch.mirrored ? toolSwitch.indicator.width + toolSwitch.spacing : 0
                                }
                                onClicked: {
                                    const requested = checked
                                    checked = Qt.binding(() => tool.modelData.enabled)
                                    pane.mcp.setToolEnabled(pane.serverKey, tool.modelData.name, requested)
                                }
                            }
                            Label {
                                Layout.fillWidth: true
                                visible: text.length > 0
                                text: tool.modelData.supported ? tool.modelData.description : qsTr("This tool uses an unsupported schema.")
                                textFormat: Text.PlainText
                                wrapMode: Text.Wrap
                            }
                        }
                    }
                }
            }
        }
    }

    Menu {
        id: serverMenu
        objectName: "mcpServerMenu"
        property string targetKey
        property string targetName

        MenuItem {
            objectName: "deleteMcpServer"
            text: qsTr("Delete server")
            onTriggered: confirmDelete.open()
        }
    }

    Dialog {
        id: confirmDelete
        objectName: "confirmDeleteMcpServer"
        anchors.centerIn: parent
        width: Math.min(pane.width, 420 * pane.uiScale)
        modal: true
        title: qsTr("Delete MCP server?")
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: pane.mcp.remove(serverMenu.targetKey)
        contentItem: Item {
            implicitHeight: confirmDeleteMessage.implicitHeight
            Label {
                id: confirmDeleteMessage
                width: confirmDelete.availableWidth
                text: qsTr("Remove %1 and its saved tool settings?").arg(serverMenu.targetName)
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
    }
}
