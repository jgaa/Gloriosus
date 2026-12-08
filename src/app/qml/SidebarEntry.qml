pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls

Item {
    id: entry

    required property string label
    required property real uiScale
    property bool selected
    property string settingsLabel: qsTr("Settings")
    property bool settingsEnabled: true
    signal activated
    signal settingsRequested
    signal menuRequested(real x, real y)

    implicitHeight: Math.max(rowButton.implicitHeight, settingsButton.implicitHeight)

    ItemDelegate {
        id: rowButton
        objectName: "sidebarRowButton"
        anchors.fill: parent
        highlighted: entry.selected
        rightPadding: settingsButton.width + 4 * entry.uiScale
        text: entry.label
        Accessible.name: entry.label
        onClicked: entry.activated()
        onPressAndHold: entry.menuRequested(width / 2, height / 2)
        Keys.onPressed: event => {
            if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && event.modifiers & Qt.ShiftModifier)) {
                event.accepted = true
                entry.menuRequested(width / 2, height / 2)
            }
        }

        background: Rectangle {
            radius: Themes.cornerRadius * entry.uiScale
            color: rowButton.highlighted ? rowButton.palette.highlight :
                rowButton.hovered ? rowButton.palette.alternateBase : "transparent"
            border.width: rowButton.visualFocus ? entry.uiScale : 0
            border.color: rowButton.highlighted ? rowButton.palette.highlightedText : rowButton.palette.highlight
        }

        contentItem: Label {
            text: rowButton.text
            textFormat: Text.PlainText
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
            color: rowButton.highlighted ? palette.highlightedText : palette.text
        }
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.RightButton
        onClicked: mouse => entry.menuRequested(mouse.x, mouse.y)
    }

    ToolButton {
        id: settingsButton
        objectName: "sidebarSettingsButton"
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        enabled: entry.settingsEnabled
        icon.source: "icons/settings.svg"
        icon.width: 15 * entry.uiScale
        icon.height: 15 * entry.uiScale
        icon.color: rowButton.highlighted ? palette.highlightedText : palette.buttonText
        Accessible.name: entry.settingsLabel
        onClicked: entry.settingsRequested()

        RoundedToolTip {
            uiScale: entry.uiScale
            visible: settingsButton.hovered
            text: entry.settingsLabel
        }
    }
}
