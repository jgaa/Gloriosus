pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Control {
    id: badge

    required property real uiScale
    required property var fact
    property string hint: fact.tip ?? ""
    property bool statistic: false
    readonly property bool memory: fact.tone !== undefined
    readonly property color ink: fact.tone >= 0 ? Themes.statusColor(fact.tone, fill) : palette.text
    readonly property color tint: fact.tone >= 0 ? Themes.statusColor(fact.tone, palette.base)
        : memory ? palette.text : palette.highlight
    readonly property color fill: Qt.tint(palette.base, Qt.alpha(tint, memory ? 0.15 : 0.12))
    hoverEnabled: true
    horizontalPadding: (statistic ? 0 : 9) * uiScale
    verticalPadding: (statistic ? 0 : memory ? 5 : 3) * uiScale
    Accessible.role: Accessible.StaticText
    Accessible.name: (memory ? fact.icon.toUpperCase() + " " : "") + fact.text
    Accessible.description: hint
    background: Rectangle {
        visible: !badge.statistic
        radius: Themes.cornerRadius ? (Themes.cornerRadius + 3) * badge.uiScale : 0
        color: badge.fill
    }
    contentItem: RowLayout {
        spacing: 5 * badge.uiScale
        HubIcon {
            uiScale: badge.uiScale
            glyph: badge.fact.icon
            extent: badge.memory ? 19 : 15
            icon.color: badge.ink
        }
        Label {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: badge.fact.text
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: badge.ink
            font.pointSize: badge.font.pointSize * (badge.memory ? 0.98 : 0.89)
            font.weight: badge.memory ? Font.DemiBold : Font.Normal
        }
    }
    RoundedToolTip {
        uiScale: badge.uiScale
        visible: badge.hovered && !!badge.hint
        text: badge.hint
    }
}
