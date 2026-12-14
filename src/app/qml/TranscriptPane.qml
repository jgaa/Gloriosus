pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

Pane {
    id: pane
    required property TranscriptModel transcript
    required property VoiceModel voice
    required property real uiScale
    signal openVoiceRequested
    signal openCleanupRequested

    padding: 12 * uiScale

    readonly property bool selected: (transcript?.selected.length ?? 0) > 0
    readonly property bool capturing: (transcript?.listening ?? false) || (transcript?.paused ?? false)
    readonly property bool idle: (transcript?.ready ?? false) && !capturing && !transcript.busy && !transcript.requesting
    readonly property bool hasAudio: (transcript?.retainedSeconds ?? 0) > 0
    readonly property bool narrow: availableWidth < 700 * uiScale
    property bool details: false
    property string documentId: ""
    property string savedText: ""
    readonly property bool dirty: editor.text !== savedText
    property var afterDiscard: null

    function duration(value: real): string {
        const seconds = Math.max(0, Math.floor(value))
        const pad = number => String(number).padStart(2, "0")
        return Math.floor(seconds / 3600) + ":" + pad(Math.floor(seconds / 60) % 60) + ":" + pad(seconds % 60)
    }

    function sizeLabel(value: real): string {
        if (value >= 1024 * 1024 * 1024)
            return qsTr("%1 GiB").arg((value / (1024 * 1024 * 1024)).toFixed(2))
        return qsTr("%1 MiB").arg((value / (1024 * 1024)).toFixed(1))
    }

    function leaveEdit(action: var): void {
        if (dirty) {
            afterDiscard = action
            discardDialog.open()
        } else {
            action()
        }
    }

    function selectSession(id: string): void {
        leaveEdit(() => {
            details = true
            transcript.select(id)
        })
    }

    function updateDocument(): void {
        if (!transcript)
            return
        const id = transcript.selected
        const value = transcript.finalText
        if (documentId !== id || savedText !== value) {
            documentId = id
            savedText = value
            editor.text = value
        }
    }

    Connections {
        target: pane.transcript
        function onChanged() { pane.updateDocument() }
    }

    Dialog {
        id: discardDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("Discard unsaved transcript edits?")
        standardButtons: Dialog.Discard | Dialog.Cancel
        onDiscarded: {
            editor.text = pane.savedText
            const action = pane.afterDiscard
            pane.afterDiscard = null
            if (action)
                action()
            close()
        }
        onRejected: pane.afterDiscard = null
    }

    Dialog {
        id: createDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        width: Math.min(parent.width - 24 * pane.uiScale, 460 * pane.uiScale)
        title: qsTr("New transcript")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            newName.text = ""
            storage.currentIndex = 0
            newName.forceActiveFocus()
        }
        onAccepted: {
            pane.details = true
            pane.transcript.create(newName.text, storage.currentValue)
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 8 * pane.uiScale
            TextField {
                id: newName
                Layout.fillWidth: true
                placeholderText: qsTr("New transcript")
                Accessible.name: qsTr("Transcript name")
                maximumLength: 160
                onAccepted: createDialog.accept()
            }
            ComboBox {
                id: storage
                Layout.fillWidth: true
                Accessible.name: qsTr("Storage")
                textRole: "name"
                valueRole: "policy"
                model: [
                    { name: qsTr("Private · memory only"), policy: 2 },
                    { name: qsTr("Private · temporary disk"), policy: 1 },
                    { name: qsTr("Saved"), policy: 0 }
                ]
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: storage.currentValue === 1
                      ? qsTr("Unencrypted audio is written to this profile’s disk. The app removes its files on close and checks for leftovers at next startup. Text stays in memory.")
                      : storage.currentValue === 0
                        ? qsTr("Audio and text are stored in this profile and can be reopened after restart.")
                        : qsTr("Audio and text stay in memory until the app closes. Export explicitly to keep a copy.")
            }
        }
    }

    Dialog {
        id: renameDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("Rename transcript")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            newTitle.text = pane.transcript.title
            newTitle.selectAll()
            newTitle.forceActiveFocus()
        }
        onAccepted: pane.transcript.rename(newTitle.text)
        TextField {
            id: newTitle
            anchors.fill: parent
            Accessible.name: qsTr("Transcript name")
            maximumLength: 160
            onAccepted: renameDialog.accept()
        }
    }

    Dialog {
        id: archiveDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        width: Math.min(parent.width - 24 * pane.uiScale, 460 * pane.uiScale)
        title: qsTr("Archive audio?")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: finalOnly.checked = false
        onAccepted: pane.transcript.archive(finalOnly.checked)

        ColumnLayout {
            anchors.fill: parent
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Remove about %1 of recording files or memory. Exported copies are kept.").arg(pane.sizeLabel(pane.transcript?.bytes ?? 0))
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: pane.transcript?.untranscribed ?? false
                text: qsTr("Some audio has not been transcribed. Archiving permanently removes it from this session.")
            }
            CheckBox {
                id: finalOnly
                text: qsTr("Keep final text only")
            }
        }
    }

    Dialog {
        id: deleteDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("Delete transcript session?")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: {
            pane.details = false
            pane.transcript.remove()
        }
        Label {
            text: qsTr("This removes the session’s audio and documents. Exported copies are kept.")
            wrapMode: Text.Wrap
        }
    }

    Dialog {
        id: cleanupDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("Format with the private model?")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: fillers.checked = false
        onAccepted: pane.transcript.format(fillers.checked)

        ColumnLayout {
            anchors.fill: parent
            Label {
                text: pane.transcript?.hasEdit
                    ? qsTr("Send the original speech text to the private cleanup model configured in Voice settings. The formatted result replaces the current final text.")
                    : qsTr("Send the original speech text to the private cleanup model configured in Voice settings.")
                wrapMode: Text.Wrap
                Layout.preferredWidth: 340 * pane.uiScale
            }
            CheckBox {
                id: fillers
                text: qsTr("Remove obvious fillers and repetitions")
            }
        }
    }

    FileDialog {
        id: output
        property int format: 0
        fileMode: FileDialog.SaveFile
        title: format === 0 ? qsTr("Export audio") : qsTr("Export transcript text")
        nameFilters: format === 0 ? [qsTr("WAV audio (*.wav)")] :
                    format === 1 ? [qsTr("Plain text (*.txt)")] : [qsTr("Markdown (*.md)")]
        defaultSuffix: format === 0 ? "wav" : format === 1 ? "txt" : "md"
        onAccepted: pane.transcript.exportFile(selectedFile, format)
    }

    RowLayout {
        anchors.fill: parent
        spacing: 12 * pane.uiScale

        ColumnLayout {
            visible: !pane.narrow || !pane.details
            Layout.fillHeight: true
            Layout.fillWidth: pane.narrow
            Layout.preferredWidth: 224 * pane.uiScale
            spacing: 8 * pane.uiScale

            Button {
                Layout.fillWidth: true
                text: qsTr("New transcript")
                icon.source: "icons/new-chat.svg"
                enabled: pane.idle
                onClicked: pane.leaveEdit(() => createDialog.open())
            }

            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                clip: true

                ColumnLayout {
                    width: parent.width
                    spacing: 4 * pane.uiScale

                    Repeater {
                        model: [false, true]
                        delegate: ColumnLayout {
                            id: group
                            required property bool modelData
                            readonly property var entries: (pane.transcript?.sessions ?? []).filter(row => row.saved === modelData)
                            Layout.fillWidth: true
                            spacing: 2 * pane.uiScale

                            Label {
                                Layout.topMargin: 8 * pane.uiScale
                                Layout.fillWidth: true
                                text: group.modelData ? qsTr("Saved transcripts") : qsTr("Private transcripts")
                                font.bold: true
                            }

                            Repeater {
                                model: group.entries
                                delegate: SidebarEntry {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    label: modelData.title
                                    uiScale: pane.uiScale
                                    settingsVisible: false
                                    typeIcon: modelData.temporary ? "icons/data.svg" :
                                              modelData.saved ? "icons/voice.svg" : "icons/private-chat.svg"
                                    selected: pane.transcript?.selected === modelData.key
                                    enabled: selected || pane.idle
                                    onActivated: pane.selectSession(modelData.key)
                                }
                            }
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !pane.selected && (!pane.narrow || pane.details)
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            text: pane.transcript?.error || qsTr("Select a transcript or create one to start recording.")
            wrapMode: Text.Wrap
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: pane.selected && (!pane.narrow || pane.details)
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                width: parent.width
                spacing: 8 * pane.uiScale

                RowLayout {
                    Layout.fillWidth: true
                    ToolButton {
                        visible: pane.narrow
                        icon.source: "icons/chevron-left.svg"
                        Accessible.name: qsTr("Transcript sessions")
                        onClicked: pane.details = false
                    }
                    Label {
                        Layout.fillWidth: true
                        text: pane.transcript?.title ?? ""
                        textFormat: Text.PlainText
                        font.bold: true
                        elide: Text.ElideRight
                    }
                    ToolButton {
                        text: qsTr("Rename")
                        enabled: pane.idle && !pane.dirty
                        onClicked: renameDialog.open()
                    }
                }

                Label {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: pane.transcript?.device.length
                        ? qsTr("Microphone · %1").arg(pane.transcript.device)
                        : qsTr("Microphone follows Voice settings")
                    wrapMode: Text.Wrap
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6 * pane.uiScale
                    Button {
                        text: pane.transcript?.paused ? qsTr("Resume") : pane.hasAudio ? qsTr("Record more") : qsTr("Record")
                        icon.source: "icons/voice.svg"
                        enabled: pane.selected && !pane.transcript.archived && !pane.transcript.listening &&
                                 !pane.transcript.busy && !pane.transcript.requesting && !pane.dirty
                        onClicked: pane.transcript.record(speechGate.checked)
                    }
                    Button {
                        text: qsTr("Pause")
                        icon.source: "icons/pause.svg"
                        enabled: (pane.transcript?.listening ?? false) && !pane.transcript.busy
                        onClicked: pane.transcript.pause()
                    }
                    Button {
                        text: qsTr("Stop")
                        icon.source: "icons/stop.svg"
                        enabled: pane.capturing && !pane.transcript.busy
                        onClicked: pane.transcript.stop()
                    }
                    CheckBox {
                        id: speechGate
                        text: qsTr("Skip silence")
                        checked: true
                        enabled: !pane.capturing && !(pane.transcript?.busy ?? true)
                    }
                    Button {
                        text: qsTr("Voice settings")
                        onClicked: pane.openVoiceRequested()
                    }
                }

                ProgressBar {
                    Layout.fillWidth: true
                    visible: pane.capturing
                    value: pane.transcript?.level ?? 0
                    Accessible.name: qsTr("Microphone level")
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Elapsed %1 · Retained %2 · %3")
                        .arg(pane.duration(pane.transcript?.elapsedSeconds ?? 0))
                        .arg(pane.duration(pane.transcript?.retainedSeconds ?? 0))
                        .arg(pane.sizeLabel(pane.transcript?.bytes ?? 0))
                }

                Label {
                    Layout.fillWidth: true
                    visible: (pane.transcript?.freeBytes ?? -1) >= 0
                    wrapMode: Text.Wrap
                    text: {
                        const free = pane.transcript?.freeBytes ?? 0
                        if (pane.transcript?.memoryOnly) {
                            if (free < 5 * 1024 * 1024)
                                return qsTr("Private audio budget is nearly full · %1 free").arg(pane.sizeLabel(free))
                            return qsTr("Private audio budget · %1 free").arg(pane.sizeLabel(free))
                        }
                        return qsTr("%1 disk space available").arg(pane.sizeLabel(free))
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: pane.hasAudio && !pane.capturing && !(pane.transcript?.archived ?? false)
                    Button {
                        text: pane.transcript?.playing ? qsTr("Stop playback") : qsTr("Play")
                        icon.source: pane.transcript?.playing ? "icons/stop.svg" : "icons/play.svg"
                        enabled: pane.idle
                        onClicked: pane.transcript.playing ? pane.transcript.stopPlayback() : pane.transcript.play()
                    }
                    Slider {
                        Layout.fillWidth: true
                        from: 0
                        to: pane.transcript?.retainedSeconds ?? 0
                        value: pane.transcript?.playbackSeconds ?? 0
                        enabled: pane.idle
                        Accessible.name: qsTr("Playback position")
                        onPressedChanged: if (!pressed) pane.transcript.seek(value)
                        onMoved: if (!pressed) pane.transcript.seek(value)
                    }
                    Label { text: pane.duration(pane.transcript?.playbackSeconds ?? 0) }
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6 * pane.uiScale

                    ComboBox {
                        id: language
                        Accessible.name: qsTr("Transcription language")
                        textRole: "name"
                        valueRole: "code"
                        model: pane.voice?.enabledLanguages ?? []
                        enabled: pane.selected && !(pane.transcript?.busy ?? true)
                        onModelChanged: currentIndex = indexOfValue(pane.voice?.defaultLanguage ?? "")
                        Component.onCompleted: currentIndex = indexOfValue(pane.voice?.defaultLanguage ?? "")
                    }
                    Button {
                        text: qsTr("Transcribe")
                        enabled: pane.selected && (pane.hasAudio || pane.capturing) && !pane.transcript.archived &&
                                 !pane.transcript.busy && !pane.transcript.requesting && !pane.dirty && pane.voice.enabled && pane.voice.modelInstalled
                        onClicked: pane.transcript.transcribe(language.currentValue ?? "", false)
                    }
                    Button {
                        text: qsTr("Full rerun")
                        visible: (pane.transcript?.raw.length ?? 0) > 0
                        enabled: pane.idle && pane.hasAudio && !pane.dirty && pane.voice.enabled && pane.voice.modelInstalled
                        onClicked: pane.transcript.transcribe(language.currentValue ?? "", true)
                    }
                    Button {
                        text: qsTr("Cancel")
                        visible: pane.transcript?.cancellable ?? false
                        onClicked: pane.transcript.cancelWork()
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: pane.selected && !pane.voice?.modelInstalled && !pane.transcript.archived
                    wrapMode: Text.Wrap
                    text: qsTr("Install a Whisper model in Voice settings to transcribe locally.")
                }

                Label {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: pane.transcript?.error || pane.transcript?.status || (pane.transcript?.archived ? qsTr("Archived") : "")
                    wrapMode: Text.Wrap
                }

                ProgressBar {
                    Layout.fillWidth: true
                    visible: pane.transcript?.busy ?? false
                    indeterminate: (pane.transcript?.progress ?? -1) < 0
                    value: Math.max(0, pane.transcript?.progress ?? -1) / 100
                    Accessible.name: pane.transcript?.status ?? ""
                }

                Label {
                    Layout.fillWidth: true
                    visible: (pane.transcript?.language.length ?? 0) > 0
                    text: qsTr("Recognized language · %1").arg(pane.transcript?.language ?? "")
                }

                ToolButton {
                    id: rawToggle
                    visible: (pane.transcript?.raw.length ?? 0) > 0 && (pane.transcript?.hasEdit ?? false)
                    checkable: true
                    text: checked ? qsTr("Hide original") : qsTr("Show original")
                }

                TextArea {
                    Layout.fillWidth: true
                    visible: rawToggle.visible && rawToggle.checked
                    text: visible ? pane.transcript.raw : ""
                    readOnly: true
                    textFormat: TextEdit.PlainText
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    Accessible.name: qsTr("Original transcript")
                }

                TextArea {
                    id: editor
                    textFormat: TextEdit.PlainText
                    Layout.fillWidth: true
                    Layout.minimumHeight: 140 * pane.uiScale
                    visible: (pane.transcript?.raw.length ?? 0) > 0 || (pane.transcript?.hasEdit ?? false)
                    readOnly: !pane.idle
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    Accessible.name: pane.transcript?.hasEdit ? qsTr("Final transcript") : qsTr("Transcript")
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6 * pane.uiScale
                    Button {
                        text: qsTr("Save edits")
                        visible: editor.visible
                        enabled: pane.idle && pane.dirty
                        onClicked: pane.transcript.saveEdit(editor.text)
                    }
                    Button {
                        text: qsTr("Copy")
                        visible: editor.visible
                        enabled: editor.text.length > 0
                        onClicked: pane.transcript.copy(editor.text)
                    }
                    Button {
                        text: qsTr("Format…")
                        visible: editor.visible
                        enabled: pane.idle && !pane.dirty && (pane.transcript?.canCleanup ?? false)
                        onClicked: cleanupDialog.open()
                    }
                    Button {
                        text: qsTr("Configure formatting")
                        visible: editor.visible && !pane.transcript.canCleanup && !pane.transcript.archived
                        onClicked: pane.openCleanupRequested()
                    }
                    Button {
                        text: qsTr("Export text…")
                        visible: editor.visible
                        enabled: pane.idle && !pane.dirty
                        onClicked: { output.format = 1; output.open() }
                    }
                    Button {
                        text: qsTr("Export Markdown…")
                        visible: editor.visible
                        enabled: pane.idle && !pane.dirty
                        onClicked: { output.format = 2; output.open() }
                    }
                    Button {
                        text: qsTr("Export WAV…")
                        enabled: pane.idle && pane.hasAudio
                        onClicked: { output.format = 0; output.open() }
                    }
                    Button {
                        text: qsTr("Archive audio…")
                        enabled: pane.idle && pane.hasAudio && !pane.dirty
                        onClicked: archiveDialog.open()
                    }
                    Button {
                        text: qsTr("Delete session…")
                        enabled: pane.idle
                        onClicked: pane.leaveEdit(() => deleteDialog.open())
                    }
                }
            }
        }
    }
}
