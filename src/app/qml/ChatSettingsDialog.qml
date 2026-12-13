pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog

    required property ChatModel chat
    property AssistantModel assistants
    signal manageAssistants
    required property real uiScale

    title: chat.workflow ? qsTr("Workflow settings") : qsTr("Chat settings")
    modal: true

    onAboutToShow: {
        const values = chat.chatSettings
        nameField.text = values.name ?? ""
        assistantPicker.currentValue = values.assistant ?? ""
        contextPicker.currentValue = values.contextHelper ?? ""
        translationPicker.currentValue = values.translationHelper ?? ""
        promptMode.currentIndex = values.promptMode ?? 0
        rootPrompt.text = values.rootPrompt ?? ""
        httpTimeout.text = values.httpTimeout ?? ""
        answerTimeout.text = values.answerTimeout ?? ""
        contextTokens.text = values.contextTokens ?? ""
        outputTokens.text = values.maxOutputTokens ?? ""
        temperature.text = values.temperature ?? ""
        topP.text = values.topP ?? ""
        topK.text = values.topK ?? ""
        saveAttempted = false
    }

    onClosed: previewDialog.close()

    property bool saveAttempted: false

    RootPromptPreviewDialog {
        id: previewDialog
        objectName: "chatRootPromptPreview"
        uiScale: dialog.uiScale
    }

    Connections {
        target: dialog.chat
        function onPromptPreviewReady(mode: int, text: string, result: var) {
            if (dialog.opened && mode === promptMode.currentIndex && text === rootPrompt.text &&
                    result.assistant === String(assistantPicker.currentValue ?? "")) {
                previewDialog.showPreview(result)
            }
        }
        function onChatSettingsSaved() { dialog.close() }
        function onCurrentChatChanged() { dialog.close() }
    }

    component OverrideField: TextField {
        Layout.fillWidth: true
        placeholderText: qsTr("Inherit")
        selectByMouse: true
    }

    contentItem: ScrollView {
        id: scroll
        contentWidth: availableWidth
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        clip: true

        ColumnLayout {
            width: scroll.availableWidth
            spacing: 6 * dialog.uiScale

            Label { text: dialog.chat.workflow ? qsTr("Workflow name") : qsTr("Chat name") }
            TextField {
                id: nameField
                objectName: "chatName"
                Layout.fillWidth: true
                Accessible.name: dialog.chat.workflow ? qsTr("Workflow name") : qsTr("Chat name")
                selectByMouse: true
            }

            Label {
                visible: !!dialog.assistants
                text: qsTr("Assistant")
            }
            ComboBox {
                id: assistantPicker
                objectName: "chatSettingsAssistant"
                visible: !!dialog.assistants
                Layout.fillWidth: true
                model: dialog.assistants?.assistants ?? []
                textRole: "label"
                valueRole: "key"
                Accessible.name: qsTr("Assistant")
                enabled: !dialog.chat.commandPending && !dialog.chat.generating
            }
            Label {
                visible: !!dialog.assistants
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: {
                    const assistant = dialog.assistants?.assistants.find(row => row.key === assistantPicker.currentValue)
                    const personality = dialog.assistants?.personalities.find(row => row.key === assistant?.personality)
                    return qsTr("Personality: %1. Changes apply to the next turn.").arg(personality?.name ?? "")
                }
            }
            Button {
                visible: !!dialog.assistants
                objectName: "manageChatAssistants"
                text: qsTr("Manage assistants")
                onClicked: {
                    dialog.close()
                    dialog.manageAssistants()
                }
            }

            Label {
                visible: !!dialog.assistants && !dialog.chat.workflow
                text: qsTr("Context management assistant")
            }
            ComboBox {
                id: contextPicker
                visible: !!dialog.assistants && !dialog.chat.workflow
                Layout.fillWidth: true
                model: [{key: "", label: qsTr("None")}].concat(dialog.assistants?.assistants ?? [])
                textRole: "label"
                valueRole: "key"
                Accessible.name: qsTr("Context management assistant")
            }
            Label {
                visible: !!dialog.assistants
                text: qsTr("Translation assistant")
            }
            ComboBox {
                id: translationPicker
                visible: !!dialog.assistants
                Layout.fillWidth: true
                model: [{key: "", label: qsTr("None")}].concat(dialog.assistants?.assistants ?? [])
                textRole: "label"
                valueRole: "key"
                Accessible.name: qsTr("Translation assistant")
            }
            Label {
                visible: !!dialog.assistants
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Helpers need a preferred model on the same provider as the conversation.")
            }

            Label {
                visible: !dialog.chat.workflow
                text: qsTr("Root prompt")
            }
            ComboBox {
                id: promptMode
                objectName: "chatPromptMode"
                visible: !dialog.chat.workflow
                Layout.fillWidth: true
                Accessible.name: qsTr("Root prompt mode")
                model: [qsTr("Inherit"), qsTr("Extend"), qsTr("Replace")]
            }

            Label {
                Layout.fillWidth: true
                visible: !dialog.chat.workflow
                text: qsTr("Replace discards the inherited assistant and personality instructions.")
                wrapMode: Text.Wrap
            }

            TextArea {
                id: rootPrompt
                objectName: "chatRootPrompt"
                visible: !dialog.chat.workflow && promptMode.currentIndex !== 0
                Layout.fillWidth: true
                Layout.preferredHeight: Math.max(72 * dialog.uiScale, implicitHeight)
                Accessible.name: qsTr("Root prompt")
                placeholderText: qsTr("System instructions for this chat")
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                selectByMouse: true
            }

            Button {
                objectName: "previewChatPrompt"
                text: qsTr("Preview root prompt")
                enabled: !dialog.chat.commandPending
                onClicked: {
                    dialog.saveAttempted = true
                    dialog.chat.previewPrompt(promptMode.currentIndex, rootPrompt.text, String(assistantPicker.currentValue ?? ""))
                }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("HTTP inactivity timeout (seconds)")
                wrapMode: Text.Wrap
            }
            OverrideField {
                id: httpTimeout
                Accessible.name: qsTr("HTTP inactivity timeout")
                validator: IntValidator { bottom: 1; top: 3600 }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Overall answer timeout (seconds, 0 for no limit)")
                wrapMode: Text.Wrap
            }
            OverrideField {
                id: answerTimeout
                Accessible.name: qsTr("Overall answer timeout")
                validator: IntValidator { bottom: 0; top: 3600 }
            }

            Label {
                Layout.fillWidth: true
                text: qsTr("Context budget (estimated tokens)")
                wrapMode: Text.Wrap
            }
            OverrideField {
                id: contextTokens
                Accessible.name: qsTr("Context budget")
                validator: IntValidator { bottom: 1; top: 1000000 }
            }

            Label { text: qsTr("Maximum output tokens") }
            OverrideField {
                id: outputTokens
                Accessible.name: qsTr("Maximum output tokens")
                validator: IntValidator { bottom: 1; top: 1000000 }
            }

            Label { text: qsTr("Temperature") }
            OverrideField {
                id: temperature
                Accessible.name: qsTr("Temperature")
                validator: DoubleValidator { bottom: 0; top: 100; locale: "C"; notation: DoubleValidator.StandardNotation }
            }

            Label { text: qsTr("Top P") }
            OverrideField {
                id: topP
                Accessible.name: qsTr("Top P")
                validator: DoubleValidator { bottom: 0; top: 1; locale: "C"; notation: DoubleValidator.StandardNotation }
            }

            Label { text: qsTr("Top K") }
            OverrideField {
                id: topK
                Accessible.name: qsTr("Top K")
                validator: IntValidator { bottom: 0; top: 1000000 }
            }
        }
    }

    footer: ColumnLayout {
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 8 * dialog.uiScale
            Layout.rightMargin: 8 * dialog.uiScale
            visible: dialog.saveAttempted && dialog.chat.error.length > 0
            text: dialog.chat.error
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            Accessible.role: Accessible.AlertMessage
        }

        DialogButtonBox {
            Layout.fillWidth: true
            standardButtons: Dialog.Cancel
            onRejected: dialog.close()

            Button {
                objectName: "saveChatSettings"
                text: qsTr("Save")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                enabled: !dialog.chat.commandPending && !dialog.chat.generating && nameField.text.trim().length > 0
                    && (!dialog.assistants || assistantPicker.currentIndex >= 0)
                onClicked: {
                    dialog.saveAttempted = true
                    const values = {
                        name: nameField.text, rootPrompt: rootPrompt.text, promptMode: promptMode.currentIndex,
                        httpTimeout: httpTimeout.text, answerTimeout: answerTimeout.text,
                        contextTokens: contextTokens.text, maxOutputTokens: outputTokens.text,
                        temperature: temperature.text, topP: topP.text, topK: topK.text
                    }
                    if (dialog.assistants) {
                        values.assistant = String(assistantPicker.currentValue)
                        values.contextHelper = String(contextPicker.currentValue ?? "")
                        values.translationHelper = String(translationPicker.currentValue ?? "")
                    }
                    dialog.chat.saveChatSettings(values)
                }
            }
        }
    }
}
