pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property ChatModel chat
    required property real uiScale
    signal openModelsRequested

    padding: 12 * uiScale

    Component.onCompleted: chat.newChat()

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

    ColumnLayout {
        anchors.fill: parent
        spacing: 8 * pane.uiScale

        RowLayout {
            Layout.fillWidth: true
            spacing: 6 * pane.uiScale

            ComboBox {
                id: chats
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                model: pane.chat.chats
                textRole: "label"
                valueRole: "key"
                currentValue: pane.chat.currentChat
                displayText: currentIndex < 0 ? qsTr("No open chat") : currentText
                Accessible.name: qsTr("Open chats")
                onActivated: index => pane.chat.selectChat(String(valueAt(index)))
            }

            Button {
                text: qsTr("New chat")
                enabled: !pane.chat.commandPending
                onClicked: pane.chat.newChat()
            }

            ToolButton {
                id: settingsButton
                objectName: "chatSettingsButton"
                icon.source: "icons/settings.svg"
                icon.color: palette.buttonText
                icon.width: 17 * pane.uiScale
                icon.height: 17 * pane.uiScale
                Accessible.name: qsTr("Chat settings")
                enabled: pane.chat.currentChat.length > 0 && pane.chat.chatSettings.name !== undefined
                         && !pane.chat.generating && !pane.chat.commandPending
                onClicked: settingsDialog.open()

                RoundedToolTip {
                    uiScale: pane.uiScale
                    visible: settingsButton.hovered
                    text: settingsButton.Accessible.name
                }
            }

            ToolButton {
                id: closeButton
                text: "×"
                Accessible.name: qsTr("Close chat")
                enabled: pane.chat.currentChat.length > 0 && !pane.chat.generating && !pane.chat.commandPending
                onClicked: closeChat.open()
                RoundedToolTip {
                    uiScale: pane.uiScale
                    visible: closeButton.hovered
                    text: closeButton.Accessible.name
                }
            }
        }

        ComboBox {
            id: models
            objectName: "chatModelPicker"
            visible: count > 0
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            model: pane.chat.models
            textRole: "label"
            valueRole: "key"
            currentValue: pane.chat.currentModel
            enabled: count > 0 && pane.chat.currentChat.length > 0 && !pane.chat.generating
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
            visible: models.count === 0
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

        Frame {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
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
                visible: transcript.count === 0 && models.count > 0
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: chats.currentIndex >= 0 ? qsTr("Send a message to start the chat.") : qsTr("Open a new chat to start.")
            }
        }

        Label {
            Layout.fillWidth: true
            visible: pane.chat.error.length > 0
            text: pane.chat.error
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8 * pane.uiScale

            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(115 * pane.uiScale,
                    Math.max(48 * pane.uiScale, prompt.implicitHeight))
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
                        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                                && (event.modifiers & Qt.ControlModifier)) {
                            event.accepted = true
                            if (!pane.chat.generating && submit.enabled)
                                pane.chat.send()
                        }
                    }
                }
            }

            Button {
                id: submit
                objectName: "chatSendStop"
                Layout.alignment: Qt.AlignBottom
                text: pane.chat.generating
                      ? (pane.chat.stopping ? qsTr("Stopping…") : qsTr("Stop"))
                      : qsTr("Send")
                enabled: !pane.chat.commandPending && (pane.chat.generating
                    ? !pane.chat.stopping
                    : models.currentIndex >= 0 && pane.chat.currentChat.length > 0
                      && pane.chat.draft.trim().length > 0)
                onClicked: {
                    if (pane.chat.generating)
                        pane.chat.stop()
                    else
                        pane.chat.send()
                }
            }
        }
    }

    ChatSettingsDialog {
        id: settingsDialog
        chat: pane.chat
        uiScale: pane.uiScale
        width: Math.min(pane.width, 520 * pane.uiScale)
        height: Math.min(pane.height, 680 * pane.uiScale)
        anchors.centerIn: parent
    }

    Dialog {
        id: closeChat
        anchors.centerIn: parent
        width: Math.min(pane.width, 360 * pane.uiScale)
        title: qsTr("Close chat?")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: pane.chat.closeChat()

        Label {
            width: parent.width
            text: qsTr("This chat and its messages will be discarded.")
            wrapMode: Text.Wrap
        }
    }
}
