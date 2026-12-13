pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

Item {
    id: footer
    implicitHeight: actionRow.implicitHeight

    required property ChatModel chat
    required property string answerId
    required property string modelLabel
    required property string modelKey
    required property bool regenerationAvailable
    required property var alternatives
    required property bool restricted
    required property bool hasText
    required property real uiScale
    signal configureTranslation()
    readonly property bool compact: width < 360 * uiScale
    readonly property bool canUseText: hasText && !restricted
    readonly property bool idle: !chat.commandPending && !chat.generating
    readonly property bool speaking: chat.speakingAnswer === answerId
    readonly property bool canTranslate: !!chat.chatSettings.translationHelper
    readonly property var otherModels: chat.models.filter(row => row.key !== modelKey)
    readonly property var originalModel: chat.models.find(row => row.key === modelKey)
    readonly property bool canRegenerate: regenerationAvailable && originalModel !== undefined
    readonly property string displayedModel: originalModel?.label ?? modelLabel
    readonly property var answerChoices: alternatives.concat([{ id: answerId, label: displayedModel }])
        .sort((a, b) => a.id.localeCompare(b.id))
    readonly property var formats: [qsTr("Plain text"), qsTr("Markdown"), qsTr("JSON")]

    function action(name: string, value: var): void {
        chat.answerAction(chat.currentChat, answerId, name, value ?? "")
    }

    function alternativeAt(delta: int): var {
        const index = answerChoices.findIndex(item => item.id === answerId)
        const offset = (index + delta + answerChoices.length) % answerChoices.length
        return answerChoices[offset]
    }


    component FooterButton: ToolButton {
        id: control

        implicitWidth: 28 * footer.uiScale
        implicitHeight: 28 * footer.uiScale
        padding: 5 * footer.uiScale
        display: AbstractButton.IconOnly
        flat: true
        icon.width: 16 * footer.uiScale
        icon.height: 16 * footer.uiScale
        icon.color: palette.buttonText
        Accessible.name: text

        RoundedToolTip {
            uiScale: footer.uiScale
            visible: control.hovered || control.visualFocus
            text: control.text
        }
    }

    RowLayout {
        id: actionRow
        anchors.fill: parent
        spacing: 2 * footer.uiScale

        FooterButton {
            id: copyButton
            objectName: "copyAnswerButton"
            text: qsTr("Copy")
            icon.source: "icons/copy.svg"
            enabled: footer.canUseText && !footer.chat.commandPending
            onClicked: copyMenu.popup(copyButton, 0, copyButton.height)
            Menu {
                id: copyMenu
                objectName: "copyAnswerMenu"
                title: qsTr("Copy answer")
                Repeater {
                    model: footer.formats
                    MenuItem {
                        required property string modelData
                        required property int index
                        text: modelData
                        onTriggered: footer.action("copy", index)
                    }
                }
            }
        }

        FooterButton {
            visible: !footer.compact
            text: footer.speaking ? qsTr("Stop reading") : qsTr("Read aloud")
            icon.source: footer.speaking ? "icons/stop.svg" : "icons/speaker.svg"
            enabled: footer.speaking || (footer.canUseText && footer.chat.speechAvailable && !footer.chat.commandPending)
            onClicked: footer.action("speech")
        }
        FooterButton {
            visible: !footer.compact
            text: qsTr("Regenerate")
            icon.source: "icons/refresh.svg"
            enabled: footer.idle && !footer.restricted && footer.canRegenerate
            onClicked: retry.open()
        }
        FooterButton {
            visible: !footer.compact
            text: qsTr("Save to note")
            icon.source: "icons/notes.svg"
            enabled: footer.canUseText && footer.idle
            onClicked: footer.action("note")
        }

        FooterButton {
            visible: footer.alternatives.length > 0
            text: qsTr("Previous answer")
            icon.source: "icons/chevron-left.svg"
            Accessible.description: footer.alternativeAt(-1)?.label ?? ""
            enabled: footer.idle
            onClicked: footer.action("alternative", footer.alternativeAt(-1)?.id)
        }
        Label {
            visible: footer.alternatives.length > 0
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.maximumWidth: footer.compact ? footer.width / 4 : Infinity
            text: footer.displayedModel
            textFormat: Text.PlainText
            elide: Text.ElideRight
        }
        FooterButton {
            visible: footer.alternatives.length > 0
            text: qsTr("Next answer")
            icon.source: "icons/chevron-right.svg"
            Accessible.description: footer.alternativeAt(1)?.label ?? ""
            enabled: footer.idle
            onClicked: footer.action("alternative", footer.alternativeAt(1)?.id)
        }

        FooterButton {
            id: moreButton
            text: qsTr("More")
            icon.source: "icons/menu.svg"
            onClicked: moreMenu.popup(moreButton, 0, height)

            Menu {
                id: moreMenu
                title: qsTr("Answer actions")

                MenuItem {
                    visible: footer.compact
                    height: visible ? implicitHeight : 0
                    text: footer.speaking ? qsTr("Stop reading") : footer.chat.speechAvailable
                        ? qsTr("Read aloud") : qsTr("Read aloud (no local speech service)")
                    enabled: footer.speaking || (footer.canUseText && footer.chat.speechAvailable && !footer.chat.commandPending)
                    onTriggered: footer.action("speech")
                }
                MenuItem {
                    visible: footer.compact
                    height: visible ? implicitHeight : 0
                    text: footer.canRegenerate ? qsTr("Regenerate…") : qsTr("Regenerate (original model or settings unavailable)")
                    enabled: footer.idle && !footer.restricted && footer.canRegenerate
                    onTriggered: retry.open()
                }
                MenuItem {
                    text: qsTr("Answer with another model…")
                    enabled: footer.idle && !footer.restricted && footer.otherModels.length > 0
                    onTriggered: modelDialog.open()
                }
                MenuItem {
                    text: footer.canTranslate ? qsTr("Translate…") : qsTr("Configure translation assistant…")
                    enabled: footer.idle && footer.canUseText
                    onTriggered: {
                        if (footer.canTranslate)
                            translateDialog.open()
                        else
                            footer.configureTranslation()
                    }
                }
                MenuItem {
                    visible: footer.compact
                    height: visible ? implicitHeight : 0
                    text: qsTr("Save to note…")
                    enabled: footer.idle && footer.canUseText
                    onTriggered: footer.action("note")
                }
                MenuItem {
                    text: qsTr("Branch")
                    enabled: footer.idle && !footer.restricted
                    onTriggered: footer.action("branch")
                }
                MenuItem {
                    text: qsTr("Save answer to file…")
                    enabled: footer.canUseText && footer.idle
                    onTriggered: formatDialog.show(false)
                }
                MenuItem {
                    text: qsTr("Export…")
                    enabled: footer.canUseText && footer.idle
                    onTriggered: formatDialog.show(true)
                }
                MenuSeparator {}
                MenuItem {
                    text: qsTr("Delete answer…")
                    enabled: footer.idle
                    onTriggered: removeDialog.open()
                }
            }
        }

        Item { Layout.fillWidth: true; Layout.minimumWidth: 0 }

        FooterButton {
            id: infoButton
            objectName: "chatAnswerInfo"
            text: qsTr("Info")
            icon.source: "icons/info.svg"
            enabled: !footer.chat.commandPending
            onClicked: {
                info.usageData = ({})
                info.open()
                footer.action("info")
            }
        }
    }

    property Popup infoPopup: Popup {
        id: info
        parent: infoButton
        property var usageData: ({})
        x: infoButton.width - width
        y: -height
        margins: 6 * footer.uiScale
        width: Math.min(390 * footer.uiScale, (Overlay.overlay?.width ?? 390) - 12 * footer.uiScale)
        padding: 8 * footer.uiScale
        focus: true
        contentItem: ColumnLayout {
            Label {
                Layout.fillWidth: true
                text: info.usageData.model ?? (footer.chat.commandPending ? qsTr("Loading…") : footer.chat.error)
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.bold: true
            }
            GridLayout {
                Layout.fillWidth: true
                visible: info.usageData.interaction !== undefined
                columns: 4
                component Cell: Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                }
                Cell { text: "" }
                Cell { text: qsTr("Input tokens") }
                Cell { text: qsTr("Output tokens") }
                Cell { text: qsTr("Cost") }
                Cell { text: qsTr("This interaction") }
                Cell { text: info.usageData.interaction?.input ?? "" }
                Cell { text: info.usageData.interaction?.output ?? "" }
                Cell { text: info.usageData.interaction?.cost ?? "" }
                Cell { text: qsTr("Conversation") }
                Cell { text: info.usageData.conversation?.input ?? "" }
                Cell { text: info.usageData.conversation?.output ?? "" }
                Cell { text: info.usageData.conversation?.cost ?? "" }
            }
        }
    }

    component AnswerDialog: Dialog {
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min((parent?.width ?? 460) - 16 * footer.uiScale, 460 * footer.uiScale)
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
    }

    property Dialog retryDialog: AnswerDialog {
        id: retry
        title: qsTr("Regenerate answer?")
        contentItem: Label {
            wrapMode: Text.Wrap
            text: qsTr("The current answer remains as an alternative. An earlier turn starts a branch. Tools are disabled for the new answer.")
        }
        onAccepted: footer.action("regenerate")
    }

    property Dialog anotherModelDialog: AnswerDialog {
        id: modelDialog
        title: qsTr("Answer with another model")
        contentItem: ColumnLayout {
            ComboBox {
                id: modelPicker
                Layout.fillWidth: true
                Accessible.name: qsTr("Provider and model")
                model: footer.otherModels
                textRole: "label"
                valueRole: "key"
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("The selected provider receives the prompt and earlier context. An earlier turn starts a branch. Tools are disabled for the new answer.")
            }
        }
        onAccepted: {
            if (modelPicker.currentIndex >= 0)
                footer.action("model", modelPicker.currentValue)
        }
    }

    property Dialog targetLanguageDialog: AnswerDialog {
        id: translateDialog
        title: qsTr("Translate answer")
        contentItem: TextField {
            id: language
            placeholderText: qsTr("Target language")
            Accessible.name: placeholderText
            maximumLength: 64
            selectByMouse: true
        }
        onOpened: language.forceActiveFocus()
        onAccepted: footer.action("translation", language.text)
    }

    property Dialog translationPopup: AnswerDialog {
        id: translation
        title: qsTr("Translation")
        standardButtons: Dialog.Close
        height: Math.min(400 * footer.uiScale, (parent?.height ?? 400) - 16 * footer.uiScale)
        contentItem: ScrollView {
            contentWidth: availableWidth
            clip: true
            TextArea {
                id: translated
                readOnly: true
                selectByMouse: true
                wrapMode: TextEdit.Wrap
                textFormat: TextEdit.PlainText
                Accessible.name: qsTr("Translated answer")
            }
        }
    }

    property Dialog deleteAnswerDialog: AnswerDialog {
        id: removeDialog
        title: qsTr("Delete this answer?")
        standardButtons: Dialog.Yes | Dialog.Cancel
        contentItem: Label {
            wrapMode: Text.Wrap
            text: qsTr("The answer and its tool exchanges will be removed. The prompt, unrelated turns, independent notes, branches, and exported copies will remain. Content already sent to a provider cannot be retracted.")
        }
        onAccepted: footer.action("delete")
    }

    property Dialog exportFormatDialog: AnswerDialog {
        id: formatDialog
        property bool chooseScope: false
        title: chooseScope ? qsTr("Export") : qsTr("Save answer")
        function show(selectScope: bool): void {
            chooseScope = selectScope
            scopePicker.currentIndex = 0
            open()
        }
        contentItem: ColumnLayout {
            ComboBox {
                id: formatPicker
                Layout.fillWidth: true
                Accessible.name: qsTr("Format")
                model: footer.formats
                currentIndex: 1
            }
            ComboBox {
                id: scopePicker
                visible: formatDialog.chooseScope
                Layout.fillWidth: true
                Accessible.name: qsTr("Scope")
                model: [qsTr("This answer"), qsTr("Thread through this answer")]
            }
        }
        onAccepted: {
            fileDialog.chatId = footer.chat.currentChat
            fileDialog.replyId = footer.answerId
            fileDialog.format = formatPicker.currentIndex
            fileDialog.thread = chooseScope && scopePicker.currentIndex === 1
            fileDialog.open()
        }
    }

    FileDialog {
        id: fileDialog
        property string chatId
        property string replyId
        property int format
        property bool thread
        title: qsTr("Save to local file")
        fileMode: FileDialog.SaveFile
        defaultSuffix: ["txt", "md", "json"][format]
        onAccepted: footer.chat.exportAnswerFile(chatId, replyId, selectedFile, format, thread)
    }

    Connections {
        target: footer.chat
        function onAnswerInfoReady(chatId: string, answer: string, data: var) {
            if (answer === footer.answerId && chatId === footer.chat.currentChat && info.visible)
                info.usageData = data
        }
        function onTranslationReady(chatId: string, answer: string, text: string) {
            if (answer === footer.answerId && chatId === footer.chat.currentChat) {
                translated.text = text
                translation.open()
            }
        }
    }
}
