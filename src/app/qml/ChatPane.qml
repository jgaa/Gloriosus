pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property ChatModel chat
    property ApprovalModel approvals
    readonly property var approvalChatKeys: approvals ? approvals.requests.map(request => request.chat) : []
    required property real uiScale
    property real sidebarWidth: 250
    property real composerHeight: 90
    property bool enterToSend: true
    property string pendingSettings: ""
    signal sidebarWidthAdjusted(real width)
    signal openModelsRequested

    padding: 12 * uiScale

    function openApprovals(key: string): void {
        pendingSettings = ""
        chat.selectChat(key)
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

        Layout.fillWidth: true
        textFormat: markdown ? TextEdit.RichText : TextEdit.PlainText
        wrapMode: TextEdit.Wrap
        readOnly: true
        selectByMouse: true
        selectByKeyboard: true
        activeFocusOnTab: true

        // Streaming updates must not discard text the user is selecting to copy.
        Binding on text {
            when: view.selectionStart === view.selectionEnd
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
                    description: qsTr("New chat (saved to this profile)")
                    onClicked: pane.chat.newChat(false)
                }

                NewChatButton {
                    objectName: "newPrivateChatButton"
                    icon.source: "icons/private-chat.svg"
                    description: qsTr("New private chat (history kept in memory)")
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
                settingsLabel: qsTr("Chat settings")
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

                    ComboBox {
                        id: models
                        objectName: "chatModelPicker"
                        visible: count > 0 && pane.chat.currentChat.length > 0
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        model: pane.chat.models
                        textRole: "label"
                        valueRole: "key"
                        currentValue: pane.chat.currentModel
                        enabled: count > 0 && pane.chat.currentChat.length > 0 && !pane.chat.generating && !pane.chat.commandPending
                        displayText: {
                            if (currentIndex >= 0)
                                return currentText
                            if (pane.chat.currentModel.length > 0)
                                return qsTr("Selected model unavailable")
                            return qsTr("Select a model")
                        }
                        Accessible.name: qsTr("Chat model")
                        onActivated: index => pane.chat.selectModel(String(valueAt(index)))
                    }

                    ColumnLayout {
                        visible: models.count === 0 && pane.chat.currentChat.length > 0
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
                    + (composer.visible ? minimumPaneHeight + composerDivider.implicitHeight : 0)
                spacing: 0

                readonly property real minimumPaneHeight: 60
                readonly property real maximumComposerHeight: Math.max(minimumPaneHeight,
                    height - replyFrame.Layout.minimumHeight - composerDivider.implicitHeight)

                function resizeComposer(height: real): void {
                    pane.composerHeight = Math.max(minimumPaneHeight,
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
                            function onCurrentChatChanged() { transcript.followLatest = true }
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
                        text: pane.chat.currentChat.length > 0 ? qsTr("Send a message to start the chat.") : qsTr("Create a chat to start.")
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

                RowLayout {
                    id: composer
                    objectName: "chatComposer"
                    Layout.fillWidth: true
                    visible: pane.chat.currentChat.length > 0
                    Layout.fillHeight: false
                    Layout.minimumHeight: conversationArea.minimumPaneHeight
                    Layout.preferredHeight: Math.max(conversationArea.minimumPaneHeight,
                        Math.min(conversationArea.maximumComposerHeight, pane.composerHeight * pane.uiScale))
                    spacing: 8 * pane.uiScale

                    ScrollView {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        contentWidth: availableWidth
                        clip: true

                        TextArea {
                            id: prompt
                            objectName: "chatPrompt"
                            enabled: pane.chat.currentChat.length > 0
                            placeholderText: qsTr("Message")
                            Accessible.name: qsTr("Message")
                            textFormat: TextEdit.PlainText
                            wrapMode: TextEdit.Wrap
                            text: pane.chat.draft
                            onTextChanged: {
                                if (activeFocus && text !== pane.chat.draft)
                                    pane.chat.draft = text
                            }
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

                    Button {
                        id: submit
                        objectName: "chatSendStop"
                        Layout.alignment: Qt.AlignBottom
                        display: AbstractButton.IconOnly
                        icon.source: pane.chat.generating ? "icons/stop.svg" : "icons/send.svg"
                        icon.width: 20 * pane.uiScale
                        icon.height: 20 * pane.uiScale
                        icon.color: palette.buttonText
                        Accessible.name: text
                        text: pane.chat.generating
                              ? (pane.chat.stopping ? qsTr("Stopping…") : qsTr("Stop"))
                              : qsTr("Send")
                        enabled: !pane.chat.commandPending && (pane.chat.generating
                            ? !pane.chat.stopping
                            : models.currentIndex >= 0 && pane.chat.currentChat.length > 0
                              && pane.chat.draft.trim().length > 0)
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

    ApprovalDialog {
        id: approvalDialog
        objectName: "chatApprovalDialog"
        approvals: pane.approvals
        uiScale: pane.uiScale
        width: Math.min(pane.width, 540 * pane.uiScale)
        height: Math.min(pane.height, 680 * pane.uiScale)
        anchors.centerIn: parent
    }

    ChatSettingsDialog {
        id: settingsDialog
        chat: pane.chat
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
        title: qsTr("Delete chat?")
        modal: true
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: pane.chat.deleteChat(chatKey)

        Label {
            width: parent.width
            text: qsTr("Delete “%1” and its messages?").arg(deleteDialog.chatName)
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }
}
