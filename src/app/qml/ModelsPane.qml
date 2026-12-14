pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property ModelCatalog catalog
    required property real uiScale

    readonly property bool compact: availableWidth < 690 * uiScale
    readonly property var providers: catalog.providers
    readonly property string providerId: providers.some(provider => provider.id === selectedId)
        ? selectedId : (providers[0]?.id ?? "")
    readonly property var provider: {
        const listed = catalog.providers.find(entry => entry.id === providerId)
        return listed ? catalog.providerSettings(listed.id) : ({})
    }
    readonly property var groups: {
        const listed = catalog.providers.find(entry => entry.id === providerId)
        return listed ? catalog.modelGroups(listed.id) : []
    }
    readonly property var modelRows: {
        const rows = []
        for (const group of groups) {
            rows.push({header: true, name: group.name, count: group.models.length})
            if (!collapsedGroups.includes(group.name)) {
                for (const model of group.models)
                    rows.push(model)
            }
        }
        return rows
    }

    readonly property bool localProvider: provider.type === "local-llama"
    readonly property var residencyGroups: {
        const listed = catalog.providers.find(entry => entry.id === providerId)
        return listed && localProvider ? catalog.residencyGroups(listed.id) : []
    }
    property int runtimeRevision: 0

    Timer {
        interval: 500
        running: pane.visible && pane.localProvider
        repeat: true
        onTriggered: ++pane.runtimeRevision
    }

    property string selectedId: ""
    property var collapsedGroups: []
    onProviderIdChanged: collapsedGroups = []

    padding: 18 * uiScale
    Accessible.name: qsTr("Models")

    function editProvider() {
        catalog.clearError()
        providerDialog.currentId = providerId
        providerDialog.type = provider.type ?? ""
        providerFields.reset(provider)
        providerDialog.open()
    }

    function chooseProvider() {
        catalog.clearError()
        providerDialog.currentId = ""
        providerDialog.type = ""
        providerDialog.open()
    }

    function editModel(nativeId: string) {
        catalog.clearError()
        modelDialog.providerId = providerId
        modelDialog.editing = nativeId.length > 0
        const settings = modelDialog.editing ? catalog.settingsForModel(providerId, nativeId) : ({})
        modelDialog.nativeId = nativeId
        modelFields.reset(settings)
        modelDialog.localAvailable = settings.localAvailable ?? false
        modelGroup.currentIndex = modelGroup.indexOfValue(settings.residencyGroup ?? "")
        modelLoadOptions.reset(settings.localLoadOptions ?? ({}))
        modelDialog.open()
    }

    function openProviderMenu(provider: var) {
        if (provider.type === "local-llama")
            return
        providerMenu.entry = provider
        providerMenu.popup()
    }

    Connections {
        target: pane.catalog
        function onProviderAdded(id: string) {
            pane.selectedId = id
        }
        function onSaved() {
            if (providerDialog.visible)
                providerDialog.close()
            if (modelDialog.visible)
                modelDialog.close()
            if (deleteDialog.visible)
                deleteDialog.close()
            if (residencyDialog.visible)
                residencyDialog.close()
        }
    }

    GridLayout {
        anchors.fill: parent
        columns: pane.compact ? 1 : 2
        columnSpacing: 20 * pane.uiScale
        rowSpacing: 12 * pane.uiScale

        ColumnLayout {
            Layout.fillHeight: !pane.compact
            Layout.fillWidth: pane.compact
            Layout.preferredWidth: 205 * pane.uiScale
            Layout.alignment: Qt.AlignTop
            spacing: 6 * pane.uiScale

            Label {
                text: qsTr("Providers")
                font.bold: true
                Accessible.role: Accessible.Heading
            }

            ListView {
                id: providerList

                Layout.fillWidth: true
                Layout.fillHeight: !pane.compact
                Layout.preferredHeight: Math.min(count, 3) * 38 * pane.uiScale
                visible: count > 0
                clip: true
                model: pane.providers
                ScrollBar.vertical: ScrollBar {}

                delegate: ItemDelegate {
                    id: providerRow
                    required property var modelData

                    readonly property var deployment: {
                        switch (modelData.deployment) {
                        case 0:
                            return {icon: "icons/server.svg", description: qsTr("Embedded llama. Runs on this device for private chats.")}
                        case 1:
                            return {
                                icon: "icons/server.svg",
                                description: modelData.enabled
                                    ? qsTr("Private server (localhost or LAN). An enabled streaming text model can be used in private chats.")
                                    : qsTr("Private server (localhost or LAN). Enable this provider to use its streaming text models in private chats.")
                            }
                        case 2:
                            return {
                                icon: "icons/network.svg",
                                description: qsTr("External server. The endpoint is treated as outside your private infrastructure. Unavailable for private chats.")
                            }
                        case 3:
                            return {
                                icon: "icons/cloud.svg",
                                description: qsTr("Cloud server. Configured as a hosted inference service. Unavailable for private chats.")
                            }
                        default:
                            return {icon: "icons/info.svg", description: qsTr("Unknown deployment. Unavailable for private chats.")}
                        }
                    }

                    width: providerList.width
                    height: Math.max(implicitHeight, 38 * pane.uiScale)
                    enabled: !pane.catalog.busy
                    hoverEnabled: true
                    highlighted: modelData.id === pane.providerId
                    Accessible.name: modelData.name
                    Accessible.description: deployment.description
                    contentItem: RowLayout {
                        spacing: 6 * pane.uiScale

                        ToolButton {
                            enabled: false
                            Accessible.ignored: true
                            Layout.preferredWidth: 18 * pane.uiScale
                            padding: 0
                            icon.source: providerRow.deployment.icon
                            icon.width: 16 * pane.uiScale
                            icon.height: 16 * pane.uiScale
                            icon.color: providerRow.highlighted ? providerRow.palette.highlightedText : providerRow.palette.text
                        }

                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: providerRow.modelData.name
                            textFormat: Text.PlainText
                            color: providerRow.highlighted ? providerRow.palette.highlightedText : providerRow.palette.text
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                    RoundedToolTip {
                        uiScale: pane.uiScale
                        delay: 500
                        visible: providerRow.hovered || providerRow.visualFocus
                        text: providerRow.deployment.description
                    }
                    background: Rectangle {
                        radius: Themes.cornerRadius * pane.uiScale
                        color: providerRow.highlighted ? providerRow.palette.highlight :
                               providerRow.hovered ? providerRow.palette.alternateBase : "transparent"
                        border.width: providerRow.visualFocus ? 1 : 0
                        border.color: providerRow.highlighted ? providerRow.palette.highlightedText :
                                                               providerRow.palette.highlight
                    }
                    onClicked: pane.selectedId = modelData.id
                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: pane.openProviderMenu(providerRow.modelData)
                    }
                    Keys.onPressed: event => {
                        if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && event.modifiers & Qt.ShiftModifier)) {
                            event.accepted = true
                            pane.openProviderMenu(providerRow.modelData)
                        }
                    }
                }
            }

            Button {
                Layout.fillWidth: !pane.compact
                enabled: !pane.catalog.busy && pane.catalog.providerTypes.length > 0
                text: qsTr("+ Add provider")
                onClicked: pane.chooseProvider()
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10 * pane.uiScale

            Label {
                visible: pane.providerId.length === 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                wrapMode: Text.Wrap
                verticalAlignment: Text.AlignTop
                text: qsTr("Add a provider to discover or configure its models.")
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: pane.providerId.length > 0
                spacing: 4 * pane.uiScale

                Label {
                    Layout.fillWidth: true
                    text: pane.provider.name ?? ""
                    textFormat: Text.PlainText
                    font.bold: true
                    font.pointSize: pane.font.pointSize * 1.25
                    elide: Text.ElideRight
                    Accessible.role: Accessible.Heading
                }

                Label {
                    Layout.fillWidth: true
                    text: pane.provider.type === "local-llama" ? qsTr("Local library") : (pane.provider.endpoint ?? "")
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6 * pane.uiScale

                    Button {
                        text: qsTr("Edit provider")
                        enabled: !pane.catalog.busy
                        onClicked: pane.editProvider()
                    }

                    Button {
                        text: pane.localProvider ? qsTr("Rescan") : qsTr("Refresh")
                        enabled: !pane.catalog.busy && (pane.localProvider ||
                            (pane.provider.enabled === true && pane.provider.discovery === true))
                        onClicked: pane.catalog.refreshProvider(pane.providerId)
                    }

                    Button {
                        visible: pane.localProvider
                        text: qsTr("Add existing model(s)…")
                        enabled: !pane.catalog.busy
                        onClicked: pane.catalog.chooseLocalFiles(pane.providerId, false)
                    }

                    Button {
                        visible: pane.localProvider
                        text: qsTr("Add model directory…")
                        enabled: !pane.catalog.busy
                        onClicked: pane.catalog.chooseLocalFiles(pane.providerId, true)
                    }

                    Button {
                        visible: pane.localProvider
                        text: qsTr("Residency groups…")
                        enabled: !pane.catalog.busy
                        onClicked: {
                            groupSelector.currentIndex = 0
                            residencyDialog.resetFields()
                            residencyDialog.open()
                        }
                    }

                    Button {
                        visible: pane.catalog.refreshing && !providerDialog.visible
                        text: qsTr("Cancel refresh")
                        onClicked: pane.catalog.cancelRefresh()
                    }
                }

                Label {
                    visible: pane.provider.enabled === false || pane.provider.discovery === false
                    Layout.fillWidth: true
                    text: pane.provider.enabled === false ? qsTr("Provider disabled") : qsTr("Model discovery is disabled")
                    wrapMode: Text.Wrap
                }
            }

            Label {
                visible: text.length > 0 && !providerDialog.visible && !modelDialog.visible && !deleteDialog.visible
                Layout.fillWidth: true
                text: pane.catalog.error
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                Accessible.role: Accessible.AlertMessage
            }

            RowLayout {
                visible: pane.providerId.length > 0
                Layout.fillWidth: true

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Models")
                    font.bold: true
                    Accessible.role: Accessible.Heading
                }

                Button {
                    text: qsTr("+ Add model")
                    visible: pane.provider.type !== "local-llama"
                    enabled: !pane.catalog.busy
                    onClicked: pane.editModel("")
                }
            }

            Label {
                visible: pane.providerId.length > 0 && pane.groups.length === 0
                Layout.fillWidth: true
                text: pane.provider.type === "local-llama" ? qsTr("Add existing GGUF models or register a model directory.")
                    : qsTr("No models yet. Refresh the catalog or add a model by ID.")
                wrapMode: Text.Wrap
            }

            ListView {
                id: modelList

                visible: pane.providerId.length > 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: pane.modelRows
                ScrollBar.vertical: ScrollBar {}

                delegate: Loader {
                    id: rowLoader
                    required property var modelData

                    width: modelList.width
                    sourceComponent: modelData.header ? groupHeader : variantRow

                    Component {
                        id: groupHeader

                        ItemDelegate {
                            id: group
                            readonly property string groupName: rowLoader.modelData.name
                            readonly property bool collapsed: pane.collapsedGroups.includes(groupName)

                            text: groupName
                            Accessible.name: collapsed ? qsTr("Expand %1").arg(groupName) :
                                                         qsTr("Collapse %1").arg(groupName)
                            Accessible.description: qsTr("%n model(s)", "", rowLoader.modelData.count)
                            contentItem: RowLayout {
                                spacing: 8 * pane.uiScale

                                Label {
                                    text: group.collapsed ? "▸" : "▾"
                                    Accessible.ignored: true
                                }

                                Label {
                                    Layout.fillWidth: true
                                    text: group.groupName
                                    textFormat: Text.PlainText
                                    font.bold: true
                                    elide: Text.ElideRight
                                }

                                Label {
                                    text: rowLoader.modelData.count.toString()
                                    Accessible.ignored: true
                                }
                            }
                            background: Rectangle {
                                color: group.hovered ? group.palette.base : group.palette.alternateBase
                                radius: Themes.cornerRadius * pane.uiScale
                                border.width: group.visualFocus ? 1 : 0
                                border.color: group.palette.highlight
                            }
                            onClicked: pane.collapsedGroups = collapsed
                                ? pane.collapsedGroups.filter(name => name !== groupName)
                                : pane.collapsedGroups.concat(groupName)
                        }
                    }

                    Component {
                        id: variantRow

                        Pane {
                            id: variant
                            readonly property var item: rowLoader.modelData
                            property int availabilityRevision: 0
                            readonly property bool modelEnabled: {
                                availabilityRevision
                                return pane.catalog.modelEnabled(pane.providerId, item.nativeId)
                            }

                            Connections {
                                target: pane.catalog
                                function onModelAvailabilityChanged(provider: string, model: string) {
                                    if (pane.providerId === provider && variant.item.nativeId === model)
                                        ++variant.availabilityRevision
                                }
                            }

                            padding: 6 * pane.uiScale
                            leftPadding: 16 * pane.uiScale
                            rightPadding: 12 * pane.uiScale
                            background: Rectangle {
                                color: variant.palette.base
                                Rectangle {
                                    width: parent.width
                                    height: 1
                                    anchors.bottom: parent.bottom
                                    color: variant.palette.alternateBase
                                }
                            }

                            GridLayout {
                                width: variant.availableWidth
                                columns: pane.compact ? 3 : 4
                                columnSpacing: 8 * pane.uiScale
                                rowSpacing: 3 * pane.uiScale

                                ColumnLayout {
                                    Layout.row: 0
                                    Layout.column: 0
                                    Layout.fillWidth: true
                                    spacing: 3 * pane.uiScale

                                    Label {
                                        Layout.fillWidth: true
                                        text: variant.item.name
                                        textFormat: Text.PlainText
                                        elide: Text.ElideRight
                                    }

                                    Label {
                                        visible: pane.localProvider || text !== variant.item.name
                                        Layout.fillWidth: true
                                        text: {
                                            if (!pane.localProvider)
                                                return variant.item.nativeId
                                            const revision = pane.runtimeRevision
                                            const runtime = pane.catalog.localModelState(pane.providerId, variant.item.nativeId)
                                            return variant.item.available ? qsTr("Files available · %1").arg(runtime)
                                                : qsTr("Files unavailable · %1").arg(runtime)
                                        }
                                        textFormat: Text.PlainText
                                        font.pointSize: pane.font.pointSize * 0.9
                                        elide: Text.ElideRight
                                    }
                                }

                                Flow {
                                    visible: variant.item.icons.length > 0
                                    Layout.row: pane.compact ? 1 : 0
                                    Layout.column: pane.compact ? 0 : 1
                                    Layout.columnSpan: pane.compact ? 3 : 1
                                    Layout.fillWidth: pane.compact
                                    Layout.preferredWidth: Math.min(7, variant.item.icons.length) * 25 * pane.uiScale
                                    spacing: 4 * pane.uiScale

                                    Repeater {
                                        model: variant.item.icons

                                        ToolButton {
                                            id: badge
                                            required property string modelData

                                            readonly property var labels: ({
                                                reasoning: qsTr("Reasoning"), tools: qsTr("Tool calling"),
                                                structured: qsTr("Structured output"), streaming: qsTr("Streaming"),
                                                vision: qsTr("Image input"), audio: qsTr("Audio input"),
                                                video: qsTr("Video input")
                                            })
                                            readonly property var sources: ({
                                                reasoning: "hub", tools: "tools", structured: "data",
                                                streaming: "events", vision: "image", audio: "voice", video: "video"
                                            })
                                            focusPolicy: Qt.NoFocus
                                            implicitWidth: 21 * pane.uiScale
                                            implicitHeight: 21 * pane.uiScale
                                            padding: 2 * pane.uiScale
                                            icon.source: "icons/" + sources[modelData] + ".svg"
                                            icon.width: 14 * pane.uiScale
                                            icon.height: 14 * pane.uiScale
                                            icon.color: palette.buttonText
                                            Accessible.role: Accessible.Indicator
                                            Accessible.name: labels[modelData]
                                            ToolTip.visible: hovered
                                            ToolTip.text: Accessible.name
                                            background: Rectangle {
                                                color: badge.palette.alternateBase
                                                radius: Themes.cornerRadius * pane.uiScale
                                            }
                                        }
                                    }
                                }

                                ToolButton {
                                    Layout.row: 0
                                    Layout.column: pane.compact ? 1 : 2
                                    enabled: !pane.catalog.busy
                                    icon.source: "icons/settings.svg"
                                    icon.width: 17 * pane.uiScale
                                    icon.height: 17 * pane.uiScale
                                    Accessible.name: qsTr("Edit %1").arg(variant.item.name)
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Model settings")
                                    onClicked: pane.editModel(variant.item.nativeId)
                                }

                                Switch {
                                    Layout.row: 0
                                    Layout.column: pane.compact ? 2 : 3
                                    enabled: !pane.catalog.busy
                                    checked: variant.modelEnabled
                                    Accessible.name: qsTr("Enable %1").arg(variant.item.name)
                                    onToggled: {
                                        pane.catalog.setModelEnabled(pane.providerId, variant.item.nativeId, checked)
                                        checked = Qt.binding(() => variant.modelEnabled)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Menu {
        id: providerMenu
        property var entry: ({})

        MenuItem {
            text: qsTr("Delete provider…")
            onTriggered: {
                pane.catalog.clearError()
                deleteDialog.entry = providerMenu.entry
                deleteDialog.open()
            }
        }
    }

    Dialog {
        id: deleteDialog

        property var entry: ({})

        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(420 * pane.uiScale, parent.width - 16 * pane.uiScale)
        modal: true
        title: qsTr("Delete provider?")
        closePolicy: pane.catalog.busy ? Popup.NoAutoClose : Popup.CloseOnEscape

        contentItem: ColumnLayout {
            Label {
                Layout.fillWidth: true
                text: qsTr("Delete %1 and its model settings?").arg(deleteDialog.entry.name ?? "")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            Label {
                visible: text.length > 0
                Layout.fillWidth: true
                text: pane.catalog.error
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }

        footer: DialogButtonBox {
            standardButtons: Dialog.Cancel
            enabled: !pane.catalog.busy
            onRejected: deleteDialog.close()

            Button {
                text: qsTr("Delete")
                DialogButtonBox.buttonRole: DialogButtonBox.DestructiveRole
                onClicked: pane.catalog.removeProvider(deleteDialog.entry.id)
            }
        }
    }

    Dialog {
        id: providerDialog
        objectName: "modelProviderDialog"

        property string currentId: ""
        property string type: ""
        readonly property bool choosing: currentId.length === 0 && type.length === 0
        readonly property string typeName: pane.catalog.providerTypes.find(entry => entry.key === type)?.name ?? type

        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(530 * pane.uiScale, parent.width - 16 * pane.uiScale)
        height: Math.min(implicitHeight, parent.height - 16 * pane.uiScale)
        modal: true
        closePolicy: pane.catalog.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
        title: currentId.length ? qsTr("Edit provider") : qsTr("Add provider")
        onClosed: {
            pane.catalog.discardPreview()
            providerFields.clearSecret()
        }

        contentItem: ScrollView {
            id: providerScroll
            implicitHeight: providerForm.implicitHeight
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                id: providerForm
                width: providerScroll.availableWidth
                spacing: 8 * pane.uiScale

                Repeater {
                    model: providerDialog.choosing ? pane.catalog.providerTypes : []

                    ItemDelegate {
                        id: providerType
                        objectName: "modelProviderType-" + modelData.key
                        required property var modelData

                        Layout.fillWidth: true
                        Accessible.name: modelData.name
                        Accessible.description: modelData.description
                        contentItem: ColumnLayout {
                            Label {
                                Layout.fillWidth: true
                                text: providerType.modelData.name
                                font.bold: true
                            }
                            Label {
                                Layout.fillWidth: true
                                text: providerType.modelData.description
                                wrapMode: Text.Wrap
                            }
                        }
                        onClicked: {
                            providerDialog.type = modelData.key
                            providerFields.reset({name: modelData.name, discovery: modelData.supportsDiscovery})
                        }
                    }
                }

                Label {
                    visible: !providerDialog.choosing
                    Layout.fillWidth: true
                    text: qsTr("Provider type · %1").arg(providerDialog.typeName)
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }

                ProviderFields {
                    id: providerFields
                    objectName: "modelProviderFields"
                    Layout.fillWidth: true
                    visible: !providerDialog.choosing
                    enabled: !pane.catalog.busy
                    uiScale: pane.uiScale
                    existing: providerDialog.currentId.length > 0
                    embedded: providerDialog.type === "local-llama"
                    onConnectionEdited: pane.catalog.discardPreview()
                }

                Flow {
                    Layout.fillWidth: true
                    visible: !providerDialog.choosing && !providerFields.existing
                    spacing: 6 * pane.uiScale

                    Button {
                        text: qsTr("Refresh models")
                        enabled: !pane.catalog.busy && providerFields.canDiscover
                        onClicked: pane.catalog.previewProvider(providerFields.settings("", providerDialog.type))
                    }

                    Button {
                        visible: pane.catalog.refreshing
                        text: qsTr("Cancel refresh")
                        onClicked: pane.catalog.cancelRefresh()
                    }
                }

                Label {
                    visible: pane.catalog.hasPreview
                    Layout.fillWidth: true
                    text: pane.catalog.preview.length > 0
                        ? qsTr("%n model(s) ready to import", "", pane.catalog.preview.length)
                        : qsTr("The server returned an empty catalog.")
                    wrapMode: Text.Wrap
                    font.bold: true
                }

                ListView {
                    id: previewList
                    model: pane.catalog.preview
                    visible: pane.catalog.hasPreview && count > 0
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(count, 4) * 30 * pane.uiScale
                    clip: true
                    ScrollBar.vertical: ScrollBar {}

                    delegate: ItemDelegate {
                        id: previewRow
                        required property var modelData
                        width: previewList.width
                        height: 30 * pane.uiScale
                        contentItem: Label {
                            text: previewRow.modelData.name
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }

                Label {
                    visible: text.length > 0
                    Layout.fillWidth: true
                    text: pane.catalog.error
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    Accessible.role: Accessible.AlertMessage
                }
            }
        }

        footer: DialogButtonBox {
            standardButtons: Dialog.Cancel
            enabled: !pane.catalog.busy
            onRejected: providerDialog.close()

            Button {
                visible: !providerDialog.choosing
                objectName: "saveModelProvider"
                text: qsTr("Save provider")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: pane.catalog.saveProvider(providerFields.settings(providerDialog.currentId, providerDialog.type))
            }
        }
    }

    Dialog {
        id: residencyDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(490 * pane.uiScale, parent.width - 16 * pane.uiScale)
        height: Math.min(implicitHeight, parent.height - 16 * pane.uiScale)
        modal: true
        closePolicy: pane.catalog.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
        title: qsTr("Residency groups")

        function resetFields() {
            const group = pane.residencyGroups[groupSelector.currentIndex]
            residencyName.text = group?.name ?? ""
            groupCapacity.value = group?.capacity ?? 1
            idleSeconds.text = group?.idleSeconds ?? ""
            groupOptions.reset(group?.loadOptions ?? ({}))
        }

        contentItem: ScrollView {
            id: residencyScroll
            implicitHeight: residencyForm.implicitHeight
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                id: residencyForm
                width: residencyScroll.availableWidth
                enabled: !pane.catalog.busy
                spacing: 6 * pane.uiScale

                ComboBox {
                    id: groupSelector
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Residency group")
                    model: pane.residencyGroups.map(group => group.name).concat([qsTr("New group…")])
                    onActivated: residencyDialog.resetFields()
                }
                TextField {
                    id: residencyName
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Group name")
                    placeholderText: qsTr("Group name")
                }
                Label { text: qsTr("Maximum resident models") }
                SpinBox {
                    id: groupCapacity
                    from: 1
                    to: 128
                    editable: true
                    Accessible.name: qsTr("Maximum resident models")
                }
                TextField {
                    id: idleSeconds
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Idle timeout in seconds")
                    placeholderText: qsTr("Idle timeout in seconds (optional)")
                    validator: IntValidator { bottom: 1 }
                }
                LocalLoadFields {
                    id: groupOptions
                    Layout.fillWidth: true
                    uiScale: pane.uiScale
                }
                Label {
                    visible: text.length > 0
                    Layout.fillWidth: true
                    text: pane.catalog.error
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }
            }
        }
        footer: DialogButtonBox {
            standardButtons: Dialog.Cancel
            enabled: !pane.catalog.busy
            onRejected: residencyDialog.close()
            Button {
                text: qsTr("Save group")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: pane.catalog.saveResidencyGroup(pane.providerId, {
                    id: pane.residencyGroups[groupSelector.currentIndex]?.id ?? "",
                    name: residencyName.text,
                    capacity: groupCapacity.value,
                    idleSeconds: idleSeconds.text,
                    loadOptions: groupOptions.settings()
                })
            }
        }
    }

    Dialog {
        id: removeLocalDialog
        property string nativeId: ""
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("Remove from library?")
        standardButtons: Dialog.Cancel | Dialog.Ok
        onAccepted: {
            modelDialog.close()
            pane.catalog.removeLocalModel(modelDialog.providerId, nativeId)
        }
    }

    Dialog {
        id: modelDialog

        property string providerId: ""
        property bool editing: false
        property string nativeId: ""
        property bool localAvailable: false
        readonly property bool local: editing && pane.localProvider

        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(490 * pane.uiScale, parent.width - 16 * pane.uiScale)
        height: Math.min(implicitHeight, parent.height - 16 * pane.uiScale)
        modal: true
        closePolicy: pane.catalog.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
        title: editing ? qsTr("Model settings") : qsTr("Add model")

        contentItem: ScrollView {
            id: modelScroll
            implicitHeight: modelForm.implicitHeight
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                id: modelForm
                width: modelScroll.availableWidth
                spacing: 8 * pane.uiScale
                enabled: !pane.catalog.busy

                Label {
                    visible: modelDialog.local
                    text: qsTr("Residency group")
                }
                ComboBox {
                    id: modelGroup
                    visible: modelDialog.local
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Residency group")
                    model: pane.residencyGroups
                    textRole: "name"
                    valueRole: "id"
                }
                LocalLoadFields {
                    id: modelLoadOptions
                    visible: modelDialog.local
                    Layout.fillWidth: true
                    uiScale: pane.uiScale
                }
                Flow {
                    visible: modelDialog.local
                    Layout.fillWidth: true
                    spacing: 6 * pane.uiScale

                    Button {
                        text: qsTr("Locate…")
                        onClicked: {
                            modelDialog.close()
                            pane.catalog.chooseLocalFiles(modelDialog.providerId, false, modelDialog.nativeId)
                        }
                    }
                    Button {
                        text: qsTr("Load")
                        enabled: modelDialog.localAvailable
                        onClicked: pane.catalog.setLocalModelLoaded(modelDialog.providerId, modelDialog.nativeId, true)
                    }
                    Button {
                        text: qsTr("Unload")
                        onClicked: pane.catalog.setLocalModelLoaded(modelDialog.providerId, modelDialog.nativeId, false)
                    }
                    Button {
                        text: qsTr("Remove from library")
                        onClicked: {
                            removeLocalDialog.nativeId = modelDialog.nativeId
                            removeLocalDialog.open()
                        }
                    }
                }

                ModelFields {
                    id: modelFields
                    Layout.fillWidth: true
                    uiScale: pane.uiScale
                    existing: modelDialog.editing
                }

                Label {
                    visible: text.length > 0
                    Layout.fillWidth: true
                    text: pane.catalog.error
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    Accessible.role: Accessible.AlertMessage
                }
            }
        }

        footer: DialogButtonBox {
            standardButtons: Dialog.Cancel
            enabled: !pane.catalog.busy
            onRejected: modelDialog.close()

            Button {
                text: modelDialog.editing ? qsTr("Save model") : qsTr("Add model")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    const settings = modelFields.settings(modelDialog.providerId)
                    if (modelDialog.local) {
                        settings.residencyGroup = modelGroup.currentValue
                        settings.localLoadOptions = modelLoadOptions.settings()
                    }
                    pane.catalog.saveModel(settings)
                }
            }
        }
    }
}
