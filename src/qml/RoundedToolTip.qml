import QtQuick
import QtQuick.Controls

ToolTip {
    id: tip

    required property real uiScale

    popupType: Popup.Item
    x: parent ? (parent.width - width) / 2 : 0
    y: -height - 6 * uiScale
    margins: 6 * uiScale
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding
    width: Math.min(implicitWidth, 360)
    horizontalPadding: 12 * uiScale
    verticalPadding: 8 * uiScale

    contentItem: Text {
        text: tip.text
        textFormat: Text.PlainText
        font: tip.font
        wrapMode: Text.Wrap
        color: tip.palette.toolTipText
    }

    background: Rectangle {
        radius: 9 * tip.uiScale
        color: tip.palette.toolTipBase
        border.color: Qt.tint(color, Qt.alpha(tip.palette.toolTipText, 0.18))
    }

    enter: Transition {
        NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 150; easing.type: Easing.OutCubic }
    }

    exit: Transition {
        NumberAnimation { property: "opacity"; to: 0; duration: 110; easing.type: Easing.InCubic }
    }
}
