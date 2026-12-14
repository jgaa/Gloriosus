pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: fields

    required property real uiScale
    required property bool existing

    property var inherited: ({})
    property var featureChoices: [0, 0, 0, 0]
    property var inputs: []
    property var outputs: []
    property bool resetLegacy: false
    readonly property var modalityNames: [qsTr("Text"), qsTr("Image"), qsTr("Audio"), qsTr("Video"),
                                          qsTr("Document"), qsTr("Vector")]

    function reset(values: var) {
        inherited = values
        resetLegacy = false
        nativeId.text = values.nativeId ?? ""
        nameField.text = values.name ?? ""
        groupField.text = values.group ?? ""
        description.text = values.description ?? ""
        context.text = values.context ?? ""
        budget.text = values.budget ?? ""
        inputLimit.text = values.inputLimit ?? ""
        outputLimit.text = values.outputLimit ?? ""
        active.checked = values.enabled ?? true
        advanced.checked = false
        inputOverride.checked = values.inputOverride ?? false
        outputOverride.checked = values.outputOverride ?? false
        inputs = values.inputModalities ?? []
        outputs = values.outputModalities ?? []
        featureChoices = values.featureOverrides ?? [0, 0, 0, 0]
        defaults.reset(values)
    }

    function restoreInherited() {
        const values = {
            nativeId: nativeId.text,
            enabled: active.checked,
            inheritedName: inherited.inheritedName,
            inheritedGroup: inherited.inheritedGroup,
            inheritedDescription: inherited.inheritedDescription,
            inheritedContext: inherited.inheritedContext,
            trainingContext: inherited.trainingContext,
            discoveredUnloaded: inherited.discoveredUnloaded,
            inheritedInputLimit: inherited.inheritedInputLimit,
            inheritedOutputLimit: inherited.inheritedOutputLimit,
            inheritedTemperature: inherited.inheritedTemperature,
            inheritedTopP: inherited.inheritedTopP,
            inheritedOutputDefault: inherited.inheritedOutputDefault,
            inheritedFeatures: inherited.inheritedFeatures,
            inheritedInput: inherited.inheritedInput,
            inheritedOutput: inherited.inheritedOutput,
            inputModalities: inherited.inheritedInput ?? [],
            outputModalities: inherited.inheritedOutput ?? []
        }
        reset(values)
        advanced.checked = true
        resetLegacy = true
    }

    function settings(provider: string): var {
        return {
            existing: existing,
            provider: provider,
            nativeId: nativeId.text,
            name: nameField.text,
            group: groupField.text,
            description: description.text,
            enabled: active.checked,
            context: context.text,
            budget: budget.text,
            inputLimit: inputLimit.text,
            outputLimit: outputLimit.text,
            temperature: defaults.temperature,
            topP: defaults.topP,
            outputDefault: defaults.outputDefault,
            featureOverrides: featureChoices,
            inputOverride: inputOverride.checked,
            outputOverride: outputOverride.checked,
            inputModalities: inputs,
            outputModalities: outputs,
            restore: resetLegacy
        }
    }

    function toggleModality(list: var, value: int, selected: bool): var {
        return selected ? Array.from(list).concat(value) : Array.from(list).filter(item => item !== value)
    }

    function modalitySummary(values: var): string {
        return values?.length ? Array.from(values).map(index => modalityNames[index]).join(qsTr(", "))
                              : qsTr("Unknown")
    }

    spacing: 6 * uiScale

    Label {
        text: qsTr("Model ID")
    }

    TextField {
        id: nativeId
        Layout.fillWidth: true
        Accessible.name: qsTr("Model ID")
        placeholderText: qsTr("Model ID reported by the server")
        readOnly: fields.existing
        selectByMouse: true
    }

    Label {
        text: qsTr("Display name")
    }

    TextField {
        id: nameField
        Layout.fillWidth: true
        Accessible.name: qsTr("Display name")
        placeholderText: fields.inherited.inheritedName ?? ""
        selectByMouse: true
    }

    Label {
        text: qsTr("Group")
    }

    TextField {
        id: groupField
        Layout.fillWidth: true
        Accessible.name: qsTr("Group")
        placeholderText: fields.inherited.inheritedGroup || qsTr("Use the inferred model family")
        selectByMouse: true
    }

    Switch {
        id: active
        text: qsTr("Model enabled")
    }

    CheckBox {
        id: advanced
        text: qsTr("Advanced settings")
    }

    ColumnLayout {
        visible: advanced.checked
        Layout.fillWidth: true
        spacing: 6 * fields.uiScale

        Label {
            text: qsTr("Capabilities")
            font.bold: true
            Accessible.role: Accessible.Heading
        }

        Label {
            Layout.fillWidth: true
            visible: (fields.inherited.discoveredUnloaded ?? false) &&
                     (fields.inherited.trainingContext?.length ?? 0) > 0
            text: qsTr("This model was unloaded at the last refresh. Refresh again once the server loads it to read its runtime capabilities.")
            wrapMode: Text.Wrap
        }

        Repeater {
            model: [qsTr("Reasoning"), qsTr("Tool calling"), qsTr("Structured output"), qsTr("Streaming")]

            RowLayout {
                id: capability

                required property int index
                required property string modelData
                readonly property int reported: fields.inherited.inheritedFeatures?.[index] ?? 0

                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: capability.modelData
                    wrapMode: Text.Wrap
                }

                ComboBox {
                    Layout.preferredWidth: 172 * fields.uiScale
                    Accessible.name: capability.modelData
                    model: [capability.reported === 1 ? qsTr("Inherit · supported") :
                            capability.reported === 2 ? qsTr("Inherit · unsupported") : qsTr("Inherit · unknown"),
                            qsTr("Supported"), qsTr("Unsupported")]
                    currentIndex: fields.featureChoices[capability.index] ?? 0
                    onActivated: index => {
                        const choices = Array.from(fields.featureChoices)
                        choices[capability.index] = index
                        fields.featureChoices = choices
                    }
                }
            }
        }

        CheckBox {
            id: inputOverride
            text: qsTr("Override input modalities")
        }

        Label {
            visible: !inputOverride.checked
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: fields.modalitySummary(fields.inherited.inheritedInput)
        }

        Flow {
            visible: inputOverride.checked
            Layout.fillWidth: true

            Repeater {
                model: fields.modalityNames
                CheckBox {
                    id: inputModality
                    required property int index
                    required property string modelData
                    text: modelData
                    checked: fields.inputs.includes(index)
                    onToggled: fields.inputs = fields.toggleModality(fields.inputs, inputModality.index, checked)
                }
            }
        }

        CheckBox {
            id: outputOverride
            text: qsTr("Override output modalities")
        }

        Label {
            visible: !outputOverride.checked
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: fields.modalitySummary(fields.inherited.inheritedOutput)
        }

        Flow {
            visible: outputOverride.checked
            Layout.fillWidth: true

            Repeater {
                model: fields.modalityNames
                CheckBox {
                    id: outputModality
                    required property int index
                    required property string modelData
                    text: modelData
                    checked: fields.outputs.includes(index)
                    onToggled: fields.outputs = fields.toggleModality(fields.outputs, outputModality.index, checked)
                }
            }
        }

        Label {
            text: qsTr("Description")
        }

        TextField {
            id: description
            Layout.fillWidth: true
            Accessible.name: qsTr("Description")
            placeholderText: fields.inherited.inheritedDescription ?? ""
            selectByMouse: true
        }

        Label {
            text: qsTr("Context window (tokens)")
        }

        TextField {
            id: context
            Layout.fillWidth: true
            Accessible.name: qsTr("Context window")
            placeholderText: fields.inherited.inheritedContext || qsTr("Inherit")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        Label {
            Layout.fillWidth: true
            visible: (fields.inherited.trainingContext?.length ?? 0) > 0
            text: qsTr("Training context: %1 tokens").arg(fields.inherited.trainingContext ?? "")
            wrapMode: Text.Wrap
        }

        Label {
            text: qsTr("Context budget (tokens)")
        }

        TextField {
            id: budget
            Layout.fillWidth: true
            Accessible.name: qsTr("Context budget")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        Label {
            text: qsTr("Maximum input tokens")
        }

        TextField {
            id: inputLimit
            Layout.fillWidth: true
            Accessible.name: qsTr("Maximum input tokens")
            placeholderText: fields.inherited.inheritedInputLimit || qsTr("Inherit")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        Label {
            text: qsTr("Maximum output tokens")
        }

        TextField {
            id: outputLimit
            Layout.fillWidth: true
            Accessible.name: qsTr("Maximum output tokens")
            placeholderText: fields.inherited.inheritedOutputLimit || qsTr("Inherit")
            inputMethodHints: Qt.ImhDigitsOnly
            selectByMouse: true
        }

        Label {
            text: qsTr("Inference defaults")
            font.bold: true
            Accessible.role: Accessible.Heading
        }

        ModelDefaultsFields {
            id: defaults
            Layout.fillWidth: true
            uiScale: fields.uiScale
        }

        Button {
            text: qsTr("Restore inherited settings")
            visible: fields.existing
            onClicked: fields.restoreInherited()
        }
    }
}
