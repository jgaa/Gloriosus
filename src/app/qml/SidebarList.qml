pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls

ListView {
    id: sidebar

    required property real uiScale
    property string selectedKey
    property string settingsLabel: qsTr("Settings")
    property bool settingsEnabled: true
    property bool settingsVisible: true
    property bool showEntryTooltips: false
    property var approvalChatKeys: []

    signal activated(string key)
    signal settingsRequested(string key)
    signal approvalRequested(string key)
    signal menuRequested(string key, string label, point position)

    clip: true
    ScrollBar.vertical: ScrollBar { id: scrollbar }

    // Entries supply a key, label and optional section. Equal sections are contiguous.
    delegate: Column {
        id: row
        required property var modelData
        required property int index
        width: Math.max(0, sidebar.width - (scrollbar.visible ? scrollbar.width : 0))

        Label {
            visible: text.length > 0 && (row.index === 0 || sidebar.model[row.index - 1]?.section !== text)
            width: parent.width
            padding: 5 * sidebar.uiScale
            text: row.modelData.section ?? ""
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.bold: true
        }

        SidebarEntry {
            id: entry
            objectName: "sidebarEntry"
            width: parent.width
            uiScale: sidebar.uiScale
            label: row.modelData.label
            selected: row.modelData.key === sidebar.selectedKey
            showTooltip: sidebar.showEntryTooltips
            settingsLabel: sidebar.settingsLabel
            settingsEnabled: sidebar.settingsEnabled
            settingsVisible: sidebar.settingsVisible
            typeIcon: row.modelData.icon ? Qt.resolvedUrl("icons/" + row.modelData.icon + ".svg") : ""
            approvalPending: sidebar.approvalChatKeys.includes(row.modelData.key)
            onApprovalRequested: sidebar.approvalRequested(row.modelData.key)
            onActivated: sidebar.activated(row.modelData.key)
            onSettingsRequested: sidebar.settingsRequested(row.modelData.key)
            onMenuRequested: (x, y) => sidebar.menuRequested(row.modelData.key, label, mapToItem(sidebar, x, y))
        }
    }
}
