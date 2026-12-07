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

    function reset(values: var) {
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
        placeholderText: qsTr("Inherit")
        inputMethodHints: Qt.ImhFormattedNumbersOnly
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
        placeholderText: qsTr("Inherit")
        inputMethodHints: Qt.ImhFormattedNumbersOnly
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
        placeholderText: qsTr("Inherit")
        inputMethodHints: Qt.ImhDigitsOnly
        selectByMouse: true
    }
}
