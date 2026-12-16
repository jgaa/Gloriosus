import QtQuick
import QtQuick.Controls.Basic as Basic

Basic.ToolButton {
    required property real uiScale
    required property string glyph
    property real extent: 16
    implicitWidth: extent * uiScale
    implicitHeight: implicitWidth
    enabled: false
    Accessible.ignored: true
    padding: 0
    background: null
    icon.source: glyph ? "icons/" + glyph + ".svg" : ""
    icon.width: implicitWidth
    icon.height: implicitHeight
    icon.color: palette.active.text
}
