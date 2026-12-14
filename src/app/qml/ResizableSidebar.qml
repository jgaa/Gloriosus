pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls

Item {
    id: layout

    property alias sidebar: listHost.data
    property alias detail: detailHost.data
    required property real uiScale
    property real preferredWidth: 250
    property bool singlePane: false
    property bool showDetail: false
    signal widthAdjusted(real logicalWidth)

    readonly property real handleWidth: 10 * uiScale
    readonly property real availableWidth: Math.max(0, width - handleWidth)
    readonly property real minimumSidebar: Math.min(120 * uiScale, availableWidth * 0.30)
    readonly property real maximumSidebar: Math.max(minimumSidebar,
        availableWidth - Math.min(240 * uiScale, availableWidth * 0.62))

    function adjust(pixels: real): void {
        widthAdjusted(Math.max(minimumSidebar, Math.min(pixels, maximumSidebar)) / uiScale)
    }

    Item {
        id: listHost
        visible: !layout.singlePane || !layout.showDetail
        width: layout.singlePane ? layout.width : Math.max(layout.minimumSidebar, Math.min(layout.maximumSidebar, layout.preferredWidth * layout.uiScale))
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
    }

    Control {
        id: divider
        objectName: "sidebarDivider"
        visible: !layout.singlePane
        x: listHost.width
        width: layout.handleWidth
        height: parent.height
        background: Rectangle {
            color: resizeArea.containsMouse || resizeArea.pressed || divider.activeFocus
                ? divider.palette.mid : divider.palette.window
        }
        activeFocusOnTab: true
        Accessible.role: Accessible.Slider
        Accessible.name: qsTr("Sidebar width")
        Keys.onLeftPressed: layout.adjust(listHost.width - 12 * layout.uiScale)
        Keys.onRightPressed: layout.adjust(listHost.width + 12 * layout.uiScale)

        Rectangle {
            anchors.centerIn: parent
            width: layout.uiScale
            height: parent.height
            color: divider.palette.mid
        }

        MouseArea {
            id: resizeArea
            property real startX
            property real startWidth
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.SplitHCursor
            preventStealing: true
            onPressed: mouse => {
                divider.forceActiveFocus()
                startX = mapToItem(layout, mouse.x, mouse.y).x
                startWidth = listHost.width
            }
            onPositionChanged: mouse => {
                if (pressed)
                    layout.adjust(startWidth + mapToItem(layout, mouse.x, mouse.y).x - startX)
            }
        }
    }

    Item {
        id: detailHost
        visible: !layout.singlePane || layout.showDetail
        anchors.left: layout.singlePane ? parent.left : divider.right
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
    }
}
