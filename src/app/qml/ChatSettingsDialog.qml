pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog

    required property ChatModel chat
    required property real uiScale

    title: qsTr("Chat settings")
    modal: true

    onAboutToShow: {
        const values = chat.chatSettings
        nameField.text = values.name ?? ""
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

    property bool saveAttempted: false

    Connections {
        target: dialog.chat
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

            Label { text: qsTr("Chat name") }
            TextField {
                id: nameField
                objectName: "chatName"
                Layout.fillWidth: true
                Accessible.name: qsTr("Chat name")
                selectByMouse: true
            }

            Label { text: qsTr("Root prompt") }
            TextArea {
                id: rootPrompt
                objectName: "chatRootPrompt"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.max(72 * dialog.uiScale, implicitHeight)
                Accessible.name: qsTr("Root prompt")
                placeholderText: qsTr("System instructions for this chat")
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                selectByMouse: true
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
                onClicked: {
                    dialog.saveAttempted = true
                    dialog.chat.saveChatSettings({
                        name: nameField.text, rootPrompt: rootPrompt.text,
                        httpTimeout: httpTimeout.text, answerTimeout: answerTimeout.text,
                        contextTokens: contextTokens.text, maxOutputTokens: outputTokens.text,
                        temperature: temperature.text, topP: topP.text, topK: topK.text
                    })
                }
            }
        }
    }
}
