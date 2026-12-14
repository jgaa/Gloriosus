pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: pane
    required property real uiScale
    required property ProxyModel proxyModel

    property string initialInstance: ""
    spacing: 8 * uiScale

    readonly property int scopeIndex: scope.currentIndex
    readonly property bool instanceOverride: scopeIndex === 3
    readonly property string instanceId: instanceOverride ? instance.text.trim() : ""
    readonly property int proxyMode: scopeIndex === 0 ? mode.currentIndex + 1 : mode.currentIndex
    readonly property bool explicitProxy: proxyMode === 3 || proxyMode === 4
    property bool savedCredentials: false
    property string saveStatus: ""
    property bool edited: false
    property bool showTestStatus: false

    function reload(): void {
        if (!proxyModel)
            return
        const form = proxyModel.form(scopeIndex, instanceId)
        mode.currentIndex = form.mode === undefined ? 0 : (scopeIndex === 0 ? form.mode - 1 : form.mode)
        host.text = form.host ?? ""
        port.text = form.port > 0 ? String(form.port) : ""
        remoteDns.checked = form.remoteDns ?? true
        savedCredentials = form.hasCredentials ?? false
        username.clear()
        password.clear()
        clearCredentials.checked = false
        edited = false
        showTestStatus = false
        saveStatus = form.error ?? ""
    }

    Component.onCompleted: {
        if (initialInstance) {
            scope.currentIndex = 3
            instance.text = initialInstance
        }
        reload()
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Web search and fetch can use separate routes. A search provider instance can override the search route. For SearXNG, the route covers the connection to your SearXNG server.")
    }
    Label {
        text: qsTr("Apply settings to")
    }
    ComboBox {
        id: scope
        objectName: "proxyScope"
        Layout.fillWidth: true
        enabled: !pane.proxyModel.testing
        model: [qsTr("Global"), qsTr("Web search"), qsTr("Public web fetch"), qsTr("Search provider instance")]
        Accessible.name: qsTr("Proxy settings scope")
        onActivated: pane.reload()
    }
    Label {
        visible: pane.instanceOverride
        text: qsTr("Search provider instance ID")
    }
    TextField {
        id: instance
        visible: pane.instanceOverride
        enabled: !pane.proxyModel.testing
        Layout.fillWidth: true
        objectName: "proxyInstanceId"
        Accessible.name: qsTr("Search provider instance ID")
        text: "configured-search"
        maximumLength: 64
        validator: RegularExpressionValidator { regularExpression: /[a-z0-9][a-z0-9_-]{0,63}/ }
        onTextEdited: pane.edited = true
        onEditingFinished: pane.reload()
    }
    Label {
        text: qsTr("Mode")
    }
    ComboBox {
        id: mode
        objectName: "proxyMode"
        Layout.fillWidth: true
        enabled: !pane.proxyModel.testing
        model: pane.scopeIndex === 0
            ? [qsTr("System"), qsTr("Direct"), qsTr("HTTP"), qsTr("SOCKS5")]
            : [qsTr("Inherit"), qsTr("System"), qsTr("Direct"), qsTr("HTTP"), qsTr("SOCKS5")]
        Accessible.name: qsTr("Proxy mode")
        onActivated: pane.edited = true
    }
    Label {
        Layout.fillWidth: true
        visible: pane.scopeIndex === 2
        wrapMode: Text.Wrap
        text: qsTr("Public web fetch requires a direct route so the app can verify the destination address.")
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: pane.explicitProxy
        enabled: !pane.proxyModel.testing
        spacing: 6 * pane.uiScale

        Label { text: qsTr("Proxy hostname") }
        TextField {
            id: host
            objectName: "proxyHostname"
            Layout.fillWidth: true
            Accessible.name: qsTr("Proxy hostname")
            maximumLength: 253
            onTextEdited: pane.edited = true
        }
        Label { text: qsTr("Proxy port") }
        TextField {
            id: port
            objectName: "proxyPort"
            Layout.fillWidth: true
            Accessible.name: qsTr("Proxy port")
            maximumLength: 5
            inputMethodHints: Qt.ImhDigitsOnly
            validator: IntValidator { bottom: 1; top: 65535 }
            onTextEdited: pane.edited = true
        }
        CheckBox {
            id: remoteDns
            objectName: "proxyRemoteDns"
            visible: pane.proxyMode === 4
            text: qsTr("Use proxy DNS")
            onToggled: pane.edited = true
        }
        Label {
            Layout.fillWidth: true
            visible: remoteDns.visible
            wrapMode: Text.Wrap
            text: qsTr("The SOCKS5 proxy looks up destination names.")
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: pane.savedCredentials
                ? qsTr("Credentials are saved. Enter a username and password to replace them.")
                : qsTr("Proxy credentials are optional.")
        }
        TextField {
            id: username
            objectName: "proxyUsername"
            Layout.fillWidth: true
            enabled: !clearCredentials.checked
            placeholderText: qsTr("Proxy username")
            Accessible.name: placeholderText
            inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
            maximumLength: 1024
            onTextEdited: pane.edited = true
        }
        TextField {
            id: password
            objectName: "proxyPassword"
            Layout.fillWidth: true
            enabled: !clearCredentials.checked
            placeholderText: qsTr("Proxy password")
            Accessible.name: placeholderText
            echoMode: TextInput.Password
            inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
            maximumLength: 1024
            onTextEdited: pane.edited = true
        }
        CheckBox {
            id: clearCredentials
            visible: pane.savedCredentials
            text: qsTr("Remove saved credentials")
            onToggled: pane.edited = true
        }
    }

    Button {
        objectName: "saveProxySettings"
        enabled: pane.edited && !pane.proxyModel.testing && (!pane.instanceOverride || instance.acceptableInput)
                 && (!pane.explicitProxy || (host.text.trim().length > 0 && port.acceptableInput))
        text: qsTr("Save proxy settings")
        onClicked: {
            const error = pane.proxyModel.save(pane.scopeIndex, pane.instanceId, {
                mode: pane.proxyMode, host: host.text.trim(), port: Number(port.text),
                remoteDns: remoteDns.checked, username: username.text, password: password.text,
                clearCredentials: clearCredentials.checked
            })
            if (error.length === 0) {
                pane.reload()
                pane.saveStatus = qsTr("Proxy settings saved.")
            } else {
                pane.saveStatus = error
            }
        }
    }
    Label {
        Layout.fillWidth: true
        visible: text.length > 0
        text: pane.saveStatus
        wrapMode: Text.Wrap
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Test the saved route by sending an HTTPS HEAD request to a URL you enter. The request contains no chat data.")
    }
    TextField {
        id: testUrl
        objectName: "proxyTestUrl"
        Layout.fillWidth: true
        enabled: !pane.proxyModel.testing
        placeholderText: qsTr("https://example.com/")
        Accessible.name: qsTr("HTTPS test URL")
        inputMethodHints: Qt.ImhUrlCharactersOnly
        maximumLength: 4096
    }
    Button {
        objectName: "testProxyConnection"
        text: pane.proxyModel.testing ? qsTr("Cancel connection test") : qsTr("Test saved connection")
        enabled: pane.proxyModel.testing || (!pane.edited && testUrl.text.trim().length > 0
                 && (!pane.instanceOverride || instance.acceptableInput))
        onClicked: {
            if (pane.proxyModel.testing) {
                pane.proxyModel.cancelTest()
            } else {
                pane.showTestStatus = true
                pane.proxyModel.test(pane.scopeIndex, pane.instanceId, testUrl.text)
            }
        }
    }
    Label {
        Layout.fillWidth: true
        visible: pane.showTestStatus && text.length > 0
        text: pane.proxyModel.testStatus
        wrapMode: Text.Wrap
    }
}
