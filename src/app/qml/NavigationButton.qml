import QtQuick
import QtQuick.Controls

ItemDelegate {
    id: button

    required property string label
    required property bool compact
    required property real uiScale

    text: label
    display: compact ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
    implicitHeight: 44 * uiScale
    padding: 6 * uiScale
    spacing: 10 * uiScale
    icon.width: 22 * uiScale
    icon.height: 22 * uiScale
    icon.color: highlighted ? palette.highlightedText : palette.text
    focusPolicy: Qt.StrongFocus
    hoverEnabled: true
    Accessible.name: label

    RoundedToolTip {
        uiScale: button.uiScale
        visible: button.compact && button.hovered
        text: button.label
    }

    background: Rectangle {
        radius: Themes.cornerRadius * button.uiScale
        color: {
            if (button.highlighted)
                return button.palette.highlight
            if (button.hovered)
                return Qt.tint(button.palette.alternateBase, Qt.alpha(button.palette.highlight, 0.12))
            return "transparent"
        }
        border.color: button.activeFocus
            ? (button.highlighted ? button.palette.highlightedText : button.palette.highlight)
            : "transparent"
    }
}
