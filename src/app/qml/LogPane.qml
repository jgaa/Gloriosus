pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property LogModel logModel
    required property real uiScale

    padding: 12 * uiScale

    ColumnLayout {
        anchors.fill: parent
        spacing: 8 * pane.uiScale

        RowLayout {
            Layout.fillWidth: true

            Label {
                Layout.fillWidth: true
                text: qsTr("Log viewer")
                font.bold: true
            }

            CheckBox {
                id: follow
                text: qsTr("Follow")
                checked: true
                onToggled: if (checked) entries.positionViewAtEnd()
            }

            Button {
                text: qsTr("Clear")
                enabled: entries.count > 0
                onClicked: pane.logModel.clear()
            }
        }

        Frame {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: entries
                anchors.fill: parent
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: pane.logModel
                ScrollBar.vertical: ScrollBar { id: scrollBar }

                function followLatest() {
                    if (follow.checked && pane.visible) {
                        forceLayout()
                        positionViewAtEnd()
                    }
                }

                onCountChanged: Qt.callLater(followLatest)
                onVisibleChanged: Qt.callLater(followLatest)

                delegate: Label {
                    required property string display

                    width: entries.width - scrollBar.width
                    padding: 3 * pane.uiScale
                    font.family: "monospace"
                    text: display
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }

                Label {
                    anchors.centerIn: parent
                    width: parent.width
                    visible: entries.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    text: qsTr("No log messages")
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
