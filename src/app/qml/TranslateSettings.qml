pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: page

    required property TranslateModel translator
    required property real uiScale
    implicitHeight: fields.implicitHeight

    ColumnLayout {
        id: fields
        width: parent.width
        spacing: 10 * page.uiScale

        Label {
            text: qsTr("Default translation model")
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }

        ComboBox {
            objectName: "translationDefaultModel"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            enabled: !page.translator.busy
            textRole: "label"
            valueRole: "key"
            model: [{ key: "", label: qsTr("Choose a model") }].concat(page.translator.models)
            currentIndex: Math.max(0, indexOfValue(page.translator.modelKey))
            Accessible.name: qsTr("Default translation model")
            onActivated: page.translator.modelKey = String(currentValue)
        }

        Label {
            visible: page.translator.models.length === 0
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Enable a text generation model on a private server in Models.")
        }

        Button {
            objectName: "translationChooseLanguages"
            Layout.alignment: Qt.AlignLeft
            text: qsTr("Choose languages…")
            enabled: !page.translator.busy
            onClicked: {
                languageDialog.selectedCodes = page.translator.languageCodes.slice()
                languageDialog.open()
            }
        }
    }

    Dialog {
        id: languageDialog
        objectName: "translationLanguagePicker"
        property var selectedCodes: []
        parent: page.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(440 * page.uiScale, (parent?.width ?? page.width) * 0.94)
        height: Math.min(520 * page.uiScale, (parent?.height ?? 520 * page.uiScale) * 0.94)
        padding: 8 * page.uiScale
        modal: true
        focus: true
        title: qsTr("Translation languages")
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: page.translator.setLanguageCodes(selectedCodes)

        contentItem: ListView {
            clip: true
            model: page.translator.languages
            ScrollBar.vertical: ScrollBar {}
            header: Label {
                width: ListView.view?.width ?? 0
                text: qsTr("Auto is always available for the source language. Language support varies by model.")
                wrapMode: Text.Wrap
            }
            delegate: CheckBox {
                required property var modelData
                width: ListView.view?.width ?? implicitWidth
                text: modelData.name
                checked: languageDialog.selectedCodes.includes(modelData.code)
                enabled: !checked || languageDialog.selectedCodes.length > 1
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
