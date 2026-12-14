pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: status

    required property VoiceModel voice

    visible: voice.downloading || voice.downloadError.length > 0

    ProgressBar {
        Layout.fillWidth: true
        visible: status.voice.downloading
        value: Math.max(0, status.voice.downloadProgress)
        indeterminate: status.voice.downloadProgress < 0
        Accessible.name: qsTr("Whisper model download progress")
    }

    Label {
        Layout.fillWidth: true
        visible: status.voice.downloading
        wrapMode: Text.Wrap
        text: status.voice.downloadProgress < 0 ? qsTr("Verifying model…")
            : qsTr("Downloading… %1%").arg(Math.floor(status.voice.downloadProgress * 100))
    }

    Label {
        Layout.fillWidth: true
        visible: text.length > 0
        wrapMode: Text.Wrap
        text: status.voice.downloadError
    }
}
