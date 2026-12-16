pragma ComponentBehavior: Bound

import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: page

    required property SecurityDiagnostics diagnostics
    required property url preferencesUrl
    required property real uiScale
    required property color statusBackground

    readonly property string home: preferences.hostHomeOverride || diagnostics.detectedHome
    property bool checksRequested: false
    property bool homeEdited: false
    property string homeDraft: ""

    spacing: 10 * uiScale

    Component.onCompleted: {
        diagnostics.refreshEnvironment()
        diagnostics.detectHome()
    }
    Component.onDestruction: {
        if (diagnostics)
            diagnostics.clearEnvironment()
    }

    Settings {
        id: preferences
        location: page.preferencesUrl
        category: "security"
        property string hostHomeOverride: ""

        function saveHome(path: string): void {
            hostHomeOverride = path
            setValue("hostHomeOverride", path)
            sync()
        }
    }

    Label {
        text: qsTr("Host home directory")
        font.bold: true
    }

    TextField {
        id: homeInput
        Layout.fillWidth: true
        text: page.homeEdited ? page.homeDraft : page.home
        placeholderText: qsTr("Enter an absolute path")
        Accessible.name: qsTr("Host home directory")
        selectByMouse: true
        onTextEdited: {
            page.homeDraft = text
            page.homeEdited = true
        }
    }

    Label {
        Layout.fillWidth: true
        text: qsTr("Run checks saves the path and checks access from this Gloriosus process.")
        wrapMode: Text.Wrap
    }

    Label {
        Layout.fillWidth: true
        visible: homeInput.text.length > 0 && !page.diagnostics.isAbsoluteHome(homeInput.text)
        text: qsTr("Enter an absolute filesystem path.")
        wrapMode: Text.Wrap
    }

    Flow {
        Layout.fillWidth: true
        spacing: 8 * page.uiScale

        Button {
            text: qsTr("Run checks")
            enabled: !page.diagnostics.busy
                && (homeInput.text.length === 0 || page.diagnostics.isAbsoluteHome(homeInput.text))
            onClicked: {
                if (page.homeEdited) {
                    preferences.saveHome(homeInput.text)
                    page.homeEdited = false
                }
                page.checksRequested = true
                page.diagnostics.runChecks(page.home)
            }
        }

        Button {
            text: qsTr("Restore automatic detection")
            enabled: !page.diagnostics.busy
                && (preferences.hostHomeOverride.length > 0 || page.homeEdited)
            onClicked: {
                page.checksRequested = false
                page.homeEdited = false
                preferences.saveHome("")
                page.diagnostics.detectHome()
            }
        }
    }

    Label {
        Layout.fillWidth: true
        text: page.home.length === 0 ? qsTr("Host home directory is unresolved.")
            : preferences.hostHomeOverride.length > 0 ? qsTr("User-specified: %1").arg(page.home)
            : qsTr("Detected: %1").arg(page.home)
        textFormat: Text.PlainText
        wrapMode: Text.WrapAnywhere
    }

    Label {
        Layout.fillWidth: true
        visible: page.diagnostics.busy
        text: page.checksRequested ? qsTr("Checking access…") : qsTr("Detecting home directory…")
        wrapMode: Text.Wrap
    }

    Label {
        Layout.fillWidth: true
        text: qsTr("Filesystem access")
        font.bold: true
    }

    component CheckRow: ColumnLayout {
        id: check
        required property var modelData

        Layout.fillWidth: true
        spacing: 2 * page.uiScale

        Label {
            Layout.fillWidth: true
            text: check.modelData.path
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6 * page.uiScale

            Rectangle {
                implicitWidth: 8 * page.uiScale
                implicitHeight: implicitWidth
                radius: width / 2
                color: statusLabel.color
            }

            Label {
                id: statusLabel
                Layout.fillWidth: true
                readonly property int status: check.modelData.status
                color: status === SecurityDiagnostics.Unknown ? palette.text
                    : Themes.statusColor(status === SecurityDiagnostics.Available
                                         ? StatusMessages.Error : StatusMessages.Success, page.statusBackground)
                text: status === SecurityDiagnostics.Available ? qsTr("Available")
                    : status === SecurityDiagnostics.Unavailable ? qsTr("Unavailable") : qsTr("Unknown")
                font.bold: true
                wrapMode: Text.Wrap
            }
        }

        Label {
            Layout.fillWidth: true
            text: check.modelData.reason
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }


    readonly property var checkRows: checksRequested && !diagnostics.busy
        ? diagnostics.rows : diagnostics.pendingRows(home)

    Repeater {
        model: page.checkRows.files
        CheckRow {}
    }

    Label {
        Layout.fillWidth: true
        visible: page.checkRows.agents.length > 0
        text: qsTr("Agent sockets")
        font.bold: true
    }

    Repeater {
        model: page.checkRows.agents
        CheckRow {}
    }

    Label {
        Layout.fillWidth: true
        text: qsTr("Environment variables")
        font.bold: true
    }

    Button {
        text: qsTr("Refresh environment")
        onClicked: page.diagnostics.refreshEnvironment()
    }

    Label {
        Layout.fillWidth: true
        visible: page.diagnostics.environmentNames.length === 0
        text: qsTr("No environment variables are visible.")
        wrapMode: Text.Wrap
    }

    Repeater {
        model: page.diagnostics.environmentNames

        ColumnLayout {
            id: variable
            required property string modelData
            property bool revealed: false
            property string value: ""

            Layout.fillWidth: true
            spacing: 2 * page.uiScale

            Connections {
                target: page.diagnostics
                function onEnvironmentChanged(): void {
                    variable.revealed = false
                    variable.value = ""
                }
            }

            RowLayout {
                Layout.fillWidth: true

                Label {
                    Layout.fillWidth: true
                    text: variable.modelData
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAnywhere
                }

                Button {
                    text: variable.revealed ? qsTr("Hide") : qsTr("Reveal")
                    Accessible.name: variable.revealed ? qsTr("Hide %1").arg(variable.modelData)
                        : qsTr("Reveal %1").arg(variable.modelData)
                    onClicked: {
                        variable.revealed = !variable.revealed
                        variable.value = variable.revealed ? page.diagnostics.revealEnvironment(variable.modelData) : ""
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                text: variable.revealed ? variable.value : "••••••••"
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
            }
        }
    }
}
