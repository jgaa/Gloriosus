pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: fields

    required property real uiScale
    required property bool existing

    signal removeRequested(string nativeId)

    function reset(values: var) {
        nativeId.text = values.nativeId ?? ""
        nameField.text = values.name ?? ""
        description.text = values.description ?? ""
        context.text = values.context ?? ""
        budget.text = values.budget ?? ""
        inputLimit.text = values.inputLimit ?? ""
        outputLimit.text = values.outputLimit ?? ""
        active.checked = values.enabled ?? true
        advanced.checked = false
        defaults.reset(values)
    }

    function settings(provider: string, editing: bool): var {
        return {
            existing: editing,
            provider: provider,
            nativeId: nativeId.text,
            name: nameField.text,
            description: description.text,
            enabled: active.checked,
            context: context.text,
            budget: budget.text,
            inputLimit: inputLimit.text,
            outputLimit: outputLimit.text,
            temperature: defaults.temperature,
            topP: defaults.topP,
            outputDefault: defaults.outputDefault
        }
    }

    spacing: 6 * uiScale

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Model ID")
    }

    TextField {
        id: nativeId
        Layout.fillWidth: true
        Accessible.name: qsTr("Model ID")
        placeholderText: qsTr("Model ID reported by the server")
        readOnly: fields.existing
        selectByMouse: true
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Model display name (optional)")
    }

    TextField {
        id: nameField
        Layout.fillWidth: true
        Accessible.name: qsTr("Model display name")
        selectByMouse: true
    }

    CheckBox {
        id: active
        text: qsTr("Model enabled")
    }

    CheckBox {
        id: advanced
        text: qsTr("Model overrides")
    }

    ColumnLayout {
        visible: advanced.checked
        Layout.fillWidth: true
        spacing: 6 * fields.uiScale

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Description")
        }

        TextField {
            id: description
            Layout.fillWidth: true
            Accessible.name: qsTr("Description")
            selectByMouse: true
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Context window (tokens)")
        }

        TextField {
            id: context
            Layout.fillWidth: true
            Accessible.name: qsTr("Context window")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Context budget (tokens)")
        }

        TextField {
            id: budget
            Layout.fillWidth: true
            Accessible.name: qsTr("Context budget")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Maximum input tokens")
        }

        TextField {
            id: inputLimit
            Layout.fillWidth: true
            Accessible.name: qsTr("Maximum input tokens")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Maximum output tokens")
        }

        TextField {
            id: outputLimit
            Layout.fillWidth: true
            Accessible.name: qsTr("Maximum output tokens")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        ModelDefaultsFields {
            id: defaults
            Layout.fillWidth: true
            uiScale: fields.uiScale
        }
    }

    Button {
        visible: fields.existing
        text: qsTr("Remove model")
        onClicked: fields.removeRequested(nativeId.text)
    }
}
