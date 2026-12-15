pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane

    required property ModelHubModel hub
    required property real uiScale

    readonly property bool compact: availableWidth < 660 * uiScale
    property bool compactDetail: false
    property bool variantsExpanded: false
    property real sidebarWidth: 280
    readonly property var detail: hub.detail
    readonly property var runtimeInfo: hub.runtimes.find(row => row.key === hub.runtime) ?? ({})
    readonly property var selected: hub.variants.find(row => row.key === hub.selectedVariant) ?? ({})

    Accessible.name: qsTr("Models Hub")
    padding: 12 * uiScale
    onVisibleChanged: hub?.setActive(visible)
    Component.onCompleted: hub.setActive(visible)
    Component.onDestruction: hub?.setActive(false)
    Connections {
        target: pane.hub
        function onSelectionChanged() {
            pane.compactDetail = pane.hub.selectedKey.length > 0
            pane.variantsExpanded = false
        }
    }

    function submitSearch() {
        hub.search({
            text: searchField.text,
            sort: sortField.currentValue,
            architecture: architecture.currentIndex,
            operation: operation.currentValue,
            feature: feature.currentValue,
            input: inputModality.currentValue,
            output: outputModality.currentValue,
            uncensored: uncensored.currentIndex,
            abliterated: abliterated.currentIndex,
            downloads: minimum.text
        })
    }

    component HubText: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
    }

    component Heading: HubText {
        font.bold: true
        Accessible.role: Accessible.Heading
    }

    component Choice: ComboBox {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
    }

    component DetailFile: HubText {
        required property var file
        text: qsTr("%1 · %2 · %3").arg(file.name).arg(file.role).arg(file.size)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 8 * pane.uiScale

        Heading { text: qsTr("Models Hub") }

        TabBar {
            id: tabs
            objectName: "modelHubTabs"
            Layout.fillWidth: true
            currentIndex: pane.hub.tab
            onCurrentIndexChanged: {
                if (currentIndex >= 0 && currentIndex !== pane.hub.tab)
                    pane.hub.setTab(currentIndex)
            }
            TabButton { text: qsTr("Discover") }
            TabButton { text: qsTr("Installed") }
            TabButton { text: qsTr("Downloads") }
        }

        HubText {
            visible: text.length > 0
            text: pane.hub.error
        }

        ResizableSidebar {
            Layout.fillWidth: true
            Layout.fillHeight: true
            uiScale: pane.uiScale
            preferredWidth: pane.sidebarWidth
            singlePane: pane.compact
            showDetail: pane.compactDetail && pane.hub.selectedKey.length > 0
            onWidthAdjusted: width => pane.sidebarWidth = width

            sidebar: ColumnLayout {
                anchors.fill: parent

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: pane.hub.tab === ModelHubModel.Discover
                    spacing: 5 * pane.uiScale

                    Choice {
                        id: repository
                        objectName: "modelHubRepository"
                        Accessible.name: qsTr("Repository")
                        model: pane.hub.repositories
                        textRole: "name"
                        valueRole: "key"
                        currentIndex: indexOfValue(pane.hub.repository)
                        onActivated: {
                            searchField.clear()
                            architecture.currentIndex = 0
                            operation.currentIndex = 0
                            feature.currentIndex = 0
                            inputModality.currentIndex = 0
                            outputModality.currentIndex = 0
                            uncensored.currentIndex = 0
                            abliterated.currentIndex = 0
                            minimum.clear()
                            pane.hub.setRepository(currentValue)
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        TextField {
                            id: searchField
                            objectName: "modelHubSearch"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            visible: pane.hub.searchOptions.name ?? false
                            placeholderText: qsTr("Search models")
                            Accessible.name: placeholderText
                            maximumLength: 256
                            onAccepted: pane.submitSearch()
                        }
                        Button {
                            text: qsTr("Search")
                            enabled: pane.hub.repository.length > 0
                            onClicked: pane.submitSearch()
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Choice {
                            id: sortField
                            objectName: "modelHubSort"
                            Accessible.name: qsTr("Sort results")
                            visible: (pane.hub.searchOptions.sorts ?? []).length > 0
                            model: pane.hub.searchOptions.sorts ?? []
                            textRole: "label"
                            valueRole: "value"
                            onActivated: pane.submitSearch()
                        }
                        Button {
                            text: qsTr("Filters")
                            enabled: pane.hub.repository.length > 0
                            onClicked: filtersDialog.open()
                        }
                    }

                    CheckBox {
                        id: unsuitable
                        objectName: "modelHubUnsuitable"
                        Layout.fillWidth: true
                        text: qsTr("Show unsuitable")
                        checked: pane.hub.showUnsuitable
                        onToggled: pane.hub.showUnsuitable = checked
                    }

                    HubText {
                        visible: (pane.hub.searchStatus.partial ?? false) || (pane.hub.searchStatus.localFilters ?? false)
                        text: (pane.hub.searchStatus.partial ?? false) ? qsTr("Coverage limited to retrieved results.")
                            : qsTr("Some filters are applied locally to repository results.")
                    }
                    HubText {
                        visible: (pane.hub.searchStatus.hidden ?? 0) > 0
                        text: qsTr("%n unsuitable result(s) hidden", "", pane.hub.searchStatus.hidden ?? 0)
                    }
                    HubText {
                        visible: text.length > 0
                        text: pane.hub.searchStatus.error ?? ""
                    }
                }

                BusyIndicator {
                    Layout.alignment: Qt.AlignHCenter
                    visible: results.count === 0 && (pane.hub.tab === ModelHubModel.Discover
                        ? pane.hub.searchStatus.busy ?? false : pane.detail.loading ?? false)
                    running: visible
                    Accessible.name: qsTr("Loading models")
                }

                HubText {
                    visible: results.count === 0 && !(pane.hub.searchStatus.busy ?? false) && !(pane.detail.loading ?? false)
                    text: pane.hub.tab === ModelHubModel.Installed ? qsTr("No installed packages.")
                        : pane.hub.tab === ModelHubModel.Downloads ? qsTr("No download jobs.")
                        : pane.hub.repository.length ? qsTr("No matching models.") : qsTr("No model repository available.")
                }

                ListView {
                    id: results
                    objectName: "modelHubResults"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    model: pane.hub
                    clip: true
                    ScrollBar.vertical: ScrollBar { id: resultsBar }
                    delegate: Column {
                        id: resultRow
                        required property string rowKey
                        required property string rowLabel
                        required property string rowSubtitle
                        width: Math.max(0, results.width - (resultsBar.visible ? resultsBar.width : 0))

                        SidebarEntry {
                            width: resultRow.width
                            uiScale: pane.uiScale
                            label: resultRow.rowLabel
                            settingsVisible: false
                            showTooltip: true
                            selected: pane.hub.selectedKey === resultRow.rowKey
                            onActivated: {
                                pane.hub.select(resultRow.rowKey)
                                pane.compactDetail = true
                            }
                        }
                        Label {
                            width: parent.width
                            leftPadding: 8 * pane.uiScale
                            rightPadding: 8 * pane.uiScale
                            bottomPadding: 4 * pane.uiScale
                            text: resultRow.rowSubtitle
                            visible: text.length > 0
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                        }
                    }
                }

                Button {
                    Layout.fillWidth: true
                    text: (pane.hub.searchStatus.busy ?? false) ? qsTr("Loading…") : qsTr("Load more")
                    enabled: !(pane.hub.searchStatus.busy ?? false)
                    visible: pane.hub.tab === ModelHubModel.Discover && (pane.hub.searchStatus.more ?? false)
                    onClicked: pane.hub.more()
                }

                HubText {
                    visible: pane.hub.tab !== ModelHubModel.Discover && text.length > 0
                    text: pane.detail.snapshotError ?? ""
                }
            }

            detail: ScrollView {
                id: scroll
                objectName: "modelHubDetail"
                anchors.fill: parent
                clip: true
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                ColumnLayout {
                    width: scroll.availableWidth
                    spacing: 8 * pane.uiScale

                    Button {
                        visible: pane.compact
                        text: qsTr("Back to list")
                        icon.source: "icons/chevron-left.svg"
                        icon.width: 16 * pane.uiScale
                        icon.height: 16 * pane.uiScale
                        onClicked: pane.compactDetail = false
                    }
                    HubText {
                        visible: !pane.hub.selectedKey.length
                        text: pane.hub.tab === ModelHubModel.Downloads ? qsTr("Select a download to see its progress.")
                            : qsTr("Select a model to see its details.")
                    }
                    BusyIndicator {
                        visible: pane.detail.busy ?? false
                        running: visible
                        Accessible.name: qsTr("Loading model details")
                    }
                    Heading {
                        visible: text.length > 0
                        text: pane.detail.title ?? ""
                        font.pointSize: pane.font.pointSize * 1.25
                    }
                    HubText {
                        visible: text.length > 0
                        text: pane.detail.publisher ?? pane.detail.source ?? ""
                    }
                    HubText {
                        visible: text.length > 0
                        text: pane.detail.description ?? ""
                    }
                    HubText {
                        visible: text.length > 0
                        text: (pane.detail.facts ?? []).join("\n")
                    }
                    HubText {
                        visible: text.length > 0
                        text: pane.detail.revision ? qsTr("Revision %1").arg(pane.detail.revision) : ""
                    }
                    HubText {
                        visible: text.length > 0
                        text: pane.detail.error ?? ""
                    }
                    Button {
                        visible: pane.hub.tab === ModelHubModel.Discover && (pane.detail.error ?? "").length > 0
                        text: qsTr("Retry details")
                        onClicked: pane.hub.select(pane.hub.selectedKey)
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: pane.hub.tab === ModelHubModel.Discover && (pane.detail.title ?? "").length > 0
                        spacing: 6 * pane.uiScale

                        Heading { text: qsTr("Quantizations and variants") }
                        HubText {
                            visible: text.length > 0
                            text: pane.selected.label ? (pane.hub.selectedVariant === pane.hub.recommendedVariant
                                ? qsTr("Recommended · %1").arg(pane.selected.label)
                                : qsTr("Selected · %1").arg(pane.selected.label)) : ""
                        }
                        HubText {
                            visible: !(pane.detail.fitBusy ?? false) && !pane.hub.variants.length
                            text: (pane.detail.hiddenVariants ?? 0) > 0 ? qsTr("All variants are unsuitable for these assumptions.")
                                : qsTr("No installable variants are available.")
                        }
                        Button {
                            visible: pane.hub.variants.length > 1
                            text: pane.variantsExpanded ? qsTr("Hide variants") : qsTr("Show all variants (%1)").arg(pane.hub.variants.length)
                            onClicked: pane.variantsExpanded = !pane.variantsExpanded
                        }
                        Repeater {
                            model: pane.variantsExpanded ? pane.hub.variants : []
                            delegate: ItemDelegate {
                                id: variant
                                required property var modelData
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                highlighted: pane.hub.selectedVariant === modelData.key
                                text: qsTr("%1 · %2 · %3").arg(modelData.label).arg(modelData.size).arg(modelData.plan)
                                contentItem: Label {
                                    text: variant.text
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    color: variant.highlighted ? palette.highlightedText : palette.text
                                }
                                onClicked: pane.hub.selectVariant(modelData.key)
                            }
                        }
                        HubText {
                            visible: (pane.detail.hiddenVariants ?? 0) > 0
                            text: qsTr("%n unsuitable variant(s) hidden", "", pane.detail.hiddenVariants ?? 0)
                        }
                        Button {
                            visible: pane.compact && (pane.detail.hiddenVariants ?? 0) > 0
                            text: qsTr("Show unsuitable variants")
                            onClicked: pane.hub.showUnsuitable = true
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: pane.hub.tab !== ModelHubModel.Downloads && (pane.detail.title ?? "").length > 0

                        Heading { text: qsTr("Fit assumptions") }
                        HubText {
                            visible: !pane.hub.runtimes.length
                            text: qsTr("Fit unknown. No local fit runtime available.")
                        }
                        Choice {
                            visible: pane.hub.runtimes.length > 0
                            Accessible.name: qsTr("Runtime")
                            model: pane.hub.runtimes
                            textRole: "name"
                            valueRole: "key"
                            currentIndex: indexOfValue(pane.hub.runtime)
                            onActivated: pane.hub.setRuntime(currentValue)
                        }
                        Choice {
                            visible: pane.hub.runtimes.length > 0
                            Accessible.name: qsTr("Compute device")
                            model: pane.runtimeInfo.devices ?? []
                            textRole: "name"
                            valueRole: "key"
                            currentIndex: indexOfValue(pane.hub.device)
                            onActivated: pane.hub.setDevice(currentValue)
                        }
                        Repeater {
                            model: pane.runtimeInfo.parameters ?? []
                            delegate: ColumnLayout {
                                id: parameter
                                required property var modelData
                                readonly property var choices: modelData.schema["enum"]
                                    ?? (modelData.schema.type === "boolean" ? [true, false] : [])
                                Layout.fillWidth: true

                                HubText { text: parameter.modelData.label }
                                HubText {
                                    visible: text.length > 0
                                    text: parameter.modelData.description ?? ""
                                }
                                Choice {
                                    visible: parameter.choices.length > 0
                                    Accessible.name: parameter.modelData.label
                                    model: [qsTr("Runtime default"), ...parameter.choices.map(value => String(value))]
                                    currentIndex: {
                                        const value = pane.hub.workload[parameter.modelData.key]
                                        return value === undefined ? 0 : parameter.choices.indexOf(value) + 1
                                    }
                                    onActivated: pane.hub.setWorkload(parameter.modelData.key,
                                        currentIndex === 0 ? "" : parameter.choices[currentIndex - 1])
                                }
                                TextField {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    visible: !parameter.choices.length
                                    Accessible.name: parameter.modelData.label
                                    placeholderText: qsTr("Runtime default")
                                    text: String(pane.hub.workload[parameter.modelData.key] ?? "")
                                    onEditingFinished: pane.hub.setWorkload(parameter.modelData.key, text)
                                }
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: pane.detail.fit !== undefined

                        Heading {
                            text: (pane.detail.fitBusy ?? false) ? qsTr("Assessing fit…") : pane.detail.fit?.plan ?? ""
                        }
                        Repeater {
                            model: pane.detail.fit?.memory ?? []
                            delegate: RowLayout {
                                id: memoryRow
                                required property var modelData
                                Layout.fillWidth: true
                                ToolButton {
                                    enabled: false
                                    Accessible.ignored: true
                                    icon.source: "icons/" + memoryRow.modelData.icon + ".svg"
                                    icon.width: 18 * pane.uiScale
                                    icon.height: 18 * pane.uiScale
                                    icon.color: pane.palette.text
                                }
                                HubText {
                                    text: qsTr("%1 · %2").arg(memoryRow.modelData.label).arg(memoryRow.modelData.text)
                                    Accessible.name: text
                                }
                            }
                        }
                        HubText {
                            visible: text.length > 0
                            text: pane.detail.fit?.hybrid ?? ""
                        }
                        HubText {
                            visible: text.length > 0
                            text: pane.detail.fit?.device ? qsTr("Device · %1").arg(pane.detail.fit.device) : ""
                        }
                        HubText {
                            visible: text.length > 0
                            text: pane.detail.fit?.workload ? qsTr("Effective workload · %1").arg(pane.detail.fit.workload) : ""
                        }
                        HubText {
                            text: pane.detail.fit?.confidence ?? ""
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: pane.detail.files !== undefined
                        Heading { text: qsTr("Package files") }
                        HubText {
                            text: qsTr("%1 · Total %2").arg(pane.detail.format ?? "").arg(pane.detail.total ?? "")
                        }
                        Repeater {
                            model: pane.detail.files ?? []
                            delegate: DetailFile {
                                required property var modelData
                                file: modelData
                            }
                        }
                        Button {
                            objectName: "modelHubInstall"
                            visible: pane.hub.tab === ModelHubModel.Discover
                            enabled: !(pane.detail.installed ?? false) && !(pane.detail.actionBusy ?? false)
                            text: (pane.detail.installed ?? false) ? qsTr("Installed") : qsTr("Install…")
                            onClicked: {
                                confirmation.entry = pane.hub.selectedKey
                                confirmation.revision = pane.detail.revision ?? ""
                                confirmation.variant = pane.hub.selectedVariant
                                confirmation.summary = qsTr("%1 · %2\nTotal download size: %3").arg(pane.detail.title)
                                    .arg(pane.selected.label).arg(pane.detail.total)
                                confirmation.open()
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: (pane.detail.otherFiles ?? []).length > 0
                        Heading { text: qsTr("Other repository files") }
                        Repeater {
                            model: pane.detail.otherFiles ?? []
                            delegate: DetailFile {
                                required property var modelData
                                file: modelData
                            }
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: pane.hub.tab === ModelHubModel.Downloads && pane.detail.state !== undefined
                        Heading { text: qsTr("%1 · %2").arg(pane.detail.variant ?? "").arg(pane.detail.state ?? "") }
                        ProgressBar {
                            Layout.fillWidth: true
                            indeterminate: pane.detail.progress === undefined && (pane.detail.transferring ?? false)
                            value: pane.detail.progress ?? 0
                            visible: indeterminate || pane.detail.progress !== undefined
                            Accessible.name: qsTr("Download progress")
                        }
                        HubText {
                            text: pane.detail.remaining !== undefined
                                ? qsTr("%1 of %2 received · %3 remaining").arg(pane.detail.received).arg(pane.detail.total).arg(pane.detail.remaining)
                                : qsTr("%1 received").arg(pane.detail.received ?? "")
                        }
                        HubText {
                            visible: text.length > 0
                            text: pane.detail.verification ?? ""
                        }
                        HubText {
                            visible: text.length > 0
                            text: pane.detail.bindingError ?? ""
                        }
                        Flow {
                            Layout.fillWidth: true
                            spacing: 6 * pane.uiScale
                            Button {
                                visible: pane.detail.pause ?? false
                                enabled: !(pane.detail.actionBusy ?? false)
                                text: qsTr("Pause")
                                onClicked: pane.hub.controlDownload("pause")
                            }
                            Button {
                                visible: (pane.detail.resume ?? false) || (pane.detail.retry ?? false)
                                enabled: !(pane.detail.actionBusy ?? false)
                                text: (pane.detail.retry ?? false) ? qsTr("Retry") : qsTr("Resume")
                                onClicked: pane.hub.controlDownload("resume")
                            }
                            Button {
                                visible: pane.detail.cancel ?? false
                                enabled: !(pane.detail.actionBusy ?? false)
                                text: qsTr("Cancel download")
                                onClicked: pane.hub.controlDownload("cancel")
                            }
                        }
                    }
                }
            }
        }
    }

    Dialog {
        id: confirmation
        objectName: "modelHubInstallConfirmation"
        property string entry
        property string revision
        property string variant
        property string summary
        anchors.centerIn: parent
        width: Math.min(pane.width - 16 * pane.uiScale, 450 * pane.uiScale)
        title: qsTr("Install model package")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        Label {
            width: confirmation.availableWidth
            text: confirmation.summary
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        onAccepted: pane.hub.install(entry, revision, variant)
    }

    Dialog {
        id: filtersDialog
        objectName: "modelHubFilters"
        anchors.centerIn: parent
        width: Math.min(pane.width - 16 * pane.uiScale, 440 * pane.uiScale)
        height: Math.min(pane.height - 16 * pane.uiScale, 590 * pane.uiScale)
        title: qsTr("Discovery filters")
        modal: true
        standardButtons: Dialog.Apply | Dialog.Close
        onApplied: {
            pane.submitSearch()
            close()
        }

        contentItem: ScrollView {
            id: filterScroll
            clip: true
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                width: filterScroll.availableWidth
                spacing: 6 * pane.uiScale

                HubText { visible: operation.visible; text: qsTr("Operation") }
                Choice {
                    id: operation
                    visible: pane.hub.searchOptions.operation ?? false
                    Accessible.name: qsTr("Operation")
                    model: pane.hub.searchOptions.operations ?? []
                    textRole: "label"
                    valueRole: "value"
                }
                HubText { visible: inputModality.visible; text: qsTr("Input modality") }
                Choice {
                    id: inputModality
                    visible: pane.hub.searchOptions.modality ?? false
                    Accessible.name: qsTr("Input modality")
                    model: pane.hub.searchOptions.modalities ?? []
                    textRole: "label"
                    valueRole: "value"
                }
                HubText { visible: outputModality.visible; text: qsTr("Output modality") }
                Choice {
                    id: outputModality
                    visible: pane.hub.searchOptions.modality ?? false
                    Accessible.name: qsTr("Output modality")
                    model: pane.hub.searchOptions.modalities ?? []
                    textRole: "label"
                    valueRole: "value"
                }
                HubText { visible: feature.visible; text: qsTr("Capability") }
                Choice {
                    id: feature
                    visible: pane.hub.searchOptions.feature ?? false
                    Accessible.name: qsTr("Capability")
                    model: pane.hub.searchOptions.features ?? []
                    textRole: "label"
                    valueRole: "value"
                }
                HubText {
                    visible: (inputModality.currentIndex > 0 || outputModality.currentIndex > 0 || feature.currentIndex > 0)
                        && operation.currentIndex < 1
                    text: qsTr("Capability and modality filters apply to Generate when no operation is selected.")
                }
                HubText { visible: architecture.visible; text: qsTr("Architecture") }
                Choice {
                    id: architecture
                    visible: pane.hub.searchOptions.moe ?? false
                    Accessible.name: qsTr("Architecture")
                    model: [qsTr("Any architecture"), qsTr("Mixture of experts"), qsTr("Dense")]
                }
                HubText { visible: uncensored.visible; text: qsTr("Uncensored") }
                Choice {
                    id: uncensored
                    visible: pane.hub.searchOptions.alignment ?? false
                    Accessible.name: qsTr("Uncensored")
                    model: [qsTr("Any"), qsTr("Require"), qsTr("Exclude")]
                }
                HubText { visible: abliterated.visible; text: qsTr("Abliterated") }
                Choice {
                    id: abliterated
                    visible: pane.hub.searchOptions.alignment ?? false
                    Accessible.name: qsTr("Abliterated")
                    model: [qsTr("Any"), qsTr("Require"), qsTr("Exclude")]
                }
                HubText { visible: minimum.visible; text: qsTr("Minimum downloads") }
                TextField {
                    id: minimum
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    visible: pane.hub.searchOptions.downloads ?? false
                    Accessible.name: qsTr("Minimum downloads")
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: RegularExpressionValidator { regularExpression: /[0-9]{0,20}/ }
                    onAccepted: {
                        pane.submitSearch()
                        filtersDialog.close()
                    }
                }
            }
        }
    }
}
