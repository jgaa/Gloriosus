pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: fields

    required property real uiScale

    readonly property var attentionModes: ["", "auto", "on", "off"]

    function reset(values: var) {
        context.text = String(values.context ?? "")
        threads.text = String(values.threads ?? "")
        gpuLayers.text = String(values.gpu_layers ?? "")
        slots.text = String(values.slots ?? "")
        flashAttention.currentIndex = Math.max(0, attentionModes.indexOf(values.flash_attention ?? ""))
    }

    function settings(): var {
        return {
            context: context.text,
            threads: threads.text,
            gpu_layers: gpuLayers.text,
            slots: slots.text,
            flash_attention: attentionModes[flashAttention.currentIndex]
        }
    }

    spacing: 6 * uiScale

    Label {
        Layout.fillWidth: true
        text: qsTr("Model loading options")
        font.bold: true
        wrapMode: Text.Wrap
    }

    GridLayout {
        Layout.fillWidth: true
        columns: width < 310 * fields.uiScale ? 1 : 2
        columnSpacing: 8 * fields.uiScale
        rowSpacing: 6 * fields.uiScale

        Label {
            text: qsTr("Context size")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
        TextField {
            id: context
            Layout.fillWidth: true
            Accessible.name: qsTr("Context size")
            placeholderText: qsTr("Inherit")
            validator: IntValidator { bottom: 1; top: 1048576 }
        }

        Label {
            text: qsTr("CPU threads")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
        TextField {
            id: threads
            Layout.fillWidth: true
            Accessible.name: qsTr("CPU threads")
            placeholderText: qsTr("Inherit")
            validator: IntValidator { bottom: 1; top: 256 }
        }

        Label {
            text: qsTr("GPU layers")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
        TextField {
            id: gpuLayers
            Layout.fillWidth: true
            Accessible.name: qsTr("GPU layers")
            placeholderText: qsTr("Inherit")
            validator: IntValidator { bottom: -2; top: 1024 }
        }

        Label {
            text: qsTr("Inference slots")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
        TextField {
            id: slots
            Layout.fillWidth: true
            Accessible.name: qsTr("Inference slots")
            placeholderText: qsTr("Inherit")
            validator: IntValidator { bottom: 1; top: 64 }
        }

        Label {
            text: qsTr("Flash attention")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
        ComboBox {
            id: flashAttention
            Layout.fillWidth: true
            Accessible.name: qsTr("Flash attention")
            model: [qsTr("Inherit"), qsTr("Automatic"), qsTr("Enabled"), qsTr("Disabled")]
        }
    }
}
