pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: fields

    required property real uiScale
    required property bool existing
    required property bool embedded
    readonly property bool canDiscover: !embedded && active.checked && discover.checked

    signal connectionEdited()

    function reset(values: var) {
        nameField.text = values.name ?? ""
        loadOptions.reset(values.localLoadOptions ?? ({}))
        endpoint.text = values.endpoint ?? ""
        chatPath.text = values.chat_path ?? ""
        modelPath.text = values.models_path ?? ""
        active.checked = values.enabled ?? true
        deployment.currentIndex = values.deployment ?? 0
        discover.checked = values.discovery ?? true
        clearSecret()
        advanced.checked = false
        defaults.reset(values)
    }

    function clearSecret() {
        secret.text = ""
        removeKey.checked = false
    }

    function settings(id: string, type: string): var {
        return {
            id: id,
            type: type,
            name: nameField.text,
            endpoint: endpoint.text,
            localLoadOptions: loadOptions.settings(),
            enabled: active.checked,
            deployment: deployment.currentIndex,
            discovery: discover.checked,
            chat_path: chatPath.text,
            models_path: modelPath.text,
            secret: secret.text,
            clearSecret: removeKey.checked,
            temperature: defaults.temperature,
            topP: defaults.topP,
            outputDefault: defaults.outputDefault
        }
    }

    spacing: 6 * uiScale

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Provider name")
    }

    TextField {
        id: nameField
        Layout.fillWidth: true
        Accessible.name: qsTr("Provider name")
        placeholderText: fields.embedded ? qsTr("Embedded llama") : qsTr("For example, llama.cpp on LAN")
        selectByMouse: true
    }

    Label {
        visible: fields.embedded
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Runs on this device and is available for private chats.")
    }

    Label {
        visible: !fields.embedded
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Server base URL")
    }

    TextField {
        id: endpoint
        objectName: "modelProviderEndpoint"
        visible: !fields.embedded
        Layout.fillWidth: true
        Accessible.name: qsTr("Server base URL")
        placeholderText: "http://llama-server:8080"
        inputMethodHints: Qt.ImhUrlCharactersOnly
        onTextEdited: fields.connectionEdited()
        selectByMouse: true
    }

    Label {
        visible: !fields.embedded
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Model listing path")
    }

    TextField {
        id: modelPath
        visible: !fields.embedded
        Layout.fillWidth: true
        Accessible.name: qsTr("Model listing path")
        placeholderText: "/v1/models"
        onTextEdited: fields.connectionEdited()
        selectByMouse: true
    }

    Label {
        visible: !fields.embedded
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: fields.existing ? qsTr("Replace API key") : qsTr("API key (optional)")
    }

    TextField {
        id: secret
        objectName: "modelProviderSecret"
        visible: !fields.embedded
        Layout.fillWidth: true
        Accessible.name: fields.existing ? qsTr("Replace API key") : qsTr("API key")
        echoMode: TextInput.Password
        onTextEdited: fields.connectionEdited()
    }

    CheckBox {
        id: removeKey
        visible: fields.existing && !fields.embedded
        enabled: secret.text.length === 0
        text: qsTr("Clear saved API key")
        onToggled: fields.connectionEdited()
    }

    Label {
        visible: !fields.embedded
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Deployment")
    }

    ComboBox {
        id: deployment
        visible: !fields.embedded
        Layout.fillWidth: true
        Accessible.name: qsTr("Deployment")
        model: [qsTr("Automatic (by address)"), qsTr("Private server (localhost or LAN)"),
            qsTr("External server"), qsTr("Cloud server")]
        onActivated: fields.connectionEdited()
    }

    Label {
        visible: !fields.embedded
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        wrapMode: Text.Wrap
        text: deployment.currentIndex === 0
            ? qsTr("Automatic uses Private server for local addresses and Cloud server for public Internet addresses.")
            : qsTr("Chat and workflows use private servers. Choose Private server for infrastructure you trust with your data.")
    }

    CheckBox {
        id: advanced
        text: fields.embedded ? qsTr("Provider defaults") : qsTr("Provider options")
    }

    ColumnLayout {
        visible: advanced.checked
        Layout.fillWidth: true
        spacing: 6 * fields.uiScale

        CheckBox {
            id: active
            text: qsTr("Provider enabled")
            onToggled: fields.connectionEdited()
        }

        Label {
            visible: !fields.embedded
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Chat completions path")
        }

        TextField {
            id: chatPath
            visible: !fields.embedded
            Layout.fillWidth: true
            Accessible.name: qsTr("Chat completions path")
            placeholderText: "/v1/chat/completions"
            selectByMouse: true
        }

        CheckBox {
            id: discover
            visible: !fields.embedded
            text: qsTr("Enable model discovery")
            onToggled: fields.connectionEdited()
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            visible: !fields.embedded
            text: qsTr("Provider defaults")
            font.bold: true
        }

        LocalLoadFields {
            id: loadOptions
            visible: fields.embedded
            Layout.fillWidth: true
            uiScale: fields.uiScale
        }

        ModelDefaultsFields {
            id: defaults
            Layout.fillWidth: true
            uiScale: fields.uiScale
        }
    }
}
