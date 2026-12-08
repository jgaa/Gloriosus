pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls

ToolButton {
    id: alarm

    required property real uiScale
    required property string description
    property real iconSize: 20

    Accessible.name: description
    icon.source: "icons/notifications.svg"
    icon.width: iconSize * uiScale
    icon.height: iconSize * uiScale
    icon.color: palette.buttonText
    display: AbstractButton.IconOnly
    hoverEnabled: true

    SequentialAnimation {
        running: alarm.visible && alarm.contentItem !== null
        loops: Animation.Infinite

        SequentialAnimation {
            NumberAnimation { target: alarm.contentItem; property: "rotation"; to: 15; duration: 95 }
            NumberAnimation { target: alarm.contentItem; property: "rotation"; to: -15; duration: 170 }
            NumberAnimation { target: alarm.contentItem; property: "rotation"; to: 0; duration: 95 }
        }
        PauseAnimation { duration: 1600 }
        onStopped: if (alarm.contentItem) alarm.contentItem.rotation = 0
    }

    RoundedToolTip {
        uiScale: alarm.uiScale
        visible: alarm.hovered
        text: alarm.description
    }
}
