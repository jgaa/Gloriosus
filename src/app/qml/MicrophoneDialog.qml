pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog

    required property VoiceModel voice
    required property real uiScale
    readonly property Item overlay: Overlay.overlay
    signal transcriptReady(string text)

    anchors.centerIn: overlay
    width: Math.min(430 * uiScale, (overlay?.width ?? 430 * uiScale) * 0.94)
    modal: true
    focus: true
    title: qsTr("Microphone input")
    closePolicy: Popup.CloseOnEscape
    padding: 12 * uiScale

    function start(): void {
        if (!voice?.available)
            return
        inputLanguage.model = voice.enabledLanguages
        inputLanguage.currentIndex = Math.max(0, inputLanguage.indexOfValue(voice.defaultLanguage))
        open()
        voice.begin()
    }

    onAboutToHide: voice?.cancel()

    Connections {
        target: dialog.voice
        enabled: dialog.visible
        function onTranscribed(text: string): void {
            dialog.close()
            dialog.transcriptReady(text)
        }
    }

    contentItem: ColumnLayout {
        spacing: 10 * dialog.uiScale

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: {
                switch (dialog.voice?.state) {
                case VoiceModel.NeedsModel:
                    return qsTr("Download %1 to use local dictation.").arg(dialog.voice.models[dialog.voice.selectedModel])
                case VoiceModel.WaitingForModel:
                    return qsTr("The microphone will start when the model is ready.")
                case VoiceModel.RequestingPermission:
                    return qsTr("Waiting for microphone permission…")
                case VoiceModel.Transcribing:
                    return dialog.voice.transcriptionStatus
                case VoiceModel.Recording:
                    return dialog.voice.atLimit ? qsTr("Five-minute recording limit reached.")
                        : (dialog.voice.paused ? qsTr("Paused") : qsTr("Recording"))
                case VoiceModel.Failed:
                    return dialog.voice.error
                }
                return ""
            }
        }

        ProgressBar {
            Layout.fillWidth: true
            visible: dialog.voice?.state === VoiceModel.Transcribing
            from: 0
            to: 100
            value: Math.max(0, dialog.voice?.transcriptionPercent ?? -1)
            indeterminate: (dialog.voice?.transcriptionPercent ?? -1) < 0
            Accessible.name: dialog.voice?.transcriptionStatus ?? ""
        }

        Loader {
            Layout.fillWidth: true
            active: dialog.voice !== null
            visible: dialog.voice?.state === VoiceModel.WaitingForModel || dialog.voice?.state === VoiceModel.NeedsModel
            sourceComponent: WhisperDownload { voice: dialog.voice }
        }

        Button {
            Layout.alignment: Qt.AlignLeft
            visible: dialog.voice?.state === VoiceModel.NeedsModel
            text: qsTr("Download model")
            onClicked: dialog.voice.downloadForDictation()
        }

        ComboBox {
            id: inputLanguage
            Layout.fillWidth: true
            visible: dialog.voice?.state === VoiceModel.Recording || dialog.voice?.state === VoiceModel.NeedsModel
                || dialog.voice?.state === VoiceModel.WaitingForModel
            textRole: "name"
            valueRole: "code"
            Accessible.name: qsTr("Input language")
        }

        Label {
            Layout.alignment: Qt.AlignHCenter
            visible: dialog.voice?.state === VoiceModel.Recording
            font.bold: true
            font.pointSize: dialog.font.pointSize * 1.4
            text: {
                const seconds = dialog.voice?.seconds ?? 0
                return String(Math.floor(seconds / 60)).padStart(2, "0") + ":" + String(seconds % 60).padStart(2, "0")
            }
            Accessible.name: qsTr("Recording time %1").arg(text)
        }

        ProgressBar {
            Layout.fillWidth: true
            visible: dialog.voice?.state === VoiceModel.Recording
            value: dialog.voice?.level ?? 0
            Accessible.name: qsTr("Microphone signal strength")
        }

        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            spacing: 8 * dialog.uiScale

            RecorderButton {
                visible: dialog.voice?.state === VoiceModel.Recording
                text: qsTr("Done")
                icon.source: "icons/check.svg"
                onClicked: dialog.voice.finish(String(inputLanguage.currentValue ?? ""))
            }
            RecorderButton {
                visible: dialog.voice?.state === VoiceModel.Recording
                enabled: !dialog.voice?.atLimit
                text: dialog.voice?.paused ? qsTr("Resume") : qsTr("Pause")
                icon.source: dialog.voice?.paused ? "icons/play.svg" : "icons/pause.svg"
                onClicked: dialog.voice.togglePause()
            }
            RecorderButton {
                text: dialog.voice?.state === VoiceModel.Failed ? qsTr("Close") : qsTr("Cancel")
                icon.source: "icons/cancel.svg"
                onClicked: dialog.close()
            }
        }
    }

    component RecorderButton: Button {
        id: action
        display: AbstractButton.IconOnly
        icon.color: palette.buttonText
        icon.width: 20 * dialog.uiScale
        icon.height: 20 * dialog.uiScale
        Accessible.name: text
        RoundedToolTip {
            uiScale: dialog.uiScale
            visible: action.hovered || action.visualFocus
            text: action.text
        }
    }
}
