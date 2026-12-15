pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

Basic.ComboBox {
    id: selector
    required property real uiScale
    property bool recommended: false
    property string hint: displayText
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    leftPadding: 12 * uiScale
    rightPadding: 34 * uiScale
    verticalPadding: 5 * uiScale
    delegate: Basic.ItemDelegate {
        id: option
        required property int index
        required property var modelData
        width: ListView.view.width
        text: modelData[selector.textRole] ?? ""
        padding: 8 * selector.uiScale
        highlighted: selector.highlightedIndex === index
        contentItem: RowLayout {
            spacing: 6 * selector.uiScale
            HubIcon {
                visible: option.modelData.recommended ?? false
                glyph: "star"
                uiScale: selector.uiScale
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: option.text
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.weight: option.index === selector.currentIndex ? Font.DemiBold : Font.Normal
            }
        }
    }
    indicator: HubIcon {
        uiScale: selector.uiScale
        glyph: "down"
        x: selector.width - width - 10 * uiScale
        anchors.verticalCenter: parent.verticalCenter
    }
    contentItem: RowLayout {
        spacing: 6 * selector.uiScale
        HubIcon {
            visible: selector.recommended
            uiScale: selector.uiScale
            glyph: "star"
        }
        Label {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            textFormat: Text.PlainText
            text: selector.displayText
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
    }
    background: Rectangle {
        implicitHeight: 40 * selector.uiScale
        radius: Themes.cornerRadius ? (Themes.cornerRadius + 3) * selector.uiScale : 0
        color: selector.palette.base
        border.width: Math.max(1, (selector.visualFocus ? 2 : 1) * selector.uiScale)
        border.color: selector.visualFocus || selector.hovered ? selector.palette.highlight
            : Qt.tint(color, Qt.alpha(selector.palette.text, 0.26))
    }
    RoundedToolTip {
        uiScale: selector.uiScale
        visible: (selector.hovered || selector.visualFocus) && !selector.down && !!text
        text: selector.hint
    }
}
