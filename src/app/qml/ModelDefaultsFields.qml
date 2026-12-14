pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: fields

    required property real uiScale
    readonly property alias temperature: temperatureField.text
    readonly property alias topP: topPField.text
    readonly property alias outputDefault: outputField.text

    property var inherited: ({})
    property bool readOnly: false

    function reset(values: var) {
        inherited = values
        temperatureField.text = values.temperature ?? ""
        topPField.text = values.topP ?? ""
        outputField.text = values.outputDefault ?? ""
    }

    spacing: 6 * uiScale

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Default temperature")
    }

    TextField {
        id: temperatureField
        Layout.fillWidth: true
        Accessible.name: qsTr("Default temperature")
        placeholderText: fields.inherited.inheritedTemperature || qsTr("Inherit")
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        readOnly: fields.readOnly
        selectByMouse: true
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Default top-p")
    }

    TextField {
        id: topPField
        Layout.fillWidth: true
        Accessible.name: qsTr("Default top-p")
        placeholderText: fields.inherited.inheritedTopP || qsTr("Inherit")
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        readOnly: fields.readOnly
        selectByMouse: true
    }

    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Default output tokens")
    }

    TextField {
        id: outputField
        Layout.fillWidth: true
        Accessible.name: qsTr("Default output tokens")
        placeholderText: fields.inherited.inheritedOutputDefault || qsTr("Inherit")
        inputMethodHints: Qt.ImhDigitsOnly
        readOnly: fields.readOnly
        selectByMouse: true
    }
}
