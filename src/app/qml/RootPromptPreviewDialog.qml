pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog

    required property real uiScale
    readonly property Item overlay: Overlay.overlay
    property string expandedPrompt: ""
    property string effectiveTemplate: ""
    property list<string> contextLines: []
    property list<string> warnings: []

    function showPreview(result: var): void {
        expandedPrompt = result.text
        effectiveTemplate = result.template
        contextLines = result.context
        warnings = result.warnings
        tabs.setCurrentIndex(0)
        open()
    }

    anchors.centerIn: overlay
    width: Math.min(680 * uiScale, Math.max(0, (overlay?.width ?? 0) - 24 * uiScale))
    height: Math.min(500 * uiScale, Math.max(0, (overlay?.height ?? 0) - 24 * uiScale))
    padding: 12 * uiScale
    title: qsTr("Root prompt preview")
    modal: true
    focus: true
    standardButtons: Dialog.Close

    component PromptText: ScrollView {
        id: prompt
        required property string promptText
        required property string promptLabel
        property alias textObjectName: field.objectName

        Layout.fillWidth: true
        Layout.fillHeight: true
        contentWidth: availableWidth
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        clip: true

        TextArea {
            id: field
            text: prompt.promptText
            placeholderText: qsTr("No root prompt.")
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.Wrap
            textFormat: TextEdit.PlainText
            Accessible.name: prompt.promptLabel
        }
    }

    component DetailText: Label {
        Layout.fillWidth: true
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
    }

    contentItem: ColumnLayout {
        spacing: 8 * dialog.uiScale

        TabBar {
            id: tabs
            objectName: "rootPromptPreviewTabs"
            Layout.fillWidth: true

            TabButton {
                objectName: "expandedPromptTab"
                text: qsTr("Expanded")
                Accessible.name: qsTr("Expanded prompt")
            }
            TabButton {
                objectName: "promptTemplateTab"
                text: qsTr("Template")
                Accessible.name: qsTr("Effective template")
            }
            TabButton {
                objectName: "promptDetailsTab"
                text: dialog.warnings.length > 0 ? qsTr("Details (%1)").arg(dialog.warnings.length) : qsTr("Details")
                Accessible.name: qsTr("Preview details")
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabs.currentIndex

            ColumnLayout {
                spacing: 8 * dialog.uiScale

                DetailText { text: qsTr("Root prompt after macro expansion.") }
                PromptText {
                    textObjectName: "expandedPromptText"
                    promptLabel: qsTr("Expanded prompt")
                    promptText: dialog.expandedPrompt
                }
            }

            ColumnLayout {
                spacing: 8 * dialog.uiScale

                DetailText { text: qsTr("Combined instructions before macro expansion.") }
                PromptText {
                    textObjectName: "promptTemplateText"
                    promptLabel: qsTr("Effective template")
                    promptText: dialog.effectiveTemplate
                }
            }

            ScrollView {
                id: details
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                clip: true

                ColumnLayout {
                    width: details.availableWidth
                    spacing: 8 * dialog.uiScale

                    DetailText {
                        visible: dialog.warnings.length > 0
                        text: qsTr("Warnings")
                        font.bold: true
                    }

                    Repeater {
                        model: dialog.warnings
                        DetailText {
                            required property string modelData
                            objectName: "promptPreviewWarning"
                            text: modelData
                        }
                    }

                    DetailText {
                        visible: dialog.contextLines.length > 0
                        Layout.topMargin: dialog.warnings.length > 0 ? 8 * dialog.uiScale : 0
                        text: qsTr("Preview context")
                        font.bold: true
                    }

                    Repeater {
                        model: dialog.contextLines
                        DetailText {
                            required property string modelData
                            objectName: "promptPreviewContext"
                            text: modelData
                        }
                    }

                    DetailText {
                        visible: dialog.warnings.length === 0 && dialog.contextLines.length === 0
                        text: qsTr("No context or warnings.")
                    }
                }
            }
        }
    }
}
