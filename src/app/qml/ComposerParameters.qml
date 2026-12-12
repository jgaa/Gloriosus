pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Popup {
    id: popup

    required property ChatModel chat
    required property real uiScale
    readonly property var available: chat.composer.parameters ?? []
    readonly property string parameterKeys: JSON.stringify(available.map(parameter => parameter.key))

    function showAt(anchor: Item): void {
        parent = anchor
        open()
    }

    width: Math.min(350 * uiScale, Math.max(150 * uiScale, (Overlay.overlay?.width ?? 350) - 16 * uiScale))
    height: Math.min(implicitHeight, Math.max(100 * uiScale, (Overlay.overlay?.height ?? 400) - 16 * uiScale))
    y: -height - 4 * uiScale
    margins: 8 * uiScale
    padding: 10 * uiScale
    focus: true

    onOpened: resetButton.forceActiveFocus()

    background: Rectangle {
        radius: Themes.cornerRadius * popup.uiScale
        color: popup.palette.window
        border.color: popup.palette.mid
    }

    contentItem: ColumnLayout {
        spacing: 6 * popup.uiScale

        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: popup.chat.composer.label ?? qsTr("Model settings")
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.bold: true
            }
            Button {
                id: resetButton
                text: qsTr("Reset all")
                enabled: !popup.chat.commandPending
                onClicked: popup.chat.setComposerParameter("", null)
            }
        }

        ScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            implicitHeight: Math.min(360 * popup.uiScale, controls.implicitHeight)
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                id: controls
                width: scroll.availableWidth
                spacing: 8 * popup.uiScale

                Label {
                    visible: parameters.count === 0
                    text: qsTr("This model does not report adjustable parameters.")
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
                Repeater {
                    id: parameters
                    model: JSON.parse(popup.parameterKeys)
                    ColumnLayout {
                        id: editor
                        required property string modelData
                        readonly property var row: popup.available.find(parameter => parameter.key === modelData) ?? ({})
                        Layout.fillWidth: true
                        visible: settingsExpanded.checked || row.slider
                        readonly property bool overridden: row.value !== null && row.value !== undefined
                        readonly property var effectiveValue: overridden ? row.value : row.inherited
                        readonly property bool booleanValue: row.schema?.type === "boolean"
                        readonly property real lower: row.schema?.minimum ?? 0
                        readonly property real upper: row.schema?.maximum ?? 1
                        readonly property real step: row.schema?.multipleOf ?? (row.schema?.type === "integer" ? 1 : 0)
                        onEffectiveValueChanged: {
                            if (!slider.pressed && !numeric.activeFocus)
                                numeric.text = effectiveValue ?? ""
                        }
                        Label {
                            Layout.fillWidth: true
                            text: editor.row.label
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            font.bold: true
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: text.length > 0
                            text: editor.row.help ?? ""
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Slider {
                                id: slider
                                visible: editor.row.slider
                                Layout.fillWidth: true
                                from: editor.lower
                                to: editor.upper
                                stepSize: editor.step > 0 ? editor.step : 0
                                value: editor.effectiveValue ?? editor.lower
                                Accessible.name: editor.row.label
                                enabled: !popup.chat.commandPending && visible
                                onMoved: {
                                    if (pressed)
                                        numeric.text = Number(value.toPrecision(8)).toString()
                                }
                                onPressedChanged: {
                                    if (!pressed && numeric.text !== "" && numeric.acceptableInput &&
                                            Number(numeric.text) !== editor.effectiveValue)
                                        popup.chat.setComposerParameter(editor.row.key, Number(numeric.text))
                                }
                                Keys.onReleased: event => {
                                    if (event.key === Qt.Key_Left || event.key === Qt.Key_Right ||
                                            event.key === Qt.Key_Up || event.key === Qt.Key_Down)
                                        popup.chat.setComposerParameter(editor.row.key, value)
                                }
                            }
                            TextField {
                                id: numeric
                                visible: !editor.booleanValue
                                Layout.fillWidth: !editor.row.slider
                                Layout.preferredWidth: 70 * popup.uiScale
                                enabled: !popup.chat.commandPending
                                text: editor.effectiveValue ?? ""
                                placeholderText: qsTr("Default")
                                Accessible.name: editor.row.label
                                validator: DoubleValidator {
                                    bottom: editor.lower
                                    top: editor.upper
                                    notation: DoubleValidator.StandardNotation
                                    locale: "C"
                                }
                                onEditingFinished: {
                                    if (text === "")
                                        popup.chat.setComposerParameter(editor.row.key, null)
                                    else if (acceptableInput && Number(text) !== editor.effectiveValue)
                                        popup.chat.setComposerParameter(editor.row.key, Number(text))
                                }
                            }
                            CheckBox {
                                visible: editor.booleanValue
                                enabled: !popup.chat.commandPending
                                checked: editor.effectiveValue ?? false
                                Accessible.name: editor.row.label
                                onToggled: popup.chat.setComposerParameter(editor.row.key, checked)
                            }
                            Button {
                                text: qsTr("Reset")
                                enabled: editor.overridden && !popup.chat.commandPending
                                Accessible.name: qsTr("Reset %1").arg(editor.row.label)
                                onClicked: popup.chat.setComposerParameter(editor.row.key, null)
                            }
                        }
                    }
                }
            }
        }

        CheckBox {
            id: settingsExpanded
            visible: popup.available.some(row => !row.slider)
            text: qsTr("Additional parameters")
        }
    }
}
