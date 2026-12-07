import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog

    required property real uiScale
    required property string qtVersion

    title: qsTr("About Gloriosus")
    modal: true
    focus: true
    standardButtons: Dialog.Ok
    padding: 20 * uiScale

    contentItem: ScrollView {
        id: scroll
        contentWidth: availableWidth
        implicitHeight: details.implicitHeight
        clip: true

        ColumnLayout {
            id: details
            width: scroll.availableWidth
            spacing: 12 * dialog.uiScale

            Label {
                text: qsTr("Gloriosus is a privacy-focused AI agent for local and cloud models.")
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }

            GridLayout {
                columns: 2
                columnSpacing: 18 * dialog.uiScale
                rowSpacing: 6 * dialog.uiScale

                Label { text: qsTr("Application") }
                Label { text: qsTr("Gloriosus %1").arg(Qt.application.version) }
                Label { text: qsTr("Qt version") }
                Label { text: dialog.qtVersion }
                Label { text: qsTr("License") }
                Label { text: qsTr("GNU GPL v3") }
            }
        }
    }
}
