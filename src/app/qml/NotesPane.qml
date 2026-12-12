pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: notes

    required property ChatModel chat
    required property real uiScale
    readonly property bool compact: availableWidth < 570 * uiScale
    readonly property bool dirty: editing && (titleField.text !== savedTitle || editor.text !== savedMarkdown || origin.length > 0)
    property bool editing: false
    property string selectedKey: ""
    property string origin: ""
    property string answerId: ""
    property string privateSession: ""
    property bool privateNote: false
    property string savedTitle: ""
    property string savedMarkdown: ""
    property var afterDiscard: null
    property bool reloadPending: false

    function leave(action: var): void {
        if (dirty) {
            afterDiscard = action
            discardDialog.open()
        } else {
            action()
        }
    }

    function clear(): void {
        editing = false
        selectedKey = ""
        origin = ""
        answerId = ""
        privateSession = ""
        privateNote = false
        savedTitle = ""
        savedMarkdown = ""
        titleField.text = ""
        editor.text = ""
    }

    function openNote(key: string): void {
        const note = chat.notes.find(entry => entry.key === key)
        clear()
        if (!note)
            return
        selectedKey = key
        savedTitle = note.title
        savedMarkdown = note.markdown
        privateNote = note.private
        privateSession = note.session
        titleField.text = savedTitle
        editor.text = savedMarkdown
        editing = true
    }

    function startNote(): void {
        clear()
        editing = true
        titleField.forceActiveFocus()
    }

    function fromAnswer(chatId: string, answer: string, title: string, markdown: string, memoryOnly: bool): void {
        leave(() => {
            startNote()
            origin = chatId
            answerId = answer
            privateNote = memoryOnly
            privateSession = memoryOnly ? chatId : ""
            titleField.text = title
            editor.text = markdown
        })
    }

    onVisibleChanged: {
        if (visible && chat) {
            reloadPending = chat.commandPending
            if (!reloadPending)
                chat.reloadNotes()
        }
    }

    Connections {
        target: notes.chat
        function onCommandPendingChanged() {
            if (notes.reloadPending && !notes.chat.commandPending) {
                notes.reloadPending = false
                Qt.callLater(notes.chat.reloadNotes)
            }
        }
        function onNoteSaved(key: string) { notes.openNote(key) }
        function onNoteDeleted(key: string) {
            if (notes.selectedKey === key)
                notes.clear()
        }
        function onChatsChanged() {
            if (notes.privateSession.length > 0 &&
                    !notes.chat.chats.some(row => row.key === notes.privateSession))
                notes.clear()
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: 10 * notes.uiScale

        ColumnLayout {
            visible: !notes.compact || !notes.editing
            Layout.fillHeight: true
            Layout.fillWidth: notes.compact
            Layout.preferredWidth: 220 * notes.uiScale
            Layout.maximumWidth: notes.compact ? Infinity : 275 * notes.uiScale

            Button {
                text: qsTr("Add note")
                objectName: "addNote"
                Layout.fillWidth: true
                enabled: !notes.chat.commandPending
                onClicked: notes.leave(notes.startNote)
            }
            ListView {
                id: list
                objectName: "notesList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: notes.chat.notes
                Label {
                    anchors.centerIn: parent
                    visible: list.count === 0 && notes.compact
                    text: qsTr("No notes yet.")
                }
                ScrollBar.vertical: ScrollBar {}
                delegate: ItemDelegate {
                    id: entry
                    required property var modelData
                    width: list.width
                    text: modelData.private ? qsTr("%1 · Session only").arg(modelData.title) : modelData.title
                    highlighted: notes.selectedKey === modelData.key
                    enabled: !notes.chat.commandPending
                    contentItem: Label {
                        text: entry.text
                        color: entry.highlighted ? palette.highlightedText : palette.text
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                    }
                    onClicked: notes.leave(() => notes.openNote(modelData.key))
                }
            }
        }

        Label {
            visible: !notes.editing && !notes.compact
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            text: notes.chat.notes.length > 0 ? qsTr("Select a note.") : qsTr("No notes yet.")
        }

        ColumnLayout {
            visible: notes.editing
            Layout.fillWidth: true
            Layout.fillHeight: true

            Button {
                visible: notes.compact
                text: qsTr("Back to notes")
                onClicked: notes.leave(notes.clear)
            }

            TextField {
                id: titleField
                objectName: "noteTitle"
                Layout.fillWidth: true
                placeholderText: qsTr("Title")
                Accessible.name: qsTr("Note title")
                maximumLength: 120
                selectByMouse: true
            }
            Label {
                visible: notes.privateNote
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Session only. This note is cleared when the private chat is deleted or the app closes.")
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                clip: true
                TextArea {
                    id: editor
                    objectName: "noteMarkdown"
                    placeholderText: qsTr("Markdown")
                    Accessible.name: qsTr("Note Markdown")
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    textFormat: TextEdit.PlainText
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Button {
                    text: qsTr("Save")
                    objectName: "saveNote"
                    enabled: !notes.chat.commandPending && titleField.text.trim().length > 0 &&
                        (notes.dirty || notes.selectedKey.length === 0)
                    onClicked: notes.chat.saveNote(notes.selectedKey, titleField.text, editor.text, notes.origin, notes.answerId)
                }
                Button {
                    text: qsTr("Cancel")
                    enabled: !notes.chat.commandPending
                    onClicked: {
                        const key = notes.selectedKey
                        notes.leave(() => {
                            if (key.length > 0)
                                notes.openNote(key)
                            else
                                notes.clear()
                        })
                    }
                }
                Item { Layout.fillWidth: true }
                Button {
                    text: qsTr("Delete")
                    visible: notes.selectedKey.length > 0
                    enabled: !notes.chat.commandPending
                    onClicked: deleteDialog.open()
                }
            }
            Label {
                Layout.fillWidth: true
                text: notes.chat.error
                visible: text.length > 0
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                Accessible.role: Accessible.AlertMessage
            }
        }
    }

    Dialog {
        id: discardDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("Discard unsaved note edits?")
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: {
            const action = notes.afterDiscard
            notes.afterDiscard = null
            notes.clear()
            if (action)
                action()
        }
        onRejected: notes.afterDiscard = null
    }

    Dialog {
        id: deleteDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("Delete this note?")
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: notes.chat.deleteNote(notes.selectedKey)
    }
}
