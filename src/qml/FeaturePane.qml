import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property string title
    required property string description
    required property real uiScale

    padding: 24 * uiScale
    Accessible.name: title

    ScrollView {
        anchors.fill: parent
        contentWidth: availableWidth

        ColumnLayout {
            width: parent.width
            spacing: 10 * pane.uiScale

            Label {
                text: pane.title
                font.bold: true
                font.pointSize: 20 * pane.uiScale
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                Accessible.role: Accessible.Heading
            }

            Label {
                text: pane.description
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
        }
    }
}
