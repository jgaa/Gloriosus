import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore

Dialog {
    id: dialog

    required property real uiScale
    required property url preferencesUrl
    readonly property var levels: ["off", "error", "warn", "info", "debug", "trace"]

    title: qsTr("Settings")
    modal: true
    focus: true
    standardButtons: Dialog.Close
    padding: 20 * uiScale
    onClosed: logging.sync()

    Settings {
        id: logging
        location: dialog.preferencesUrl
        category: "logging"
        property string consoleLevel: "info"
        property string fileLevel: "off"
        property string filePath: "run.log"
    }

    contentItem: ScrollView {
        id: scroll
        contentWidth: availableWidth
        implicitHeight: form.implicitHeight
        clip: true

        ColumnLayout {
            id: form
            width: scroll.availableWidth
            spacing: 8 * dialog.uiScale

            Label {
                text: qsTr("Logging preferences take effect at the next launch.")
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }

            Label { text: qsTr("Console log level") }
            ComboBox {
                model: dialog.levels
                currentIndex: !dialog.levels.includes(logging.consoleLevel)
                    ? 3 : dialog.levels.indexOf(logging.consoleLevel)
                Accessible.name: qsTr("Console log level")
                onActivated: logging.consoleLevel = currentText
            }

            Label { text: qsTr("File log level") }
            ComboBox {
                model: dialog.levels
                currentIndex: Math.max(0, dialog.levels.indexOf(logging.fileLevel))
                Accessible.name: qsTr("File log level")
                onActivated: logging.fileLevel = currentText
            }

            Label { text: qsTr("Log file path") }
            TextField {
                Layout.fillWidth: true
                text: logging.filePath
                Accessible.name: qsTr("Log file path")
                onEditingFinished: logging.filePath = text.trim() || "run.log"
            }
        }
    }
}
