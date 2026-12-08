pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog

    property ApprovalModel approvals
    required property real uiScale
    property string chatKey
    readonly property var pending: approvals ? approvals.requests.filter(request => request.chat === chatKey) : []
    readonly property var request: pending.length ? pending[Math.max(0, Math.min(selector.currentIndex, pending.length - 1))] : null

    readonly property string requestId: request?.id ?? ""

    title: qsTr("Tool approvals")
    modal: true

    function showChat(key: string): void {
        chatKey = key
        if (pending.length)
            open()
    }

    onRequestIdChanged: {
        scope.currentIndex = 0
        if (opened && !request)
            close()
    }

    component Disclosure: ColumnLayout {
        id: disclosure
        required property string title
        required property string value

        visible: value.length > 0
        Layout.fillWidth: true
        spacing: 3 * dialog.uiScale

        Label {
            text: disclosure.title
            font.bold: true
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }

        TextArea {
            Layout.fillWidth: true
            text: disclosure.value
            textFormat: TextEdit.PlainText
            wrapMode: TextEdit.WrapAnywhere
            readOnly: true
            selectByMouse: true
        }
    }

    contentItem: ScrollView {
        id: scroll
        contentWidth: availableWidth
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        clip: true

        ColumnLayout {
            width: scroll.availableWidth
            spacing: 8 * dialog.uiScale

            ComboBox {
                id: selector
                visible: dialog.pending.length > 1
                Layout.fillWidth: true
                model: dialog.pending
                textRole: "tool"
                Accessible.name: qsTr("Pending requests")
            }

            Disclosure { title: qsTr("Tool"); value: dialog.request?.tool ?? "" }
            Disclosure { title: qsTr("Effect"); value: dialog.request?.effects ?? "" }
            Disclosure { title: qsTr("Destination"); value: dialog.request?.destination ?? "" }
            Disclosure { title: qsTr("Arguments"); value: dialog.request?.arguments ?? "" }
            Disclosure { title: qsTr("Outbound request"); value: dialog.request?.payload ?? "" }

            Label { text: qsTr("Remembered permission scope") }
            ComboBox {
                id: scope
                objectName: "approvalScope"
                Layout.fillWidth: true
                enabled: dialog.request?.canRemember ?? false
                model: [qsTr("Specific request"), qsTr("This tool")]
                Accessible.name: qsTr("Remembered permission scope")
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: scope.currentIndex === 0
                    ? qsTr("Match this exact URL, command, or other request.")
                    : qsTr("Allow this tool to make other requests without asking again, within its enabled permissions.")
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: (dialog.request?.canRemember ?? false) && !(dialog.request?.canAlways ?? false)
                text: qsTr("This private chat keeps its permissions in memory.")
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: text.length > 0
                text: dialog.approvals?.error ?? ""
                Accessible.role: Accessible.AlertMessage
            }

            GridLayout {
                Layout.fillWidth: true
                columns: width >= 225 * dialog.uiScale ? 2 : 1

                Repeater {
                    model: [qsTr("Deny"), qsTr("Only this time"), qsTr("Always in this chat"), qsTr("Always allow")]

                    Button {
                        required property string modelData
                        required property int index
                        objectName: "approvalDecision" + index
                        text: modelData
                        Layout.fillWidth: true
                        enabled: dialog.request !== null && !dialog.approvals.busy
                            && (index < 2 || (index === 2 ? dialog.request.canRemember : dialog.request.canAlways))
                        onClicked: dialog.approvals.resolve(dialog.request.id, index, scope.currentIndex)
                    }
                }
            }
        }
    }
}
