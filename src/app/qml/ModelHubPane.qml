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
    onVisibleChanged: {
        hub?.setActive(visible)
        if (visible && discover && !compactDetail)
            Qt.callLater(focusSearch)
    }
    Component.onCompleted: {
        hub.setActive(visible)
        if (visible && discover)
            Qt.callLater(focusSearch)
    }
    Component.onDestruction: hub?.setActive(false)
    Connections {
        target: pane.hub
        function onSelectionChanged() {
            pane.compactDetail = pane.hub.selectedKey.length > 0
            pane.variantsExpanded = false
            technical.checked = false
            fileToggle.checked = false
            if (scroll.contentItem)
                scroll.contentItem.contentY = 0
        }
    }

    readonly property bool discover: hub.tab === ModelHubModel.Discover
    readonly property var rules: hub.searchOptions.rules ?? []
    readonly property var stateLabels: [qsTr("Ignored"), qsTr("Require"), qsTr("Deny")]
    property var applied: hub.defaultRules
    property var draft: ({})
    property var extras: ({ format: hub.defaultFormat })
    readonly property var chips: {
        const list = []
        for (const rule of rules) {
            const state = applied[rule.key]
            if (state)
                list.push({ key: rule.key, label: rule.group + " · " + rule.label, state: state })
        }
        if (extras.architecture)
            list.push({ key: "architecture", label: architecture.model[extras.architecture], state: 1 })
        for (const key of ["uncensored", "abliterated"]) {
            if (extras[key])
                list.push({ key: key, label: key === "uncensored" ? qsTr("Uncensored") : qsTr("Abliterated"), state: extras[key] })
        }
        if (extras.format && (hub.searchOptions.formats ?? []).includes(extras.format))
            list.push({ key: "format", label: extras.format.toUpperCase(), state: 1 })
        if (extras.downloads)
            list.push({ key: "downloads", label: qsTr("Downloads ≥ %1").arg(extras.downloads), state: 1 })
        return list
    }

    function focusSearch() {
        if (searchField.visible && !pane.restoring)
            searchField.forceActiveFocus()
    }
    function submitSearch() {
        hub.search(Object.assign({}, extras, { text: searchField.text, sort: sortField.currentValue, rules: applied }))
        results.positionViewAtBeginning()
    }
    function reset(defaults) {
        applied = defaults ? hub.defaultRules : {}
        extras = defaults ? { format: hub.defaultFormat } : {}
        if (defaults) {
            searchField.clear()
            sortField.currentIndex = 0
            hub.showUnsuitable = false
        }
        submitSearch()
        focusSearch()
    }
    property bool restoring: false
    function back() {
        restoring = true
        compactDetail = false
        if (discover)
            hub.select("")
        Qt.callLater(function() {
            pane.restoring = false
            if (results.currentItem)
                results.currentItem.restoreFocus()
            else
                pane.focusSearch()
        })
    }

    Shortcut {
        sequence: "Escape"
        enabled: pane.visible && pane.compactDetail && (pane.compact || pane.discover)
                 && !hardware.visible && !confirmation.visible && !filtersDialog.visible
        onActivated: pane.back()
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

        GridLayout {
            Layout.fillWidth: true
            columns: pane.compact ? 1 : 2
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
            Button {
                Layout.fillWidth: pane.compact
                Layout.maximumWidth: pane.compact ? pane.availableWidth : pane.availableWidth * 0.48
                readonly property var device: (pane.runtimeInfo.devices ?? []).find(d => d.key === pane.hub.device)
                text: [device?.name ?? qsTr("Hardware"), pane.runtimeInfo.ram ? qsTr("RAM %1").arg(pane.runtimeInfo.ram) : "",
                       device?.vram ? qsTr("VRAM %1").arg(device.vram) : ""].filter(Boolean).join(" · ")
                Accessible.name: qsTr("Hardware settings · %1").arg(text)
                onClicked: hardware.open()
            }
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
            singlePane: pane.compact || pane.discover
            showDetail: pane.compactDetail && pane.hub.selectedKey.length > 0
            onWidthAdjusted: width => pane.sidebarWidth = width

            sidebar: ColumnLayout {
                anchors.fill: parent

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: pane.hub.tab === ModelHubModel.Discover
                    spacing: 5 * pane.uiScale

                    GridLayout {
                        Layout.fillWidth: true
                        columns: pane.compact ? 1 : 2
                        RowLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 350 * pane.uiScale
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
                                onVisibleChanged: if (visible && !pane.restoring) Qt.callLater(pane.focusSearch)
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
                                id: repository
                                objectName: "modelHubRepository"
                                Accessible.name: qsTr("Repository")
                                model: pane.hub.repositories
                                textRole: "name"
                                valueRole: "key"
                                currentIndex: indexOfValue(pane.hub.repository)
                                onActivated: pane.hub.setRepository(currentValue)
                            }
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
                                text: qsTr("Filters (%1)").arg(pane.chips.length)
                                enabled: pane.hub.repository.length > 0
                                onClicked: filtersDialog.open()
                            }
                        }
                    }
                    ScrollView {
                        id: activeFilters
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.min(104 * pane.uiScale, chipFlow.implicitHeight)
                        contentWidth: availableWidth
                        contentHeight: chipFlow.implicitHeight
                        clip: true
                        Flow {
                            id: chipFlow
                            width: activeFilters.availableWidth
                            spacing: 4 * pane.uiScale
                            Button { text: qsTr("Reset"); onClicked: pane.reset(true) }
                            Button { text: qsTr("Clear all"); onClicked: pane.reset(false) }
                            CheckBox {
                                id: unsuitable
                                objectName: "modelHubUnsuitable"

                                text: qsTr("Show unsuitable")
                                checked: pane.hub.showUnsuitable
                                onToggled: pane.hub.showUnsuitable = checked
                            }
                            Repeater {
                                model: pane.chips
                                delegate: Button {
                                    required property var modelData
                                    width: Math.min(implicitWidth, chipFlow.width)
                                    text: (modelData.state === 1 ? "✓ " : "⊘ ") + modelData.label + " ×"
                                    Accessible.name: qsTr("Remove %1 · %2").arg(modelData.label).arg(pane.stateLabels[modelData.state])
                                    onClicked: {
                                        const update = {}
                                        update[modelData.key] = ["format", "downloads"].includes(modelData.key) ? "" : 0
                                        if (pane.applied[modelData.key])
                                            pane.applied = Object.assign({}, pane.applied, update)
                                        else
                                            pane.extras = Object.assign({}, pane.extras, update)
                                        pane.submitSearch()
                                    }
                                }
                            }
                        }
                    }
                    Button {
                        visible: !!pane.hub.searchStatus.error
                        text: qsTr("Retry")
                        onClicked: pane.hub.retrySearch()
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
                    visible: results.count === 0 && !pane.hub.searchStatus.error && !(pane.hub.searchStatus.busy ?? false) && !(pane.detail.loading ?? false)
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
                    cacheBuffer: 180 * pane.uiScale
                    footer: HubText {
                        width: results.width
                        readonly property bool loading: pane.discover && results.count > 0 && !!pane.hub.searchStatus.busy
                        height: loading ? implicitHeight : 0
                        visible: loading
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Loading more models…")
                    }
                    spacing: 6 * pane.uiScale
                    delegate: Column {
                        id: resultRow
                        required property string rowKey
                        required property string rowLabel
                        required property string rowSubtitle
                        width: Math.max(0, results.width - (resultsBar.visible ? resultsBar.width : 0))

                        required property var rowCard
                        required property int index
                        readonly property string observed: pane.discover && pane.visible ? rowKey : ""
                        property string previous: ""
                        onObservedChanged: {
                            if (previous)
                                pane.hub.preview(previous, false)
                            previous = observed
                            if (observed)
                                pane.hub.preview(observed, true)
                        }
                        Component.onDestruction: if (previous) pane.hub?.preview(previous, false)
                        function restoreFocus() { if (pane.discover) card.forceActiveFocus(Qt.TabFocusReason); else forceActiveFocus() }
                        ItemDelegate {
                            id: card
                            visible: pane.discover
                            width: resultRow.width
                            padding: 10 * pane.uiScale
                            readonly property var info: resultRow.rowCard ?? ({})
                            readonly property var choices: info.choices ?? []
                            property string chosen: ""
                            readonly property int choice: Math.max(0, choices.findIndex(item => item.variant === chosen))
                            readonly property var variant: choices[choice] ?? ({})
                            Accessible.name: resultRow.rowLabel
                            Accessible.description: info.evidence ?? ""
                            Keys.onReturnPressed: click()
                            onClicked: {
                                results.currentIndex = resultRow.index
                                pane.hub.select(resultRow.rowKey)
                                if (variant.variant)
                                    pane.hub.selectVariant(variant.variant)
                                backButton.forceActiveFocus()
                            }
                            background: Rectangle {
                                color: card.hovered ? pane.palette.alternateBase : pane.palette.base
                                border.color: card.visualFocus ? pane.palette.highlight : pane.palette.mid
                                border.width: card.visualFocus ? 2 : 1
                                radius: Themes.cornerRadius * pane.uiScale
                            }
                            contentItem: GridLayout {
                                columns: pane.compact ? 1 : 2
                                columnSpacing: 12 * pane.uiScale
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 3 * pane.uiScale
                                    RowLayout {
                                        Label {
                                            padding: 6 * pane.uiScale
                                            font.bold: true
                                            textFormat: Text.PlainText
                                            text: (card.info.publisher || resultRow.rowLabel).slice(0, 2).toUpperCase()
                                            background: Rectangle {
                                                color: pane.palette.button
                                                radius: Themes.cornerRadius * pane.uiScale
                                            }
                                        }
                                        ColumnLayout {
                                            spacing: 0
                                            Heading {
                                                font.pointSize: pane.font.pointSize * 1.12
                                                text: resultRow.rowLabel
                                                maximumLineCount: 2
                                                elide: Text.ElideRight
                                            }
                                            HubText {
                                                text: card.info.publisher ?? ""
                                                visible: !!text
                                                opacity: 0.8
                                            }
                                        }
                                        ToolButton {
                                            id: infoButton
                                            visible: !!card.info.evidence
                                            icon.source: "icons/info.svg"
                                            icon.width: 18 * pane.uiScale
                                            icon.height: 18 * pane.uiScale
                                            Accessible.name: qsTr("Model information for %1").arg(resultRow.rowLabel)
                                            Accessible.description: card.info.evidence ?? ""
                                            onClicked: infoTimeout.restart()
                                            onVisibleChanged: if (!visible) infoTimeout.stop()
                                            Timer { id: infoTimeout; interval: 6000 }
                                            RoundedToolTip {
                                                uiScale: pane.uiScale
                                                visible: infoButton.visible && (infoButton.hovered || infoButton.pressed || infoTimeout.running)
                                                text: card.info.evidence ?? ""
                                            }
                                        }
                                        ToolButton {
                                            id: browserButton
                                            visible: !pane.compact && !!card.info.browser
                                            text: "↗"
                                            Accessible.name: qsTr("Open in Browser")
                                            RoundedToolTip {
                                                uiScale: pane.uiScale
                                                visible: browserButton.hovered || browserButton.visualFocus
                                                text: browserButton.Accessible.name
                                            }
                                            onClicked: pane.hub.openBrowser(resultRow.rowKey)
                                        }
                                    }
                                    HubText {
                                        text: card.info.description ?? ""
                                        visible: !!text
                                        maximumLineCount: 2
                                        elide: Text.ElideRight
                                    }
                                    Heading { text: card.info.badges ?? ""; visible: !!text }
                                    HubText {
                                        text: card.info.stats ?? ""
                                        visible: !!text
                                        opacity: 0.85
                                    }
                                }
                                ColumnLayout {
                                    Layout.preferredWidth: 225 * pane.uiScale
                                    Layout.maximumWidth: pane.compact ? card.availableWidth : 225 * pane.uiScale
                                    Layout.fillWidth: pane.compact
                                    spacing: 3 * pane.uiScale
                                    HubText {
                                        visible: !card.choices.length
                                        text: card.info.reason || qsTr("Checking variants…")
                                    }
                                    Choice {
                                        id: variantChoice
                                        visible: card.choices.length > 1
                                        model: card.choices
                                        textRole: "name"
                                        Accessible.name: qsTr("Variant · %1").arg(resultRow.rowLabel)
                                        displayText: (currentIndex === 0 && card.variant.possible ? "★ " : "") + currentText
                                        RoundedToolTip {
                                            uiScale: pane.uiScale
                                            visible: variantChoice.hovered || variantChoice.visualFocus
                                            text: qsTr("★ Recommended variant")
                                        }
                                        onActivated: card.chosen = card.choices[currentIndex].variant
                                        currentIndex: card.choice < card.choices.length ? card.choice : 0
                                    }
                                    Heading { visible: card.choices.length === 1; text: card.variant.name ?? "" }
                                    HubText {
                                        visible: !!card.variant.size
                                        text: [card.variant.size, card.variant.plan].join(" · ")
                                        HoverHandler { id: planHover }
                                        RoundedToolTip {
                                            uiScale: pane.uiScale
                                            visible: planHover.hovered
                                            text: card.variant.tooltip ?? ""
                                        }
                                    }
                                    RowLayout {
                                        visible: !!card.variant.size
                                        Repeater {
                                            model: ["ram", "vram"]
                                            delegate: RowLayout {
                                                id: usage
                                                required property string modelData
                                                ToolButton {
                                                    id: memoryButton
                                                    padding: 2 * pane.uiScale
                                                    icon.source: "icons/" + usage.modelData + ".svg"
                                                    icon.width: 16 * pane.uiScale
                                                    icon.height: 16 * pane.uiScale
                                                    focusPolicy: Qt.NoFocus
                                                    Accessible.name: usage.modelData.toUpperCase()
                                                    RoundedToolTip {
                                                        uiScale: pane.uiScale
                                                        visible: memoryButton.hovered
                                                        text: usage.modelData.toUpperCase() + "\n" + (card.variant.tooltip ?? "")
                                                    }
                                                }
                                                HubText { text: card.variant[usage.modelData] ?? "?" }
                                            }
                                        }
                                    }
                                    Button {
                                        id: downloadButton
                                        Layout.fillWidth: true
                                        visible: !!card.variant.variant
                                        enabled: !!card.variant.action || (!!card.variant.possible && !pane.detail.actionBusy)
                                        text: card.variant.action || qsTr("Download")
                                        Accessible.description: card.variant.tooltip ?? ""
                                        RoundedToolTip {
                                            uiScale: pane.uiScale
                                            visible: downloadButton.hovered || downloadButton.visualFocus
                                            text: card.variant.tooltip ?? ""
                                        }
                                        onClicked: {
                                            if (card.variant.action) {
                                                pane.hub.followPackage(resultRow.rowKey, card.variant.variant)
                                                return
                                            }
                                            confirmation.entry = resultRow.rowKey
                                            confirmation.revision = card.info.revision
                                            confirmation.variant = card.variant.variant
                                            confirmation.summary = qsTr("%1 · %2\nTotal download size: %3")
                                                .arg(resultRow.rowLabel).arg(card.variant.variant).arg(card.variant.size)
                                            confirmation.open()
                                        }
                                    }
                                }
                            }
                        }
                        SidebarEntry {
                            visible: !pane.discover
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
                            visible: !pane.discover && text.length > 0
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                        }
                    }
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
                        id: backButton
                        visible: pane.compact || pane.discover
                        text: qsTr("Back to list")
                        icon.source: "icons/chevron-left.svg"
                        icon.width: 16 * pane.uiScale
                        icon.height: 16 * pane.uiScale
                        onClicked: pane.back()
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

                    Button {
                        visible: !!pane.detail.browser
                        text: "↗ " + qsTr("Open in Browser")
                        onClicked: pane.hub.openBrowser(pane.hub.selectedKey)
                    }
                    Button {
                        id: technical
                        visible: !!pane.detail.revision
                        checkable: true
                        text: qsTr("Technical details")
                    }
                    HubText {
                        visible: technical.checked
                        text: [qsTr("Revision %1").arg(pane.detail.revision ?? ""), ...(pane.detail.technical ?? [])].join("\n")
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
                                : pane.detail.restricted ? qsTr("Access is restricted. Check your repository credentials.")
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
                            visible: (pane.detail.hiddenVariants ?? 0) > 0
                            text: qsTr("Show unsuitable variants")
                            onClicked: pane.hub.showUnsuitable = true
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
                        visible: pane.detail.files !== undefined || !!pane.detail.otherFiles?.length

                        Button {
                            id: fileToggle
                            checkable: true
                            text: qsTr("Repository files (%1)").arg((pane.detail.files ?? []).length + (pane.detail.otherFiles ?? []).length)
                        }
                        HubText {
                            visible: !!pane.detail.total
                            text: qsTr("%1 · Total %2").arg(pane.detail.format ?? "").arg(pane.detail.total ?? "")
                        }
                        Button {
                            objectName: "modelHubInstall"
                            visible: pane.discover && !!pane.hub.selectedVariant
                            enabled: !!pane.detail.action || (!!pane.detail.possible && !pane.detail.fitBusy && !pane.detail.actionBusy)
                            text: pane.detail.action || qsTr("Download…")
                            onClicked: {
                                if (pane.detail.action) {
                                    pane.hub.followPackage(pane.hub.selectedKey, pane.hub.selectedVariant)
                                    return
                                }
                                confirmation.entry = pane.hub.selectedKey
                                confirmation.revision = pane.detail.revision ?? ""
                                confirmation.variant = pane.hub.selectedVariant
                                confirmation.summary = qsTr("%1 · %2\nTotal download size: %3").arg(pane.detail.title)
                                    .arg(pane.selected.label).arg(pane.detail.total)
                                confirmation.open()
                            }
                        }
                    }

                    ListView {
                        visible: fileToggle.checked
                        Layout.fillWidth: true
                        Layout.preferredHeight: 200 * pane.uiScale
                        clip: true
                        model: visible ? [...(pane.detail.files ?? []), ...(pane.detail.otherFiles ?? [])] : []
                        ScrollBar.vertical: ScrollBar {}
                        delegate: DetailFile {
                            required property var modelData
                            width: ListView.view.width
                            file: modelData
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
            text: confirmation.summary + "\n" + qsTr("Revision %1").arg(confirmation.revision)
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        onAccepted: pane.hub.install(entry, revision, variant)
    }

    Dialog {
        id: hardware
        anchors.centerIn: parent
        width: Math.min(pane.width - 16 * pane.uiScale, 450 * pane.uiScale)
        height: Math.min(pane.height - 16 * pane.uiScale, 520 * pane.uiScale)
        title: qsTr("Hardware and workload")
        modal: true
        standardButtons: Dialog.Close
        contentItem: ScrollView {
            id: settingsScroll
            clip: true
            contentWidth: availableWidth
            ColumnLayout {
                width: settingsScroll.availableWidth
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
                CheckBox { id: advanced; text: qsTr("Advanced") }
                Repeater {
                    model: pane.runtimeInfo.parameters ?? []
                    delegate: ColumnLayout {
                        id: parameter
                        visible: modelData.key === "context" || advanced.checked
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
        }
    }

    Dialog {
        id: filtersDialog
        objectName: "modelHubFilters"
        anchors.centerIn: parent
        width: Math.min(pane.width - 16 * pane.uiScale, 440 * pane.uiScale)
        height: Math.min(pane.height - 16 * pane.uiScale, 590 * pane.uiScale)
        title: qsTr("Discovery filters")
        modal: true
        standardButtons: Dialog.Apply | Dialog.Cancel
        onAboutToShow: {
            pane.draft = Object.assign({}, pane.applied)
            architecture.currentIndex = pane.extras.architecture || 0
            uncensored.currentIndex = pane.extras.uncensored || 0
            abliterated.currentIndex = pane.extras.abliterated || 0
            format.currentIndex = Math.max(0, format.model.indexOf(pane.extras.format))
            minimum.text = pane.extras.downloads || ""
        }
        onApplied: {
            pane.applied = pane.draft
            pane.extras = { architecture: architecture.currentIndex, uncensored: uncensored.currentIndex,
                            abliterated: abliterated.currentIndex, downloads: minimum.text,
                            format: format.currentIndex > 0 ? format.currentText : "" }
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

                Repeater {
                    model: pane.rules
                    delegate: ColumnLayout {
                        id: rule
                        required property int index
                        required property var modelData
                        readonly property int selected: pane.draft[modelData.key] ?? 0
                        readonly property var order: [1, 0, 2]
                        readonly property real segment: Math.min(74 * pane.uiScale, filterScroll.availableWidth / 4.5)
                        Layout.fillWidth: true
                        spacing: 2 * pane.uiScale
                        RowLayout {
                            visible: !rule.index || pane.rules[rule.index - 1].group !== rule.modelData.group
                            Heading { text: rule.modelData.group }
                            Repeater {
                                model: rule.order
                                delegate: HubText {
                                    required property int modelData
                                    Layout.fillWidth: false
                                    Layout.preferredWidth: rule.segment
                                    horizontalAlignment: Text.AlignHCenter
                                    text: pane.stateLabels[modelData]
                                }
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            HubText { text: rule.modelData.label }
                            Repeater {
                                id: segments
                                model: rule.order
                                delegate: ToolButton {
                                    id: segmentButton
                                    required property int modelData
                                    required property int index
                                    Layout.preferredWidth: rule.segment
                                    text: ["−", "✓", "⊘"][modelData]
                                    readonly property bool selectedState: rule.selected === modelData
                                    activeFocusOnTab: selectedState
                                    Accessible.role: Accessible.RadioButton
                                    Accessible.checkable: true
                                    Accessible.checked: selectedState
                                    Accessible.name: qsTr("%1 · %2 · %3").arg(rule.modelData.group)
                                        .arg(rule.modelData.label).arg(pane.stateLabels[modelData])
                                    RoundedToolTip {
                                        uiScale: pane.uiScale
                                        visible: segmentButton.hovered || segmentButton.visualFocus
                                        text: segmentButton.Accessible.name
                                    }
                                    Keys.onLeftPressed: segments.itemAt((index + 2) % 3).forceActiveFocus(Qt.TabFocusReason)
                                    Keys.onRightPressed: segments.itemAt((index + 1) % 3).forceActiveFocus(Qt.TabFocusReason)
                                    onClicked: {
                                        const next = Object.assign({}, pane.draft)
                                        next[rule.modelData.key] = modelData
                                        pane.draft = next
                                    }
                                    contentItem: Label {
                                        text: segmentButton.text
                                        horizontalAlignment: Text.AlignHCenter
                                        font.bold: segmentButton.selectedState
                                        color: segmentButton.selectedState ? palette.highlightedText : palette.buttonText
                                    }
                                    background: Rectangle {
                                        radius: Themes.cornerRadius * pane.uiScale
                                        color: segmentButton.selectedState ? pane.palette.highlight
                                             : segmentButton.hovered ? pane.palette.alternateBase : pane.palette.button
                                        border.color: segmentButton.visualFocus ? pane.palette.text : pane.palette.mid
                                        border.width: segmentButton.visualFocus ? 2 : 1
                                    }
                                }
                            }
                        }
                    }
                }
                HubText { visible: format.visible; text: qsTr("Format") }
                Choice {
                    id: format
                    model: [qsTr("Any format"), ...(pane.hub.searchOptions.formats ?? [])]
                    visible: count > 1
                    Accessible.name: qsTr("Format")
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
                }
            }
        }
    }
}
