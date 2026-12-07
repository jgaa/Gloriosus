pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property ModelCatalog catalog
    required property real uiScale

    padding: 20 * uiScale
    Accessible.name: qsTr("Models")

    ColumnLayout {
        anchors.fill: parent
        spacing: 10 * pane.uiScale

        Label {
            text: qsTr("Models")
            font.bold: true
            Layout.fillWidth: true
            Accessible.role: Accessible.Heading
        }

        Label {
            visible: !editor.visible && text.length > 0
            text: pane.catalog.error
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }

        Button {
            visible: !editor.visible && pane.catalog.error.length > 0
            enabled: !pane.catalog.busy
            text: qsTr("Reload models")
            onClicked: pane.catalog.refresh()
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: pane.catalog
            spacing: 4 * pane.uiScale
            ScrollBar.vertical: ScrollBar {}

            delegate: ItemDelegate {
                id: modelRow

                required property int index
                required property string modelName
                required property string details
                required property bool selectable

                width: ListView.view.width
                enabled: !pane.catalog.busy
                Accessible.name: modelName
                Accessible.description: details
                contentItem: ColumnLayout {
                    spacing: 2 * pane.uiScale
                    Label {
                        Layout.fillWidth: true
                        text: modelRow.modelName
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                    }
                    Label {
                        Layout.fillWidth: true
                        text: modelRow.selectable ? modelRow.details : qsTr("%1 · Disabled").arg(modelRow.details)
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                    }
                }
                onClicked: editor.editModel(pane.catalog.modelSettings(index))
            }

            footer: ItemDelegate {
                width: ListView.view.width
                text: qsTr("+ Add model")
                enabled: !pane.catalog.busy && pane.catalog.providerTypes.length > 0
                onClicked: editor.chooseSource()
            }
        }

        Button {
            text: qsTr("Manage providers")
            visible: pane.catalog.providers.length > 0
            enabled: !pane.catalog.busy
            onClicked: editor.chooseProvider()
        }
    }

    Connections {
        target: pane.catalog
        function onSaved() {
            editor.close()
        }
    }

    Dialog {
        id: editor

        // Stage controls which form the dialog presents.
        property string stage: "source"
        property string providerType: ""
        property string providerId: ""
        property bool providerDiscovery: false
        property bool editModelMode: false
        property string modelToRemove: ""
        readonly property bool removing: stage === "removeProvider" || stage === "removeModel"

        function chooseSource() {
            pane.catalog.clearError()
            stage = "source"
            editModelMode = false
            open()
        }

        function chooseProvider() {
            pane.catalog.clearError()
            stage = "providers"
            open()
        }

        function addModel(id: string, type: string, discovery: bool) {
            providerId = id
            providerType = type
            providerDiscovery = discovery
            editModelMode = false
            modelFields.reset({})
            providerFields.reset({})
            stage = "model"
        }

        function editModel(settings: var) {
            pane.catalog.clearError()
            providerId = settings.provider
            providerType = ""
            editModelMode = true
            modelFields.reset(settings)
            stage = "model"
            open()
        }

        function editProvider(id: string) {
            providerId = id
            const settings = pane.catalog.providerSettings(id)
            providerFields.reset(settings)
            stage = "provider"
        }

        function confirmRemoval(provider: bool, nativeId: string) {
            pane.catalog.clearError()
            modelToRemove = nativeId
            stage = provider ? "removeProvider" : "removeModel"
        }

        function cancel() {
            if (removing) {
                pane.catalog.clearError()
                stage = stage === "removeProvider" ? "provider" : "model"
            } else {
                close()
            }
        }

        function submit() {
            if (stage === "removeProvider") {
                pane.catalog.removeProvider(providerId)
            } else if (stage === "removeModel") {
                pane.catalog.removeModel(providerId, modelToRemove)
            } else if (stage === "provider") {
                pane.catalog.saveProvider(providerFields.settings(providerId, ""))
            } else {
                const newProvider = providerType.length > 0 ? providerFields.settings("", providerType) : {}
                pane.catalog.saveModel(modelFields.settings(providerId, editModelMode), newProvider)
            }
        }

        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(560 * pane.uiScale, parent.width - 16 * pane.uiScale)
        height: Math.min(implicitHeight, parent.height - 16 * pane.uiScale)
        modal: true
        closePolicy: pane.catalog.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
        title: stage === "removeProvider" ? qsTr("Remove provider?")
               : stage === "removeModel" ? qsTr("Remove model?")
               : stage === "providers" ? qsTr("Providers")
               : stage === "provider" ? qsTr("Edit provider")
               : editModelMode && stage === "model" ? qsTr("Edit model") : qsTr("Add model")
        onClosed: providerFields.clearSecret()

        contentItem: ScrollView {
            id: scroll

            implicitHeight: form.implicitHeight
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                id: form

                width: scroll.availableWidth
                spacing: 8 * pane.uiScale
                enabled: !pane.catalog.busy

                Repeater {
                    model: editor.stage === "source" ? pane.catalog.providerTypes : []

                    ItemDelegate {
                        required property var modelData

                        Layout.fillWidth: true
                        text: modelData.name
                        Accessible.description: modelData.description
                        onClicked: editor.addModel("", modelData.key, modelData.supportsDiscovery)
                    }
                }

                Label {
                    visible: editor.stage === "source" && pane.catalog.providers.length > 0
                    text: qsTr("Configured providers")
                    font.bold: true
                    Layout.fillWidth: true
                }

                Repeater {
                    model: editor.stage === "source" || editor.stage === "providers" ? pane.catalog.providers : []

                    ItemDelegate {
                        id: providerRow
                        required property var modelData

                        Layout.fillWidth: true
                        Accessible.name: modelData.name
                        contentItem: Label {
                            text: providerRow.modelData.name
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }
                        onClicked: {
                            if (editor.stage === "source")
                                editor.addModel(modelData.id, "", false)
                            else
                                editor.editProvider(modelData.id)
                        }
                    }
                }

                ProviderFields {
                    id: providerFields

                    Layout.fillWidth: true
                    visible: editor.stage === "provider" || (editor.stage === "model" && editor.providerType.length > 0)
                    uiScale: pane.uiScale
                    existing: editor.stage === "provider"
                    discoveryAvailable: editor.providerDiscovery
                    onRemoveRequested: editor.confirmRemoval(true, "")
                }

                ModelFields {
                    id: modelFields

                    Layout.fillWidth: true
                    visible: editor.stage === "model"
                    uiScale: pane.uiScale
                    existing: editor.editModelMode
                    onRemoveRequested: nativeId => editor.confirmRemoval(false, nativeId)
                }

                Label {
                    visible: editor.removing
                    text: editor.stage === "removeProvider" ? qsTr("This also removes its configured models.")
                          : qsTr("This removes the model from the configured list.")
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }

                Label {
                    visible: text.length > 0
                    text: pane.catalog.error
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
            }
        }

        footer: DialogButtonBox {
            standardButtons: Dialog.Cancel
            enabled: !pane.catalog.busy
            onRejected: editor.cancel()

            Button {
                visible: editor.removing || editor.stage === "model" || editor.stage === "provider"
                text: editor.removing ? qsTr("Remove")
                      : editor.stage === "model" && !editor.editModelMode ? qsTr("Add") : qsTr("Save")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: editor.submit()
            }
        }
    }
}
