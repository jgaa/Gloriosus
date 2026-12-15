pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property ChatModel chat
    property AssistantModel assistants
    readonly property var activeAssistant: assistants?.assistants.find(row => row.key === chat.chatSettings.assistant) ?? null
    readonly property string selectedModel: chat.chatSettings.selectedModel ?? ""
    readonly property bool selectedModelAvailable: chat.models.some(row => row.key === selectedModel)
    readonly property string effectiveModel: selectedModelAvailable ? selectedModel :
        activeAssistant?.model || chat.currentModel
    readonly property bool effectiveModelAvailable: chat.models.some(row => row.key === effectiveModel)
    property ApprovalModel approvals
    property VoiceModel voice
    readonly property var approvalChatKeys: approvals ? approvals.requests.map(request => request.chat) : []
    required property real uiScale
    property real sidebarWidth: 250
    property real composerHeight: 145
    property bool enterToSend: true
    property string pendingSettings: ""
    property string lastPresentedApproval: ""

    onApprovalChatKeysChanged: Qt.callLater(presentCurrentApproval)
    onVisibleChanged: {
        if (!visible) {
            microphoneDialog.close()
            chat.stopSpeech()
        }
        Qt.callLater(presentCurrentApproval)
    }

    function presentCurrentApproval(): void {
        if (!visible || !approvals || approvalDialog.visible || settingsDialog.visible || microphoneDialog.visible)
            return
        const request = approvals.requests.find(entry => entry.chat === chat.currentChat)
        if (!request || request.id === lastPresentedApproval)
            return
        lastPresentedApproval = request.id
        approvalDialog.showChat(chat.currentChat)
    }
    signal sidebarWidthAdjusted(real width)
    signal openModelsRequested
    signal openAssistantsRequested
    signal openNoteRequested(string chatId, string answerId, string title, string markdown, bool privateNote)

    padding: 12 * uiScale

    function openApprovals(key: string): void {
        pendingSettings = ""
        chat.selectChat(key)
        const request = approvals?.requests.find(entry => entry.chat === key)
        if (request)
            lastPresentedApproval = request.id
        approvalDialog.showChat(key)
    }

    function editChat(key: string): void {
        pendingSettings = key
        chat.selectChat(key)
        openPendingSettings()
    }

    function openPendingSettings(): void {
        if (pendingSettings !== "" && pendingSettings === chat.currentChat && chat.chatSettings.name !== undefined) {
            pendingSettings = ""
            settingsDialog.open()
        }
    }

    Connections {
        target: pane.chat
        function onCurrentChatChanged(): void {
            microphoneDialog.close()
            Qt.callLater(pane.presentCurrentApproval)
        }
        function onChatSettingsChanged() { pane.openPendingSettings() }
    }

    component NewChatButton: ToolButton {
        id: button
        required property string description
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.maximumWidth: 44 * pane.uiScale
        icon.width: 20 * pane.uiScale
        icon.height: 20 * pane.uiScale
        icon.color: palette.buttonText
        enabled: !pane.chat.commandPending
        Accessible.name: description
        RoundedToolTip {
            uiScale: pane.uiScale
            visible: button.hovered
            text: button.description
        }
    }

    component SelectableText: TextEdit {
        id: view
        required property string content
        property bool markdown: false
        property bool allowCopy: true

        Layout.fillWidth: true
        textFormat: markdown ? TextEdit.RichText : TextEdit.PlainText
        wrapMode: TextEdit.Wrap
        readOnly: true
        selectByMouse: allowCopy
        selectByKeyboard: allowCopy
        activeFocusOnTab: allowCopy
        onAllowCopyChanged: {
            if (!allowCopy)
                deselect()
        }

        // Streaming updates must not discard text the user is selecting to copy.
        Binding on text {
            when: !view.allowCopy || view.selectionStart === view.selectionEnd
            value: view.markdown ? ChatMarkdown.render(view.content, view.font) : view.content
            restoreMode: Binding.RestoreNone
        }
    }

    ResizableSidebar {
        anchors.fill: parent
        preferredWidth: pane.sidebarWidth
        uiScale: pane.uiScale
        onWidthAdjusted: width => pane.sidebarWidthAdjusted(width)

        sidebar: ColumnLayout {
            anchors.fill: parent
            spacing: 6 * pane.uiScale

            RowLayout {
                Layout.fillWidth: true
                spacing: 2 * pane.uiScale

                NewChatButton {
                    objectName: "newChatButton"
                    icon.source: "icons/new-chat.svg"
                    description: pane.chat.workflow ? qsTr("New saved workflow") : qsTr("New chat (saved to this profile)")
                    onClicked: pane.chat.newChat(false)
                }

                NewChatButton {
                    objectName: "newPrivateChatButton"
                    icon.source: "icons/private-chat.svg"
                    description: pane.chat.workflow ? qsTr("New private workflow") : qsTr("New private chat (history kept in memory)")
                    onClicked: pane.chat.newChat(true)
                }
            }

            SidebarList {
                id: chatList
                objectName: "chatSidebarList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                uiScale: pane.uiScale
                model: pane.chat.chats
                selectedKey: pane.chat.currentChat
                settingsLabel: pane.chat.workflow ? qsTr("Workflow settings") : qsTr("Chat settings")
                settingsEnabled: !pane.chat.commandPending
                approvalChatKeys: pane.approvalChatKeys
                onApprovalRequested: key => pane.openApprovals(key)
                onActivated: key => {
                    pane.pendingSettings = ""
                    pane.chat.selectChat(key)
                }
                onSettingsRequested: key => pane.editChat(key)
                onMenuRequested: (key, label, position) => {
                    chatMenu.chatKey = key
                    chatMenu.chatName = label
                    chatMenu.popup(pane, chatList.mapToItem(pane, position))
                }
            }
        }

        detail: ColumnLayout {
            id: chatDetail
            anchors.fill: parent
            spacing: 8 * pane.uiScale

            ScrollView {
                id: chatHeader
                Layout.fillWidth: true
                Layout.minimumHeight: 0
                Layout.preferredHeight: headerContent.implicitHeight
                Layout.maximumHeight: Math.max(0, chatDetail.height - chatDetail.spacing
                    - conversationArea.Layout.minimumHeight)
                visible: pane.chat.currentChat.length > 0 || pane.chat.error.length > 0
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                clip: true

                ColumnLayout {
                    id: headerContent
                    width: chatHeader.availableWidth
                    spacing: 8 * pane.uiScale

                    ApprovalAlarm {
                        objectName: "chatApprovalAlarm"
                        visible: pane.approvalChatKeys.includes(pane.chat.currentChat)
                        uiScale: pane.uiScale
                        description: qsTr("Review pending tool approvals")
                        onClicked: pane.openApprovals(pane.chat.currentChat)
                    }

                    Button {
                        objectName: "clearWorkflowHistory"
                        visible: pane.chat.workflow && pane.chat.currentChat.length > 0
                        enabled: transcript.count > 0 && !pane.chat.generating && !pane.chat.commandPending
                        text: qsTr("Clear history…")
                        onClicked: {
                            clearHistoryDialog.workflowId = pane.chat.currentChat
                            clearHistoryDialog.open()
                        }
                    }

                    RowLayout {
                        id: pickerRow
                        Layout.fillWidth: true
                        visible: pane.chat.currentChat.length > 0
                        spacing: 6 * pane.uiScale

                        readonly property real labeledPickerWidth: 150 * pane.uiScale
                        readonly property bool showPickerLabels: chatHeader.availableWidth >=
                            (assistantPicker.visible ? assistantLabel.implicitWidth + labeledPickerWidth + spacing : 0) +
                            (models.visible ? modelLabel.implicitWidth + labeledPickerWidth + spacing : 0) +
                            (assistantPicker.visible && models.visible ? spacing : 0)

                        Label {
                            id: assistantLabel
                            objectName: "chatAssistantLabel"
                            visible: pickerRow.showPickerLabels && assistantPicker.visible
                            text: qsTr("Assistant:")
                            Accessible.ignored: true
                        }

                        ComboBox {
                            id: assistantPicker
                            objectName: "chatAssistantPicker"
                            visible: !!pane.assistants
                            Layout.fillWidth: true
                            Layout.minimumWidth: pickerRow.showPickerLabels ? pickerRow.labeledPickerWidth : 0
                            model: pane.assistants?.assistants ?? []
                            textRole: "label"
                            valueRole: "key"
                            currentIndex: indexOfValue(pane.chat.chatSettings.assistant ?? "")
                            displayText: pane.activeAssistant?.name ?? qsTr("Assistant")
                            enabled: !pane.chat.generating && !pane.chat.commandPending
                            Accessible.name: qsTr("Assistant")
                            Accessible.description: pane.chat.generating ? qsTr("Wait for the current turn to finish.") :
                                qsTr("Changes apply to future turns.")
                            onActivated: index => {
                                const selected = String(valueAt(index))
                                currentIndex = Qt.binding(() => assistantPicker.indexOfValue(pane.chat.chatSettings.assistant ?? ""))
                                pane.chat.selectAssistant(selected)
                            }
                            RoundedToolTip {
                                uiScale: pane.uiScale
                                visible: assistantPicker.hovered || assistantPicker.visualFocus
                                text: pane.chat.generating ? qsTr("%1 · Wait for the current turn to finish.").arg(assistantPicker.displayText) :
                                    assistantPicker.displayText
                            }
                        }

                        Label {
                            id: modelLabel
                            objectName: "chatModelLabel"
                            visible: pickerRow.showPickerLabels && models.visible
                            text: qsTr("Model:")
                            Accessible.ignored: true
                        }

                        ComboBox {
                            id: models
                            objectName: "chatModelPicker"
                            visible: pane.chat.models.length > 0
                            Layout.fillWidth: true
                            Layout.minimumWidth: pickerRow.showPickerLabels ? pickerRow.labeledPickerWidth : 0
                            model: [{key: "", label: qsTr("Use assistant/application default")}].concat(pane.chat.models)
                            textRole: "label"
                            valueRole: "key"
                            currentValue: pane.selectedModelAvailable ? pane.selectedModel : ""
                            enabled: !pane.chat.generating && !pane.chat.commandPending
                            displayText: {
                                const effective = pane.chat.models.find(row => row.key === pane.effectiveModel)
                                return effective?.label ?? (pane.effectiveModel.length > 0
                                    ? qsTr("Selected model unavailable") : qsTr("Select a model"))
                            }
                            Accessible.name: qsTr("Chat model")
                            onActivated: index => pane.chat.selectModel(String(valueAt(index)))
                        }
                    }

                    RowLayout {
                        visible: !!pane.activeAssistant?.model && !pane.selectedModelAvailable && !pane.effectiveModelAvailable
                        Layout.fillWidth: true
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: pane.chat.models.length === 0
                                ? qsTr("The assistant’s preferred model is unavailable.")
                                : qsTr("The assistant’s preferred model is unavailable. Check that the model and its provider are enabled, the provider is set to Private server (localhost or LAN), and the model supports streaming text chat.")
                            wrapMode: Text.Wrap
                        }
                        Button {
                            text: qsTr("Models")
                            onClicked: pane.openModelsRequested()
                        }
                    }

                    ColumnLayout {
                        visible: pane.chat.models.length === 0 && pane.chat.currentChat.length > 0
                        Layout.fillWidth: true
                        spacing: 6 * pane.uiScale

                        Label {
                            Layout.fillWidth: true
                            objectName: "chatModelAvailability"
                            Layout.minimumWidth: 0
                            text: pane.chat.loadingModels ? qsTr("Loading chat models…") : pane.chat.modelAvailability
                            wrapMode: Text.Wrap
                        }

                        Button {
                            visible: !pane.chat.loadingModels
                            text: qsTr("Open model settings")
                            onClicked: pane.openModelsRequested()
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: pane.chat.error.length > 0
                        text: pane.chat.error
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                    }
                }
            }

            ColumnLayout {
                id: conversationArea
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: replyFrame.Layout.minimumHeight
                    + (composer.visible ? composer.Layout.minimumHeight + composerDivider.implicitHeight : 0)
                spacing: 0

                readonly property real minimumPaneHeight: 60
                readonly property real maximumComposerHeight: Math.max(minimumPaneHeight,
                    height - replyFrame.Layout.minimumHeight - composerDivider.implicitHeight)

                function resizeComposer(height: real): void {
                    pane.composerHeight = Math.max(composer.Layout.minimumHeight,
                        Math.min(height, maximumComposerHeight)) / pane.uiScale
                }

                Frame {
                    id: replyFrame
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: conversationArea.minimumPaneHeight + topPadding + bottomPadding
                    padding: 4 * pane.uiScale

                    ListView {
                        id: transcript
                        objectName: "chatTranscript"
                        anchors.fill: parent
                        model: pane.chat
                        clip: true
                        spacing: 4 * pane.uiScale
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar { id: scrollBar }

                        property bool followLatest: true

                        function scrollToLatest() {
                            if (followLatest && pane.visible && !moving && !scrollBar.pressed)
                                positionViewAtEnd()
                        }

                        onContentHeightChanged: Qt.callLater(scrollToLatest)
                        onHeightChanged: Qt.callLater(scrollToLatest)
                        onCountChanged: Qt.callLater(scrollToLatest)
                        onDragStarted: followLatest = false
                        onMovementEnded: followLatest = atYEnd
                        onVisibleChanged: Qt.callLater(scrollToLatest)

                        Connections {
                            target: pane.chat
                            function onCurrentChatChanged() {
                                transcript.followLatest = true
                                microphoneDialog.close()
                            }
                        }

                        Connections {
                            target: scrollBar
                            function onPressedChanged() {
                                if (!scrollBar.pressed)
                                    transcript.followLatest = transcript.atYEnd
                            }
                        }

                        delegate: Pane {
                            id: message
                            required property bool userMessage
                            required property string answer
                            required property string reasoning
                            required property string statusText
                            required property bool restrictedContent
                            required property string answerKey
                            required property bool answerComplete
                            required property var answerAlternatives
                            required property string answerModel
                            required property string answerModelKey
                            required property bool regenerationAvailable

                            readonly property bool answerStarted: answer.trim().length > 0
                            property bool reasoningExpanded: !answerStarted

                            onAnswerStartedChanged: {
                                if (answerStarted)
                                    reasoningExpanded = false
                            }

                            width: Math.max(0, transcript.width - scrollBar.width)
                            padding: 10 * pane.uiScale

                            background: Rectangle {
                                radius: Themes.cornerRadius * pane.uiScale
                                color: message.userMessage ? message.palette.alternateBase : message.palette.base
                            }

                            ColumnLayout {
                                width: message.availableWidth
                                spacing: 5 * pane.uiScale

                                Label {
                                    text: message.userMessage ? qsTr("You") : qsTr("Assistant")
                                    font.bold: true
                                }

                                ToolButton {
                                    id: reasoningToggle
                                    objectName: message.userMessage ? "" : "chatReasoningToggle"
                                    visible: message.reasoning.length > 0
                                    text: message.reasoningExpanded ? "▾" : "▸"
                                    Accessible.name: message.reasoningExpanded ? qsTr("Collapse reasoning") : qsTr("Expand reasoning")
                                    onClicked: message.reasoningExpanded = !message.reasoningExpanded

                                    RoundedToolTip {
                                        uiScale: pane.uiScale
                                        visible: reasoningToggle.hovered
                                        text: reasoningToggle.Accessible.name
                                    }
                                }

                                SelectableText {
                                    objectName: message.userMessage ? "" : "chatReasoningText"
                                    visible: reasoningToggle.visible && message.reasoningExpanded
                                    content: message.reasoning
                                    allowCopy: !message.restrictedContent
                                    color: message.palette.text
                                    selectionColor: message.palette.highlight
                                    selectedTextColor: message.palette.highlightedText
                                    font.family: message.font.family
                                    font.pointSize: message.font.pointSize
                                    font.italic: true
                                    Accessible.name: qsTr("Reasoning")
                                }

                                SelectableText {
                                    objectName: message.userMessage ? "chatUserText" : "chatAnswerText"
                                    visible: message.answerStarted
                                    content: message.answer
                                    allowCopy: !message.restrictedContent
                                    markdown: !message.userMessage
                                    color: message.palette.text
                                    selectionColor: message.palette.highlight
                                    selectedTextColor: message.palette.highlightedText
                                    font: message.font
                                    Accessible.name: message.userMessage ? qsTr("Prompt") : qsTr("Answer")
                                }

                                Label {
                                    Layout.fillWidth: true
                                    visible: message.statusText.length > 0
                                    text: message.statusText
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    font.italic: true
                                }

                                Loader {
                                    Layout.fillWidth: true
                                    active: !message.userMessage && message.answerComplete
                                    visible: active
                                    sourceComponent: AnswerFooter {
                                        chat: pane.chat
                                        uiScale: pane.uiScale
                                        answerId: message.answerKey
                                        modelLabel: message.answerModel
                                        modelKey: message.answerModelKey
                                        regenerationAvailable: message.regenerationAvailable
                                        alternatives: message.answerAlternatives
                                        restricted: message.restrictedContent
                                        hasText: message.answerStarted
                                        onConfigureTranslation: settingsDialog.open()
                                    }
                                }
                            }
                        }
                    }

                    Button {
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 8 * pane.uiScale
                        visible: !transcript.followLatest && !transcript.atYEnd
                        text: qsTr("Jump to latest")
                        onClicked: {
                            transcript.followLatest = true
                            transcript.scrollToLatest()
                        }
                    }

                    Label {
                        anchors.centerIn: parent
                        width: Math.max(0, parent.width - 16 * pane.uiScale)
                        visible: transcript.count === 0 && (models.count > 0 || pane.chat.currentChat.length === 0)
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        text: pane.chat.workflow
                            ? (pane.chat.currentChat.length > 0 ? qsTr("Workflow responses will appear here.") : qsTr("Create a workflow to start."))
                            : (pane.chat.currentChat.length > 0 ? qsTr("Send a message to start the chat.") : qsTr("Create a chat to start."))
                    }
                }

                Control {
                    id: composerDivider
                    objectName: "chatComposerDivider"
                    Layout.fillWidth: true
                    visible: composer.visible
                    implicitHeight: 10 * pane.uiScale
                    activeFocusOnTab: true
                    Accessible.role: Accessible.Slider
                    Accessible.name: qsTr("Message input height")
                    Keys.onUpPressed: conversationArea.resizeComposer(composer.height + 12 * pane.uiScale)
                    Keys.onDownPressed: conversationArea.resizeComposer(composer.height - 12 * pane.uiScale)

                    background: Rectangle {
                        color: resizeArea.containsMouse || resizeArea.pressed || composerDivider.activeFocus
                            ? composerDivider.palette.mid : composerDivider.palette.window
                    }

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        height: pane.uiScale
                        color: composerDivider.palette.mid
                    }

                    MouseArea {
                        id: resizeArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.SplitVCursor
                        preventStealing: true
                        property real startY
                        property real startHeight
                        onPressed: mouse => {
                            composerDivider.forceActiveFocus()
                            startY = mapToItem(conversationArea, mouse.x, mouse.y).y
                            startHeight = composer.height
                        }
                        onPositionChanged: mouse => {
                            if (pressed)
                                conversationArea.resizeComposer(startHeight + startY
                                    - mapToItem(conversationArea, mouse.x, mouse.y).y)
                        }
                    }
                }

                Frame {
                    id: composer
                    objectName: "chatComposer"
                    Layout.fillWidth: true
                    visible: pane.chat.currentChat.length > 0
                    Layout.minimumHeight: topPadding + bottomPadding + toolbar.implicitHeight
                        + Math.ceil(promptMetrics.lineSpacing) + composerContents.spacing
                        + (attachmentStrip.visible ? attachmentStrip.Layout.preferredHeight + composerContents.spacing : 0)
                        + (instructionsFields.visible ? instructionsFields.implicitHeight + composerContents.spacing : 0)
                    Layout.preferredHeight: Math.max(Layout.minimumHeight,
                        Math.min(conversationArea.maximumComposerHeight, pane.composerHeight * pane.uiScale))
                    padding: 8 * pane.uiScale

                    background: Rectangle {
                        radius: Themes.cornerRadius > 0 ? (Themes.cornerRadius + 12) * pane.uiScale : 0
                        color: composer.palette.base
                        border.color: prompt.activeFocus || instructionsEditor.activeFocus ? composer.palette.highlight : composer.palette.mid
                    }

                    ColumnLayout {
                        id: composerContents
                        anchors.fill: parent
                        spacing: 2 * pane.uiScale

                        FontMetrics {
                            id: promptMetrics
                            font: prompt.font
                        }

                        ColumnLayout {
                            id: instructionsFields
                            visible: pane.chat.workflow
                            Layout.fillWidth: true
                            spacing: 2 * pane.uiScale

                            RowLayout {
                                Layout.fillWidth: true
                                Label {
                                    Layout.fillWidth: true
                                    text: qsTr("Instructions")
                                }
                                Button {
                                    objectName: "saveWorkflowInstructions"
                                    text: qsTr("Save instructions")
                                    enabled: !pane.chat.commandPending && !pane.chat.generating &&
                                        instructionsEditor.length <= 16384 &&
                                        pane.chat.workflowInstructions !== (pane.chat.chatSettings.workflowInstructions ?? "")
                                    onClicked: pane.chat.saveWorkflowInstructions()
                                }
                            }

                            ScrollView {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 58 * pane.uiScale
                                contentWidth: availableWidth
                                clip: true

                                TextArea {
                                    id: instructionsEditor
                                    objectName: "workflowInstructions"
                                    Accessible.name: qsTr("Workflow instructions")
                                    placeholderText: qsTr("What should the assistant do with each input?")
                                    readOnly: pane.chat.commandPending
                                    text: pane.chat.workflowInstructions
                                    textFormat: TextEdit.PlainText
                                    wrapMode: TextEdit.Wrap
                                    selectByMouse: true
                                    onTextChanged: {
                                        if (activeFocus && text !== pane.chat.workflowInstructions)
                                            pane.chat.workflowInstructions = text
                                    }
                                }
                            }

                            Label {
                                visible: instructionsEditor.length > 16384
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: qsTr("Instructions can contain up to 16,384 characters.")
                            }

                            Label {
                                text: qsTr("Input")
                            }
                        }

                        ScrollView {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 0
                            contentWidth: availableWidth
                            clip: true

                            TextArea {
                                id: prompt
                                objectName: "chatPrompt"
                                enabled: pane.chat.currentChat.length > 0
                                placeholderText: pane.chat.workflow ? qsTr("Enter input data") : qsTr("Message")
                                Accessible.name: pane.chat.workflow ? qsTr("Workflow input") : qsTr("Message")
                                textFormat: TextEdit.PlainText
                                wrapMode: TextEdit.Wrap
                                text: pane.chat.draft
                                onTextChanged: {
                                    if (activeFocus && text !== pane.chat.draft)
                                        pane.chat.draft = text
                                }
                                background: null
                                selectByMouse: true
                                Keys.onPressed: event => {
                                    if ((event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter)
                                            || prompt.inputMethodComposing)
                                        return

                                    if ((event.modifiers & ~Qt.KeypadModifier) === Qt.ControlModifier) {
                                        event.accepted = true
                                        const start = prompt.selectionStart
                                        prompt.remove(start, prompt.selectionEnd)
                                        prompt.insert(start, "\n")
                                        prompt.cursorPosition = start + 1
                                    } else if (pane.enterToSend && (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier) {
                                        event.accepted = true
                                        if (!event.isAutoRepeat && !pane.chat.generating && submit.enabled)
                                            pane.chat.send()
                                    }
                                }
                            }
                        }

                        ScrollView {
                            id: attachmentStrip
                            objectName: "chatDraftAttachments"
                            visible: pane.chat.draftAttachments.length > 0
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.preferredHeight: attachmentChips.implicitHeight
                            contentWidth: attachmentChips.implicitWidth
                            contentHeight: attachmentChips.implicitHeight
                            ScrollBar.vertical.policy: ScrollBar.AlwaysOff
                            ScrollBar.horizontal.policy: ScrollBar.AsNeeded
                            clip: true

                            Row {
                                id: attachmentChips
                                spacing: 4 * pane.uiScale

                                Repeater {
                                    model: pane.chat.draftAttachments

                                    ToolButton {
                                        id: chip
                                        required property int index
                                        required property string modelData
                                        objectName: "chatRemoveDraftAttachment"
                                        text: qsTr("%1  ×").arg(modelData)
                                        width: Math.min(implicitWidth, 160 * pane.uiScale, attachmentStrip.availableWidth)
                                        enabled: !pane.chat.commandPending
                                        Accessible.name: qsTr("Remove attachment %1").arg(modelData)
                                        onClicked: pane.chat.removeAttachment(index)
                                        onActiveFocusChanged: {
                                            if (activeFocus) {
                                                const viewport = attachmentStrip.contentItem as Flickable
                                                const end = x + width - attachmentStrip.availableWidth
                                                viewport.contentX = Math.max(0, Math.min(x, Math.max(viewport.contentX, end)))
                                            }
                                        }

                                        contentItem: Label {
                                            text: chip.text
                                            textFormat: Text.PlainText
                                            elide: Text.ElideMiddle
                                            verticalAlignment: Text.AlignVCenter
                                        }

                                        RoundedToolTip {
                                            uiScale: pane.uiScale
                                            visible: chip.hovered || chip.visualFocus
                                            text: qsTr("Remove %1. The original file is used when sending and may change or disappear.")
                                                .arg(chip.modelData)
                                        }
                                    }
                                }
                            }
                        }

                        RowLayout {
                            id: toolbar
                            readonly property var usage: pane.chat.composer
                            readonly property string description: usage.known
                                ? qsTr("%1 token capacity · %2% used · %3 reserved for output · %4 usable input remaining%5")
                                    .arg(usage.capacity).arg(Math.round(usage.percent)).arg(usage.reserved).arg(usage.usable)
                                    .arg(usage.estimated ? qsTr(" · estimated") : "")
                                : qsTr("Context window occupancy unavailable · %1 reserved for output")
                                    .arg(usage.reserved ?? qsTr("Unknown"))
                            readonly property string counts: toolbar.usage.known
                                    ? (toolbar.usage.estimated ? "≈ " : "") + qsTr("%1 used · %2 free")
                                        .arg(toolbar.usage.occupied).arg(toolbar.usage.free)
                                    : toolbar.usage.hasCount
                                        ? qsTr("≈ %1 used · Free unknown").arg(toolbar.usage.occupied)
                                        : qsTr("Context unknown")
                            Layout.fillWidth: true
                            spacing: 3 * pane.uiScale
                            ComposerTools {
                                Layout.fillWidth: false
                                Layout.minimumWidth: 0
                                chat: pane.chat
                                uiScale: pane.uiScale
                                helperName: pane.assistants?.assistants.find(row =>
                                    row.key === pane.chat.chatSettings.contextHelper)?.label ?? ""
                                onConfigureHelpers: settingsDialog.open()
                                onPasteRequested: {
                                    prompt.forceActiveFocus()
                                    prompt.paste()
                                }
                            }
                            ToolButton {
                                id: overBudget
                                readonly property int policy: pane.chat.chatSettings.lockedContextPolicy ?? -1
                                readonly property bool canRetry: policy >= 2
                                visible: (toolbar.usage.overflow ?? false) || (canRetry && !!toolbar.usage.contextError)
                                enabled: !pane.chat.commandPending && !pane.chat.generating && !toolbar.usage.managingContext
                                text: "!"
                                Accessible.name: canRetry ? qsTr("Retry context maintenance") : qsTr("Open chat settings")
                                RoundedToolTip {
                                    uiScale: pane.uiScale
                                    visible: overBudget.hovered || overBudget.visualFocus
                                    text: toolbar.usage.contextError || qsTr("The draft and reserved reply exceed the model’s context window.")
                                }
                                onClicked: {
                                    if (overBudget.canRetry)
                                        pane.chat.retryContextMaintenance()
                                    else
                                        settingsDialog.open()
                                }
                            }
                            ProgressBar {
                                id: meter
                                objectName: "chatContextMeter"
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                Layout.alignment: Qt.AlignVCenter
                                Layout.preferredHeight: toolbar.height * 0.3
                                Layout.minimumHeight: 0
                                Layout.maximumHeight: toolbar.height * 0.3
                                from: 0
                                to: 100
                                value: toolbar.usage.known ? Math.min(100, toolbar.usage.percent) : 0
                                focusPolicy: Qt.TabFocus
                                hoverEnabled: true
                                Accessible.name: qsTr("Context window")
                                Accessible.description: toolbar.description + "\n" + toolbar.counts
                                RoundedToolTip {
                                    uiScale: pane.uiScale
                                    visible: meter.hovered || meter.activeFocus
                                    text: toolbar.description + "\n" + toolbar.counts
                                }
                            }
                            ToolButton {
                                id: microphone
                                objectName: "chatMicrophone"
                                Layout.alignment: Qt.AlignBottom
                                visible: pane.voice?.enabled ?? false
                                enabled: pane.voice?.available ?? false
                                display: AbstractButton.IconOnly
                                flat: true
                                icon.source: "icons/voice.svg"
                                icon.width: 20 * pane.uiScale
                                icon.height: 20 * pane.uiScale
                                icon.color: palette.buttonText
                                Accessible.name: text
                                text: qsTr("Microphone input")
                                RoundedToolTip {
                                    uiScale: pane.uiScale
                                    visible: microphone.hovered || microphone.visualFocus
                                    text: microphone.text
                                }
                                onClicked: {
                                    microphoneDialog.chatId = pane.chat.currentChat
                                    microphoneDialog.start()
                                }
                            }

                            ToolButton {
                                id: submit
                                objectName: "chatSendStop"
                                Layout.alignment: Qt.AlignBottom
                                display: AbstractButton.IconOnly
                                flat: true
                                icon.source: pane.chat.generating ? "icons/stop.svg" : "icons/send.svg"
                                icon.width: 20 * pane.uiScale
                                icon.height: 20 * pane.uiScale
                                icon.color: palette.buttonText
                                Accessible.name: text
                                text: pane.chat.generating
                                      ? (pane.chat.stopping ? qsTr("Stopping…") : qsTr("Stop"))
                                      : pane.chat.workflow ? qsTr("Run workflow") : qsTr("Send")
                                enabled: !pane.chat.commandPending && (pane.chat.generating
                                    ? !pane.chat.stopping
                                    : pane.effectiveModelAvailable && pane.chat.currentChat.length > 0
                                      && (!pane.chat.workflow || (pane.chat.workflowInstructions.trim().length > 0
                                           && instructionsEditor.length <= 16384))
                                      && (pane.chat.draft.trim().length > 0 || pane.chat.draftAttachments.length > 0))
                                RoundedToolTip {
                                    uiScale: pane.uiScale
                                    visible: submit.hovered || submit.visualFocus
                                    text: submit.text
                                }
                                onClicked: {
                                    if (pane.chat.generating)
                                        pane.chat.stop()
                                    else
                                        pane.chat.send()
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Connections {
        target: pane.chat
        function onNoteDraftReady(chatId: string, answerId: string, title: string, markdown: string, privateNote: bool) {
            Qt.callLater(() => pane.openNoteRequested(chatId, answerId, title, markdown, privateNote))
        }
    }

    MicrophoneDialog {
        id: microphoneDialog
        objectName: "chatMicrophoneDialog"
        property string chatId
        voice: pane.voice
        uiScale: pane.uiScale
        onClosed: Qt.callLater(pane.presentCurrentApproval)
        onTranscriptReady: text => {
            if (chatId !== pane.chat.currentChat)
                return
            pane.chat.draftInsert(text)
            prompt.forceActiveFocus()
            prompt.cursorPosition = prompt.length
        }
    }

    ApprovalDialog {
        id: approvalDialog
        objectName: "chatApprovalDialog"
        onClosed: Qt.callLater(pane.presentCurrentApproval)
        approvals: pane.approvals
        uiScale: pane.uiScale
        width: Math.min(pane.width, 540 * pane.uiScale)
        height: Math.min(pane.height, 680 * pane.uiScale)
        anchors.centerIn: parent
    }

    ChatSettingsDialog {
        id: settingsDialog
        onClosed: Qt.callLater(pane.presentCurrentApproval)
        chat: pane.chat
        assistants: pane.assistants
        onManageAssistants: pane.openAssistantsRequested()
        uiScale: pane.uiScale
        width: Math.min(pane.width, 520 * pane.uiScale)
        height: Math.min(pane.height, 680 * pane.uiScale)
        anchors.centerIn: parent
    }

    Menu {
        id: chatMenu
        objectName: "chatContextMenu"
        property string chatKey
        property string chatName

        MenuItem {
            objectName: "copyChatMenuItem"
            text: qsTr("Copy")
            enabled: !pane.chat.commandPending
            onTriggered: pane.chat.copyChat(chatMenu.chatKey)
        }
        MenuItem {
            text: qsTr("Settings")
            enabled: !pane.chat.commandPending
            onTriggered: pane.editChat(chatMenu.chatKey)
        }
        MenuItem {
            objectName: "deleteChatMenuItem"
            text: qsTr("Delete")
            enabled: !pane.chat.commandPending
            onTriggered: {
                deleteDialog.chatKey = chatMenu.chatKey
                deleteDialog.chatName = chatMenu.chatName
                deleteDialog.open()
            }
        }
    }

    Dialog {
        id: deleteDialog
        objectName: "deleteChatDialog"
        property string chatKey
        property string chatName
        anchors.centerIn: parent
        width: Math.min(pane.width, 360 * pane.uiScale)
        title: pane.chat.workflow ? qsTr("Delete workflow?") : qsTr("Delete chat?")
        modal: true
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: pane.chat.deleteChat(chatKey)

        contentItem: Item {
            implicitHeight: deleteDialogMessage.implicitHeight
            Label {
                id: deleteDialogMessage
                width: deleteDialog.availableWidth
                text: pane.chat.workflow ? qsTr("Delete “%1” and its run history?").arg(deleteDialog.chatName)
                    : qsTr("Delete “%1” and its messages?").arg(deleteDialog.chatName)
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
    }

    Dialog {
        id: clearHistoryDialog
        objectName: "clearWorkflowHistoryDialog"
        property string workflowId
        anchors.centerIn: parent
        width: Math.min(pane.width, 420 * pane.uiScale)
        title: qsTr("Clear workflow history?")
        modal: true
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: pane.chat.clearWorkflowHistory(workflowId)

        contentItem: Item {
            implicitHeight: clearHistoryDialogMessage.implicitHeight
            Label {
                id: clearHistoryDialogMessage
                width: clearHistoryDialog.availableWidth
                text: qsTr("Clear previous inputs and responses for this workflow?")
                wrapMode: Text.Wrap
            }
        }
    }
}
