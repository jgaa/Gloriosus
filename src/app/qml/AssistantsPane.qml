pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

Pane {
    id: pane
    required property AssistantModel catalog
    required property var models
    property string modelAvailability: ""
    required property real uiScale
    property real sidebarWidth: 250
    signal sidebarWidthAdjusted(real width)
    signal openModelsRequested

    padding: 12 * uiScale
    readonly property bool singlePane: availableWidth < 575 * uiScale
    property bool personalityTab: false
    property bool showDetail: false
    property bool editing: false
    property var originalRecord: ({})
    property string assistantKey: ""
    property string personalityKey: ""
    property string notice: ""
    property var nextAction: null
    property bool leavingAfterSave: false
    readonly property string selectedKey: originalRecord.key ?? ""
    readonly property var records: personalityTab ? catalog.personalities : catalog.assistants
    readonly property var savedRecord: records.find(record => record.key === selectedKey) ?? null
    readonly property bool packaged: personalityTab && (originalRecord.packaged ?? false)
    readonly property bool dirty: editing && !packaged &&
        JSON.stringify(form()) !== JSON.stringify(savedForm(originalRecord))
    readonly property bool preferredUnavailable: modelPicker.currentValue !== undefined &&
        String(modelPicker.currentValue).length > 0 && !models.some(row => row.key === modelPicker.currentValue)
    readonly property bool validDraft: nameField.text.trim().length > 0 &&
        descriptionField.text.length <= 4096 && instructionsField.text.length <= 16384 &&
        (personalityTab || (personalityPicker.currentIndex >= 0 &&
            validNumber(defaults.temperature, 0, 100, false) &&
            validNumber(defaults.topP, 0, 1, false) &&
            validNumber(defaults.outputDefault, 1, 1000000, true)))
    readonly property bool canSave: dirty && validDraft && !catalog.busy

    function validNumber(value: string, low: real, high: real, integer: bool): bool {
        const input = value.trim()
        if (input.length === 0)
            return true
        if (!(integer ? /^\d+$/.test(input) : /^\+?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/.test(input)))
            return false
        const number = Number(input)
        return isFinite(number) && number >= low && number <= high && (!integer || Number.isInteger(number))
    }

    function savedForm(record: var): var {
        return {
            key: record.key ?? "", updatedAt: record.updatedAt ?? 0,
            name: record.name ?? "", description: record.description ?? "", instructions: record.instructions ?? "",
            personality: record.personality ?? "", model: record.model ?? "", mode: record.mode ?? 0,
            contextPolicy: record.contextPolicy ?? 0, temperature: record.temperature ?? "", topP: record.topP ?? "", outputDefault: record.outputDefault ?? ""
        }
    }

    function form(): var {
        const values = savedForm(originalRecord)
        values.name = nameField.text
        values.description = descriptionField.text
        values.instructions = instructionsField.text
        if (!personalityTab) {
            values.personality = String(personalityPicker.currentValue ?? originalRecord.personality ?? "")
            values.model = String(modelPicker.currentValue ?? originalRecord.model ?? "")
            values.contextPolicy = contextPolicyPicker.currentValue ?? 0
            values.mode = modePicker.currentIndex
            values.temperature = defaults.temperature
            values.topP = defaults.topP
            values.outputDefault = defaults.outputDefault
        }
        return values
    }

    function load(record: var, draft: var): void {
        originalRecord = record ?? ({})
        const values = draft ?? savedForm(originalRecord)
        editing = record !== null || draft !== null
        nameField.text = values.name ?? ""
        descriptionField.text = values.description ?? ""
        instructionsField.text = values.instructions ?? ""
        modePicker.currentIndex = values.mode ?? 0
        contextPolicyPicker.currentValue = values.contextPolicy ?? 0
        personalityPicker.currentValue = values.personality ?? catalog.neutralKey
        modelPicker.currentValue = values.model ?? ""
        defaults.reset(values)
        catalog.clearError()
        notice = ""
    }

    function select(key: string): void {
        const record = records.find(entry => entry.key === key)
        if (personalityTab)
            personalityKey = record?.key ?? ""
        else
            assistantKey = record?.key ?? ""
        load(record ?? null, null)
        showDetail = !!record
    }

    function newDraft(copy: bool): void {
        const values = copy ? savedForm(originalRecord) : savedForm({})
        values.key = ""
        values.updatedAt = 0
        values.name = copy ? qsTr("%1 copy").arg(values.name).slice(0, 256) : ""
        values.personality = values.personality || catalog.neutralKey
        load(null, values)
        showDetail = true
        nameField.forceActiveFocus()
    }

    function changeTab(personality: bool): void {
        if (personality === personalityTab)
            return
        personalityTab = personality
        showDetail = false
        select(personality ? personalityKey : assistantKey)
    }

    function leave(action: var): void {
        if (catalog.busy)
            return
        if (!dirty) {
            action()
            return
        }
        nextAction = action
        dirtyDialog.open()
    }

    onPersonalityTabChanged: tabs.setCurrentIndex(personalityTab ? 1 : 0)

    onVisibleChanged: {
        if (visible && catalog)
            catalog.refreshCatalog()
    }

    Connections {
        target: pane.catalog
        function onCatalogChanged(): void {
            if (!pane.editing || pane.dirty || pane.catalog.busy)
                return
            if (pane.savedRecord)
                pane.load(pane.savedRecord, null)
            else
                pane.select("")
        }
        function onSaved(id: string): void {
            pane.select(id)
            if (pane.leavingAfterSave && pane.nextAction) {
                const action = pane.nextAction
                pane.nextAction = null
                pane.leavingAfterSave = false
                Qt.callLater(action)
            }
        }
        function onBusyChanged(): void {
            if (!pane.catalog.busy && pane.leavingAfterSave) {
                pane.leavingAfterSave = false
                pane.nextAction = null
            }
            if (!pane.catalog.busy && pane.editing && !pane.dirty && pane.selectedKey.length && !pane.savedRecord)
                pane.select("")
        }
        function onImported(id: string, warning: string): void {
            pane.select(id)
            pane.notice = warning
        }
        function onPreviewReady(result: var): void {
            previewDialog.showPreview(result)
        }
    }

    component FieldLabel: Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
    }

    component Multiline: TextArea {
        Layout.fillWidth: true
        selectByMouse: true
        textFormat: TextEdit.PlainText
        wrapMode: TextEdit.Wrap
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 8 * pane.uiScale

        TabBar {
            id: tabs
            Layout.fillWidth: true
            TabButton {
                objectName: "assistantsTab"
                text: qsTr("Assistants")
                enabled: !pane.catalog.busy
                onClicked: {
                    tabs.setCurrentIndex(pane.personalityTab ? 1 : 0)
                    pane.leave(() => pane.changeTab(false))
                }
            }
            TabButton {
                objectName: "personalitiesTab"
                text: qsTr("Personalities")
                enabled: !pane.catalog.busy
                onClicked: {
                    tabs.setCurrentIndex(pane.personalityTab ? 1 : 0)
                    pane.leave(() => pane.changeTab(true))
                }
            }
        }

        ResizableSidebar {
            Layout.fillWidth: true
            Layout.fillHeight: true
            preferredWidth: pane.sidebarWidth
            uiScale: pane.uiScale
            singlePane: pane.singlePane
            showDetail: pane.showDetail
            onWidthAdjusted: width => pane.sidebarWidthAdjusted(width)

            sidebar: ColumnLayout {
                anchors.fill: parent
                spacing: 8 * pane.uiScale

                Button {
                    id: addButton
                    objectName: "addAssistantDefinition"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: pane.personalityTab ? qsTr("Add personality") : qsTr("Add assistant")
                    icon.source: "icons/new-chat.svg"
                    display: width < 155 * pane.uiScale ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
                    enabled: !pane.catalog.busy
                    Accessible.name: text
                    onClicked: pane.leave(() => pane.newDraft(false))
                    RoundedToolTip {
                        uiScale: pane.uiScale
                        visible: addButton.display === AbstractButton.IconOnly && (addButton.hovered || addButton.visualFocus)
                        text: addButton.text
                    }
                }

                Button {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: qsTr("Import…")
                    enabled: !pane.catalog.busy
                    onClicked: pane.leave(() => importDialog.open())
                }

                SidebarList {
                    objectName: "assistantDefinitionList"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    model: pane.records
                    selectedKey: pane.selectedKey
                    uiScale: pane.uiScale
                    settingsVisible: false
                    showEntryTooltips: true
                    onActivated: key => {
                        if (key === pane.selectedKey)
                            pane.showDetail = true
                        else
                            pane.leave(() => pane.select(key))
                    }
                }
            }

            detail: ColumnLayout {
                anchors.fill: parent
                spacing: 8 * pane.uiScale

                RowLayout {
                    Layout.fillWidth: true
                    visible: pane.editing
                    spacing: 8 * pane.uiScale
                    Button {
                        objectName: "backFromAssistantEditor"
                        visible: pane.singlePane
                        text: qsTr("Back")
                        enabled: !pane.catalog.busy
                        onClicked: pane.leave(() => { pane.load(pane.savedRecord, null); pane.showDetail = false })
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: pane.savedRecord?.label ?? (pane.personalityTab ? qsTr("New personality") : qsTr("New assistant"))
                        font.bold: true
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                    Button {
                        visible: pane.selectedKey.length > 0
                        enabled: !pane.catalog.busy
                        objectName: "assistantEditorActions"
                        text: qsTr("Actions")
                        onClicked: actions.open()
                        Menu {
                            id: actions
                            objectName: "assistantEditorMenu"
                            MenuItem {
                                objectName: "duplicateAssistantDefinition"
                                text: pane.packaged ? qsTr("Duplicate to edit") : qsTr("Duplicate")
                                onTriggered: pane.leave(() => pane.newDraft(true))
                            }
                            MenuItem {
                                visible: !pane.personalityTab
                                enabled: !pane.dirty && !(pane.savedRecord?.default ?? false)
                                text: pane.savedRecord?.default ? qsTr("Already the default") :
                                    pane.dirty ? qsTr("Save changes before setting default") : qsTr("Set as default")
                                objectName: "designateDefaultAssistant"
                                onTriggered: pane.catalog.designateDefault(pane.selectedKey)
                            }
                            MenuItem {
                                text: qsTr("Export…")
                                enabled: !pane.dirty
                                onTriggered: exportDialog.open()
                            }
                            MenuItem {
                                objectName: "deleteAssistantDefinition"
                                enabled: !pane.packaged && !(pane.savedRecord?.default ?? false)
                                text: pane.packaged ? qsTr("Packaged personality cannot be deleted") :
                                    pane.savedRecord?.default ? qsTr("Designate another default to delete") : qsTr("Delete…")
                                onTriggered: pane.leave(() => deleteDialog.open())
                            }
                        }
                    }
                }

                ScrollView {
                    id: scroll
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: availableWidth
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    clip: true

                    ColumnLayout {
                        width: Math.min(scroll.availableWidth, 800 * pane.uiScale)
                        spacing: 8 * pane.uiScale

                        FieldLabel {
                            visible: !pane.editing
                            text: pane.personalityTab ? qsTr("Select a personality to view its instructions or add your own.") :
                                qsTr("Select an assistant to edit its instructions and preferences, or add an assistant.")
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            visible: pane.editing
                            spacing: 8 * pane.uiScale

                            FieldLabel { text: qsTr("Name") }
                            TextField {
                                id: nameField
                                objectName: "assistantDefinitionName"
                                Layout.fillWidth: true
                                maximumLength: 256
                                Accessible.name: qsTr("Name")
                                readOnly: pane.packaged || pane.catalog.busy
                                selectByMouse: true
                            }

                            FieldLabel { text: qsTr("Description") }
                            ScrollView {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 65 * pane.uiScale
                                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                                Multiline {
                                    id: descriptionField
                                    Accessible.name: qsTr("Description")
                                    readOnly: pane.packaged || pane.catalog.busy
                                }
                            }

                            FieldLabel { visible: !pane.personalityTab; text: qsTr("Personality") }
                            ComboBox {
                                id: personalityPicker
                                enabled: !pane.catalog.busy
                                visible: !pane.personalityTab
                                Layout.fillWidth: true
                                model: pane.catalog.personalities
                                textRole: "name"
                                valueRole: "key"
                                Accessible.name: qsTr("Personality")
                            }
                            Button {
                                visible: !pane.personalityTab
                                text: qsTr("Manage personalities")
                                enabled: !pane.catalog.busy
                                onClicked: pane.leave(() => pane.changeTab(true))
                            }

                            FieldLabel { visible: !pane.personalityTab; text: qsTr("Preferred model") }
                            ComboBox {
                                id: modelPicker
                                objectName: "assistantPreferredModel"
                                enabled: !pane.catalog.busy
                                visible: !pane.personalityTab
                                Layout.fillWidth: true
                                model: [{key: "", label: qsTr("Use chat/application default")}].concat(pane.models,
                                    pane.originalRecord.model && !pane.models.some(row => row.key === pane.originalRecord.model)
                                        ? [{key: pane.originalRecord.model, label: qsTr("Preferred model unavailable")}] : [])
                                textRole: "label"
                                valueRole: "key"
                                Accessible.name: qsTr("Preferred model")
                            }
                            Label {
                                visible: !pane.personalityTab && pane.modelAvailability.length > 0
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: pane.modelAvailability
                                wrapMode: Text.Wrap
                            }
                            Button {
                                visible: !pane.personalityTab && (pane.preferredUnavailable || pane.modelAvailability.length > 0)
                                text: qsTr("Open model settings")
                                enabled: !pane.catalog.busy
                                onClicked: pane.openModelsRequested()
                            }

                            FieldLabel { visible: !pane.personalityTab; text: qsTr("Default context policy") }
                            ComboBox {
                                id: contextPolicyPicker
                                objectName: "assistantContextPolicy"
                                visible: !pane.personalityTab
                                enabled: !pane.catalog.busy
                                Layout.fillWidth: true
                                model: ContextPolicies.choices
                                textRole: "label"
                                valueRole: "value"
                                Accessible.name: qsTr("Default context policy")
                            }

                            FieldLabel {
                                visible: !pane.personalityTab
                                Layout.topMargin: 8 * pane.uiScale
                                text: qsTr("Root prompt mode")
                            }
                            ComboBox {
                                id: modePicker
                                enabled: !pane.catalog.busy
                                visible: !pane.personalityTab
                                Layout.fillWidth: true
                                model: [qsTr("Inherit"), qsTr("Extend"), qsTr("Replace")]
                                Accessible.name: qsTr("Root prompt mode")
                            }
                            FieldLabel {
                                text: pane.personalityTab ? qsTr("Instructions") :
                                    modePicker.currentIndex === 0 ? qsTr("Inherited profile template") : qsTr("Root template")
                            }
                            ScrollView {
                                visible: pane.personalityTab || modePicker.currentIndex !== 0
                                Layout.fillWidth: true
                                Layout.preferredHeight: 160 * pane.uiScale
                                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                                Multiline {
                                    id: instructionsField
                                    objectName: "assistantDefinitionInstructions"
                                    Accessible.name: qsTr("Instructions")
                                    readOnly: pane.packaged || pane.catalog.busy
                                }
                            }
                            ScrollView {
                                visible: !pane.personalityTab && modePicker.currentIndex === 0
                                Layout.fillWidth: true
                                Layout.preferredHeight: 160 * pane.uiScale
                                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                                Multiline {
                                    text: pane.catalog.profileTemplate
                                    readOnly: true
                                    Accessible.name: qsTr("Inherited profile template")
                                }
                            }

                            Button {
                                visible: !pane.personalityTab
                                objectName: "previewAssistantPrompt"
                                text: qsTr("Preview root prompt")
                                enabled: !pane.catalog.busy
                                onClicked: pane.catalog.preview(pane.form())
                            }

                            FieldLabel {
                                visible: !pane.personalityTab
                                text: qsTr("Saved changes apply to future turns.")
                            }

                            CheckBox {
                                id: showDefaults
                                visible: !pane.personalityTab
                                text: qsTr("Inference defaults")
                            }
                            ModelDefaultsFields {
                                id: defaults
                                readOnly: pane.catalog.busy
                                visible: !pane.personalityTab && showDefaults.checked
                                Layout.fillWidth: true
                                uiScale: pane.uiScale
                            }

                            FieldLabel {
                                visible: pane.packaged
                                text: qsTr("This packaged personality is read-only. Duplicate it to edit a custom copy.")
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: pane.editing && !pane.packaged
                    spacing: 8 * pane.uiScale
                    Button {
                        objectName: "saveAssistantDefinition"
                        text: qsTr("Save")
                        enabled: pane.canSave
                        onClicked: pane.catalog.save(pane.personalityTab, pane.form())
                    }
                    Button {
                        objectName: "revertAssistantDefinition"
                        text: pane.selectedKey.length ? qsTr("Revert") : qsTr("Cancel")
                        enabled: !pane.catalog.busy && (pane.dirty || pane.selectedKey.length === 0)
                        onClicked: {
                            pane.load(pane.savedRecord, null)
                            if (!pane.editing)
                                pane.showDetail = false
                        }
                    }
                }
            }
        }

        FieldLabel {
            visible: text.length > 0
            text: pane.catalog.error || pane.notice
            textFormat: Text.PlainText
            Accessible.role: Accessible.AlertMessage
            maximumLineCount: 3
            elide: Text.ElideRight
        }
    }

    Dialog {
        id: dirtyDialog
        objectName: "assistantDirtyDialog"
        anchors.centerIn: parent
        width: Math.min(pane.width, 410 * pane.uiScale)
        title: qsTr("Save changes?")
        modal: true
        closePolicy: Popup.NoAutoClose
        contentItem: ScrollView {
            id: dirtyMessage
            implicitHeight: 55 * pane.uiScale
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            Label {
                width: dirtyMessage.availableWidth
                text: qsTr("Save your changes before leaving this editor?")
                wrapMode: Text.Wrap
            }
        }
        footer: DialogButtonBox {
            Button {
                objectName: "saveBeforeLeavingAssistant"
                text: qsTr("Save")
                enabled: pane.canSave
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    pane.leavingAfterSave = true
                    dirtyDialog.close()
                    pane.catalog.save(pane.personalityTab, pane.form())
                }
            }
            Button {
                objectName: "discardAssistantDraft"
                text: qsTr("Discard")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    const action = pane.nextAction
                    pane.nextAction = null
                    pane.load(pane.savedRecord, null)
                    dirtyDialog.close()
                    if (action)
                        action()
                }
            }
            Button {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: { pane.nextAction = null; dirtyDialog.close() }
            }
        }
    }

    Dialog {
        id: deleteDialog
        anchors.centerIn: parent
        width: Math.min(pane.width, 410 * pane.uiScale)
        title: qsTr("Delete %1?").arg(pane.savedRecord?.name ?? "")
        modal: true
        standardButtons: Dialog.Yes | Dialog.Cancel
        contentItem: ScrollView {
            id: deleteMessage
            implicitHeight: 70 * pane.uiScale
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            Label {
                width: deleteMessage.availableWidth
                text: pane.personalityTab ? qsTr("A personality in use by an assistant or an active execution cannot be deleted.") :
                    qsTr("The default assistant and assistants in use by a chat or an active invocation cannot be deleted.")
                wrapMode: Text.Wrap
            }
        }
        onAccepted: pane.catalog.remove(pane.personalityTab, pane.selectedKey)
    }

    RootPromptPreviewDialog {
        id: previewDialog
        objectName: "assistantRootPromptPreview"
        uiScale: pane.uiScale
    }

    FileDialog {
        id: importDialog
        title: qsTr("Import definition")
        nameFilters: [qsTr("JSON definitions (*.json)")]
        onAccepted: pane.catalog.importFile(pane.personalityTab, selectedFile)
    }

    FileDialog {
        id: exportDialog
        title: qsTr("Export definition")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "json"
        nameFilters: [qsTr("JSON definitions (*.json)")]
        onAccepted: pane.catalog.exportFile(pane.personalityTab, pane.selectedKey, selectedFile)
    }
}
