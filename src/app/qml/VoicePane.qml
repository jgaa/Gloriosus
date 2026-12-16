pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: pane

    required property VoiceModel voice
    property TranscriptCleanupSettings cleanupSettings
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

        CheckBox {
            objectName: "voiceEnableGpu"
            text: qsTr("Enable GPU")
            enabled: pane.voice.enabled
            checked: pane.voice.gpuEnabled
            onToggled: pane.voice.gpuEnabled = checked
        }

        CheckBox {
            objectName: "voiceVerifyModelOnUse"
            text: qsTr("Verify Whisper model before each transcription")
            enabled: pane.voice.enabled
            checked: pane.voice.verifyModelOnUse
            onToggled: pane.voice.verifyModelOnUse = checked
        }

        GroupBox {
            Layout.fillWidth: true
            title: qsTr("Offline transcription experiments")
            enabled: pane.voice.enabled

            ColumnLayout {
                anchors.fill: parent

                ComboBox {
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Offline sampling strategy")
                    model: [qsTr("Greedy sampling"), qsTr("Beam search")]
                    currentIndex: pane.voice.offlineWhisper.beamSearch ? 1 : 0
                    onActivated: pane.voice.setOfflineWhisper("beamSearch", currentIndex === 1)
                }

                ComboBox {
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Offline inference backend")
                    model: [qsTr("Use Voice GPU setting"), qsTr("CPU inference"), qsTr("GPU inference")]
                    currentIndex: pane.voice.offlineWhisper.backend
                    onActivated: pane.voice.setOfflineWhisper("backend", currentIndex)
                }

                Repeater {
                    model: [
                        { key: "vocabularyHints", label: qsTr("Use configured vocabulary hints") },
                        { key: "carryInitialPrompt", label: qsTr("Carry initial prompt") },
                        { key: "decoderContext", label: qsTr("Use decoder context across audio windows") },
                        { key: "tokenTimestamps", label: qsTr("Compute token timestamps") },
                        { key: "flashAttention", label: qsTr("Use flash attention") },
                        { key: "diagnosticLogging", label: qsTr("Log internal Whisper diagnostics") }
                    ]

                    delegate: CheckBox {
                        required property var modelData
                        Layout.fillWidth: true
                        text: modelData.label
                        checked: pane.voice.offlineWhisper[modelData.key]
                        onToggled: pane.voice.setOfflineWhisper(modelData.key, checked)
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: !pane.voice.offlineWhisper.decoderContext
                    wrapMode: Text.Wrap
                    text: qsTr("Whisper needs decoder context to apply vocabulary hints.")
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Internal diagnostics can expose private speech and vocabulary in application logs.")
                }

                Button {
                    text: qsTr("Reset offline transcription settings")
                    onClicked: pane.voice.resetOfflineWhisper()
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: !!pane.cleanupSettings
            spacing: 6 * pane.uiScale

            Label {
                text: qsTr("Cleanup transcript model")
            }

            ComboBox {
                objectName: "cleanupTranscriptModel"
                Layout.fillWidth: true
                Accessible.name: qsTr("Cleanup transcript model")
                model: pane.cleanupSettings?.models ?? []
                textRole: "name"
                valueRole: "key"
                currentValue: pane.cleanupSettings?.selected ?? ""
                enabled: !(pane.cleanupSettings?.downloading ?? false) && !(pane.cleanupSettings?.registering ?? false)
                onActivated: pane.cleanupSettings.selected = String(currentValue)
                onVisibleChanged: if (visible) pane.cleanupSettings?.refreshModels()
            }

            Label {
                Layout.fillWidth: true
                text: pane.cleanupSettings?.status ?? ""
                wrapMode: Text.Wrap
            }

            Button {
                objectName: "cleanupTranscriptDownload"
                Layout.alignment: Qt.AlignLeft
                visible: pane.cleanupSettings?.presetSelected ?? false
                enabled: (pane.cleanupSettings?.downloadAvailable ?? false) ||
                         (pane.cleanupSettings?.downloading ?? false)
                text: pane.cleanupSettings?.downloading ? qsTr("Cancel download")
                    : (pane.cleanupSettings?.ready ? qsTr("Re-download") : qsTr("Download"))
                onClicked: {
                    if (pane.cleanupSettings.downloading)
                        pane.cleanupSettings.cancelDownload()
                    else
                        pane.cleanupSettings.downloadSelected()
                }
            }

            ProgressBar {
                Layout.fillWidth: true
                visible: (pane.cleanupSettings?.downloading ?? false) || (pane.cleanupSettings?.registering ?? false)
                indeterminate: (pane.cleanupSettings?.downloadProgress ?? -1) < 0 ||
                               (pane.cleanupSettings?.registering ?? false)
                value: Math.max(0, pane.cleanupSettings?.downloadProgress ?? 0)
                Accessible.name: pane.cleanupSettings?.status ?? ""
            }

            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                text: pane.cleanupSettings?.error ?? ""
                wrapMode: Text.Wrap
            }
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
