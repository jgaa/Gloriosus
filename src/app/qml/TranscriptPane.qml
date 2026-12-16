pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

Pane {
    id: pane
    required property TranscriptModel transcript
    required property ChatModel workflows
    required property VoiceModel voice
    required property real uiScale
    signal openVoiceRequested
    signal openCleanupRequested
    signal openWorkflowRequested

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

    component TranscriptAction: ToolButton {
        id: action

        implicitWidth: Math.max(implicitContentWidth + leftPadding + rightPadding, 28 * pane.uiScale)
        implicitHeight: Math.max(implicitContentHeight + topPadding + bottomPadding, 28 * pane.uiScale)
        display: AbstractButton.IconOnly
        flat: true
        hoverEnabled: true
        icon.width: 17 * pane.uiScale
        icon.height: 17 * pane.uiScale
        icon.color: palette.buttonText
        Accessible.name: text

        RoundedToolTip {
            uiScale: pane.uiScale
            visible: action.hovered || action.visualFocus
            text: action.text
        }
    }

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
        function onPreviewCollapsedChanged() { previewToggle.checked = !pane.transcript.previewCollapsed }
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
        property url audioSource: ""
        readonly property bool importing: audioSource.toString().length > 0
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        width: Math.min(parent.width - 24 * pane.uiScale, 460 * pane.uiScale)
        title: importing ? qsTr("Import audio") : qsTr("New transcript")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            newName.text = ""
            storage.currentIndex = 0
            appendImport.checked = false
            if (importing && appendImport.visible)
                appendImport.forceActiveFocus()
            else
                newName.forceActiveFocus()
        }
        onAccepted: {
            pane.details = true
            if (importing)
                pane.transcript.importAudio(audioSource, appendImport.checked, newName.text, storage.currentValue)
            else
                pane.transcript.create(newName.text, storage.currentValue)
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 8 * pane.uiScale
            CheckBox {
                id: appendImport
                Layout.fillWidth: true
                visible: createDialog.importing && pane.selected && !pane.transcript.archived
                text: qsTr("Append to selected transcript")
            }
            Label {
                Layout.fillWidth: true
                visible: appendImport.visible && appendImport.checked
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                text: qsTr("The audio will use the storage setting of %1.").arg(pane.transcript.title)
            }
            TextField {
                id: newName
                visible: !appendImport.checked
                Layout.fillWidth: true
                placeholderText: createDialog.importing ? qsTr("Use audio filename") : qsTr("New transcript")
                Accessible.name: qsTr("Transcript name")
                maximumLength: 160
                onAccepted: createDialog.accept()
            }
            ComboBox {
                id: storage
                visible: !appendImport.checked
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
                visible: !appendImport.checked
                wrapMode: Text.Wrap
                text: storage.currentValue === 1
                      ? qsTr("Unencrypted audio is written to this profile’s disk. The app removes its files on close and checks for leftovers at next startup. Text stays in memory.")
                      : storage.currentValue === 0
                        ? qsTr("Audio and text are stored in this profile and can be reopened after restart.")
                        : qsTr("Audio and text stay in memory until the app closes. Export explicitly to keep a copy.")
            }
        }
    }

    FileDialog {
        id: audioInput
        title: qsTr("Import audio")
        fileMode: FileDialog.OpenFile
        onAccepted: {
            createDialog.audioSource = selectedFile
            createDialog.open()
        }
    }

    Dialog {
        id: handoff
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        width: Math.min(parent.width - 24 * pane.uiScale, 460 * pane.uiScale)
        title: qsTr("Send to workflow")
        property string snapshot: ""
        property bool privateSource: false
        property bool checking: false
        property string error: ""

        function prepare(): void {
            snapshot = editor.text
            privateSource = pane.transcript.privateSession
            destination.currentIndex = destination.count > 0 ? 0 : -1
            error = ""
            open()
        }

        function stage(id: string, confirmed: bool): void {
            checking = true
            error = ""
            pane.workflows.insertTranscript(id, snapshot, privateSource, confirmed)
        }

        onAboutToHide: {
            if (checking)
                pane.workflows.cancelTranscriptHandoff()
            checking = false
            snapshot = ""
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 8 * pane.uiScale
            ComboBox {
                id: destination
                Layout.fillWidth: true
                Accessible.name: qsTr("Workflow")
                enabled: !handoff.checking
                model: pane.workflows.chats.map(row => ({
                    key: row.key,
                    saved: !row.private,
                    name: row.private ? qsTr("%1 · Private").arg(row.label) : qsTr("%1 · Saved").arg(row.label)
                }))
                textRole: "name"
                valueRole: "key"
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: destination.count > 0
                    ? qsTr("The transcript is appended to the workflow draft for review. Run it from Workflows when ready.")
                    : qsTr("Create a workflow before sending transcript text.")
            }
            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: handoff.error
            }
            ProgressBar {
                Layout.fillWidth: true
                visible: handoff.checking
                indeterminate: true
                Accessible.name: qsTr("Checking workflow compatibility")
            }
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: handoff.close()
            }
            Button {
                text: qsTr("Add to draft")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                enabled: destination.currentIndex >= 0 && !handoff.checking && !pane.workflows.commandPending
                onClicked: {
                    if (handoff.privateSource && destination.model[destination.currentIndex].saved) {
                        privateTransfer.workflowId = destination.currentValue
                        privateTransfer.open()
                    } else {
                        handoff.stage(destination.currentValue, false)
                    }
                }
            }
        }
    }

    Dialog {
        id: privateTransfer
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        width: Math.min(parent.width - 24 * pane.uiScale, 460 * pane.uiScale)
        title: qsTr("Copy private text to a saved workflow?")
        property string workflowId: ""
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: handoff.stage(workflowId, true)
        Label {
            wrapMode: Text.Wrap
            text: qsTr("If you run this workflow, the copied text and its results are retained in the saved workflow’s history.")
        }
    }

    Connections {
        target: pane.workflows
        function onTranscriptHandoffFinished(inserted: bool, error: string) {
            if (!handoff.checking)
                return
            handoff.checking = false
            if (inserted) {
                handoff.close()
                pane.openWorkflowRequested()
            } else {
                handoff.error = error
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
                text: qsTr("Some audio has no current transcription. Archiving permanently removes it from this session.")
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
        options: FileDialog.DontConfirmOverwrite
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
                onClicked: pane.leaveEdit(() => {
                    createDialog.audioSource = ""
                    createDialog.open()
                })
            }

            Button {
                Layout.fillWidth: true
                text: qsTr("Import audio…")
                enabled: pane.idle
                onClicked: pane.leaveEdit(() => audioInput.open())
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

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !pane.selected && (!pane.narrow || pane.details)
            Item { Layout.fillHeight: true }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: pane.transcript?.error || pane.transcript?.status || qsTr("Select a transcript or create one to start recording.")
                wrapMode: Text.Wrap
            }
            ProgressBar {
                Layout.alignment: Qt.AlignHCenter
                visible: pane.transcript?.cancellable ?? false
                indeterminate: (pane.transcript?.progress ?? -1) < 0
                value: Math.max(0, pane.transcript?.progress ?? -1) / 100
            }
            Button {
                Layout.alignment: Qt.AlignHCenter
                visible: pane.transcript?.cancellable ?? false
                text: qsTr("Cancel")
                onClicked: pane.transcript.cancelWork()
            }
            Item { Layout.fillHeight: true }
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
                        onClicked: pane.transcript.record(speechGate.checked, livePreview.checked, language.currentValue ?? "")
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
                    CheckBox {
                        id: livePreview
                        text: qsTr("Live preview")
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
                    id: previewToggle
                    visible: pane.transcript?.previewVisible ?? false
                    checkable: true
                    checked: true
                    text: checked ? qsTr("Hide provisional preview") : qsTr("Show provisional preview")
                }

                Label {
                    Layout.fillWidth: true
                    visible: previewToggle.visible && previewToggle.checked && text.length > 0
                    wrapMode: Text.Wrap
                    text: pane.transcript?.previewStatus || (pane.transcript?.previewGap
                        ? qsTr("Some speech is missing from the preview.") : "")
                }

                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(previewArea.implicitHeight, 180 * pane.uiScale)
                    visible: previewToggle.visible && previewToggle.checked && previewArea.text.length > 0
                    contentWidth: availableWidth
                    clip: true
                    TextArea {
                        id: previewArea
                        textFormat: TextEdit.PlainText
                        readOnly: true
                        selectByMouse: true
                        wrapMode: TextEdit.Wrap
                        text: pane.transcript?.previewText ?? ""
                        Accessible.name: qsTr("Provisional transcript")
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: (pane.transcript?.untranscribed ?? false) && (pane.transcript?.raw.length ?? 0) > 0
                    wrapMode: Text.Wrap
                    text: qsTr("The text shown is from an earlier transcription. Transcribe to process the full recording.")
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
                    spacing: 3 * pane.uiScale
                    TranscriptAction {
                        text: qsTr("Save edits")
                        icon.source: "icons/check.svg"
                        visible: editor.visible
                        enabled: pane.idle && pane.dirty
                        onClicked: pane.transcript.saveEdit(editor.text)
                    }
                    TranscriptAction {
                        text: qsTr("Copy")
                        icon.source: "icons/copy.svg"
                        visible: editor.visible
                        enabled: editor.text.length > 0
                        onClicked: pane.transcript.copy(editor.text)
                    }
                    TranscriptAction {
                        text: qsTr("Send to workflow…")
                        icon.source: "icons/send.svg"
                        visible: editor.visible
                        enabled: pane.idle && editor.text.length > 0
                        onClicked: handoff.prepare()
                    }
                    TranscriptAction {
                        text: qsTr("Format…")
                        icon.source: "icons/skills.svg"
                        visible: editor.visible
                        enabled: pane.idle && !pane.dirty && (pane.transcript?.canCleanup ?? false)
                        onClicked: cleanupDialog.open()
                    }
                    TranscriptAction {
                        text: qsTr("Configure formatting")
                        icon.source: "icons/gear.svg"
                        visible: editor.visible && !pane.transcript.canCleanup && !pane.transcript.archived
                        onClicked: pane.openCleanupRequested()
                    }
                    TranscriptAction {
                        text: qsTr("Export text…")
                        icon.source: "icons/export-text.svg"
                        visible: editor.visible
                        enabled: pane.idle && !pane.dirty
                        onClicked: { output.format = 1; output.open() }
                    }
                    TranscriptAction {
                        text: qsTr("Export Markdown…")
                        icon.source: "icons/export-markdown.svg"
                        visible: editor.visible
                        enabled: pane.idle && !pane.dirty
                        onClicked: { output.format = 2; output.open() }
                    }
                    TranscriptAction {
                        text: qsTr("Export WAV…")
                        icon.source: "icons/export-audio.svg"
                        enabled: pane.idle && pane.hasAudio
                        onClicked: { output.format = 0; output.open() }
                    }
                    TranscriptAction {
                        text: qsTr("Archive audio…")
                        icon.source: "icons/archive.svg"
                        enabled: pane.idle && pane.hasAudio && !pane.dirty
                        onClicked: archiveDialog.open()
                    }
                    TranscriptAction {
                        text: qsTr("Delete session…")
                        icon.source: "icons/trash.svg"
                        enabled: pane.idle
                        onClicked: pane.leaveEdit(() => deleteDialog.open())
                    }
                }
            }
        }
    }
}
