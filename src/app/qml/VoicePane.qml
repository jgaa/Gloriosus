pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: pane

    required property VoiceModel voice
    required property real uiScale

    implicitHeight: fields.implicitHeight

    ColumnLayout {
        id: fields
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 10 * pane.uiScale

        Switch {
            objectName: "voiceEnabled"
            text: qsTr("Enable transcription")
            checked: pane.voice.enabled
            onToggled: pane.voice.enabled = checked
        }

        Label {
            text: qsTr("Microphone")
        }

        ComboBox {
            id: microphone
            objectName: "voiceDevice"
            Layout.fillWidth: true
            enabled: pane.voice.enabled
            textRole: "name"
            valueRole: "id"
            model: pane.voice.devices
            currentIndex: Math.max(0, indexOfValue(pane.voice.inputDevice))
            onActivated: pane.voice.inputDevice = String(currentValue)
            Accessible.name: qsTr("Microphone")
        }

        Label {
            text: qsTr("Whisper model")
        }

        ComboBox {
            objectName: "whisperModel"
            Layout.fillWidth: true
            enabled: pane.voice.enabled && pane.voice.available && !pane.voice.downloading
            model: pane.voice.models
            currentIndex: pane.voice.selectedModel
            onActivated: pane.voice.selectedModel = currentIndex
            Accessible.name: qsTr("Whisper model")
        }

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: pane.voice.modelInstalled ? qsTr("Downloaded") : qsTr("A model download is required for local transcription.")
        }

        Button {
            objectName: "whisperDownload"
            Layout.alignment: Qt.AlignLeft
            enabled: pane.voice.enabled
            text: pane.voice.downloading ? qsTr("Cancel download")
                : (pane.voice.modelInstalled ? qsTr("Verify or repair model") : qsTr("Download model"))
            onClicked: {
                if (pane.voice.downloading)
                    pane.voice.cancelDownload()
                else
                    pane.voice.downloadModel()
            }
        }

        WhisperDownload {
            Layout.fillWidth: true
            voice: pane.voice
        }

        Label {
            text: qsTr("Default input language")
        }

        ComboBox {
            Layout.fillWidth: true
            enabled: pane.voice.enabled
            textRole: "name"
            valueRole: "code"
            model: pane.voice.enabledLanguages
            currentIndex: Math.max(0, indexOfValue(pane.voice.defaultLanguage))
            onActivated: pane.voice.defaultLanguage = String(currentValue)
            Accessible.name: qsTr("Default input language")
        }

        Button {
            Layout.alignment: Qt.AlignLeft
            enabled: pane.voice.enabled
            objectName: "voiceChooseLanguages"
            text: qsTr("Choose languages…")
            onClicked: {
                languageDialog.selectedCodes = pane.voice.languageCodes.slice()
                languageDialog.open()
            }
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Known words and phrases")
            wrapMode: Text.Wrap
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Enter one name, word, or phrase per line to help Whisper recognize it.")
            wrapMode: Text.Wrap
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 128 * pane.uiScale
            contentWidth: availableWidth
            clip: true

            TextArea {
                id: phrases
                objectName: "voiceKnownPhrases"
                Accessible.name: qsTr("Known words and phrases")
                enabled: pane.voice.enabled
                text: pane.voice.knownPhrases
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                onTextChanged: {
                    if (activeFocus && text.length <= 4096 && text !== pane.voice.knownPhrases)
                        pane.voice.knownPhrases = text
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: phrases.length > 4096
            text: qsTr("Changes longer than 4,096 characters are not saved.")
            wrapMode: Text.Wrap
        }
    }

    Dialog {
        id: languageDialog
        objectName: "voiceLanguagePicker"
        property var selectedCodes: []
        parent: pane.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(440 * pane.uiScale, (parent?.width ?? pane.width) * 0.94)
        height: Math.min(520 * pane.uiScale, (parent?.height ?? 520 * pane.uiScale) * 0.94)
        padding: 8 * pane.uiScale
        modal: true
        focus: true
        title: qsTr("Whisper languages")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: pane.voice.setLanguageCodes(selectedCodes)

        contentItem: ListView {
            clip: true
            model: pane.voice.languages
            ScrollBar.vertical: ScrollBar {}
            header: Label {
                width: ListView.view?.width ?? 0
                text: qsTr("Auto-detect is always available.")
                wrapMode: Text.Wrap
            }
            delegate: CheckBox {
                required property var modelData
                width: ListView.view?.width ?? implicitWidth
                text: modelData.name
                checked: languageDialog.selectedCodes.includes(modelData.code)
                onToggled: {
                    if (checked)
                        languageDialog.selectedCodes = languageDialog.selectedCodes.concat([modelData.code])
                    else
                        languageDialog.selectedCodes = languageDialog.selectedCodes.filter(code => code !== modelData.code)
                }
            }
        }
    }
}
