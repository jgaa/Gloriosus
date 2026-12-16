pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Controls.Basic as Basic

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
            evidenceToggle.checked = false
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
        if (extras.minSize)
            list.push({ key: "minSize", label: qsTr("Size ≥ %1 GiB").arg(extras.minSize), state: 1 })
        if (extras.maxSize)
            list.push({ key: "maxSize", label: qsTr("Size ≤ %1 GiB").arg(extras.maxSize), state: 1 })
        if (extras.downloads)
            list.push({ key: "downloads", label: qsTr("Downloads ≥ %1").arg(extras.downloads), state: 1 })
        return list
    }

    function focusSearch() {
        if (searchField.visible && !pane.restoring)
            searchField.forceActiveFocus()
    }
    function submitSearch() {
        debounce.stop()
        hub.search(Object.assign({}, extras, { text: searchField.text, sort: sortField.currentValue, rules: applied }))
        results.positionViewAtBeginning()
    }
    function reset() {
        applied = hub.defaultRules
        extras = { format: hub.defaultFormat }
        searchField.clear()
        sortField.currentIndex = 0
        hub.showUnsuitable = false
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

    component PublisherTile: Label {
        id: tile
        required property var info
        Layout.alignment: Qt.AlignTop
        Layout.topMargin: 3 * pane.uiScale
        Layout.preferredWidth: 60 * pane.uiScale
        Layout.preferredHeight: 60 * pane.uiScale
        font.weight: Font.DemiBold
        font.pointSize: pane.font.pointSize * 1.75
        fontSizeMode: Text.Fit
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        textFormat: Text.PlainText
        text: tile.info.initials ?? ""
        Accessible.ignored: true
        color: Themes.avatarText
        background: Rectangle {
            radius: Themes.cornerRadius ? (Themes.cornerRadius + 10) * pane.uiScale : 0
            color: Themes.avatarColor(tile.info.avatar ?? 0, pane.palette.base)
        }
    }

    component Surface: Rectangle {
        property bool selected: false
        property bool over: false
        property bool focused: false
        color: Qt.tint(pane.palette.base, Qt.alpha(pane.palette.highlight, selected ? 0.11 : over ? 0.045 : 0))
        border.color: focused || selected ? pane.palette.highlight : Qt.tint(color, Qt.alpha(pane.palette.text, 0.15))
        border.width: (focused ? 2 : 1) * pane.uiScale
        radius: Themes.cornerRadius ? (Themes.cornerRadius + 7) * pane.uiScale : 0
    }

    component Section: Basic.Control {
        default property alias elements: sectionBody.data
        implicitHeight: sectionBody.implicitHeight + topPadding + bottomPadding
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        padding: 16 * pane.uiScale
        background: Surface {}
        contentItem: ColumnLayout {
            id: sectionBody
            spacing: 9 * pane.uiScale
        }
    }

    component Disclosure: FlatAction {
        Layout.maximumWidth: Math.max(0, scroll.availableWidth - 32 * pane.uiScale)
        checkable: true
        icon.source: checked ? "icons/down.svg" : "icons/chevron-right.svg"
        icon.width: 16 * pane.uiScale
        icon.height: 16 * pane.uiScale
        font.weight: Font.DemiBold
    }

    component TransferBar: Basic.ProgressBar {
        id: transfer
        required property var summary
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        indeterminate: transfer.summary.progress === undefined && !!transfer.summary.transferring
        value: transfer.summary.progress ?? 0
        visible: indeterminate || transfer.summary.progress !== undefined
        Accessible.name: qsTr("Download progress")
        padding: 0
        background: Rectangle {
            implicitHeight: 7 * pane.uiScale
            radius: height / 2
            color: Qt.alpha(pane.palette.text, 0.12)
        }
        contentItem: Item {
            implicitHeight: 7 * pane.uiScale
            Rectangle {
                height: parent.height
                width: parent.width * (transfer.indeterminate ? 0.28 : transfer.position)
                radius: height / 2
                color: pane.palette.highlight
                property real offset: 0
                x: transfer.indeterminate ? offset * (parent.width - width) : 0
                SequentialAnimation on offset {
                    running: transfer.visible && transfer.indeterminate
                    loops: Animation.Infinite
                    NumberAnimation { to: 1; duration: 850; easing.type: Easing.InOutSine }
                    NumberAnimation { to: 0; duration: 850; easing.type: Easing.InOutSine }
                }
            }
        }
    }

    component FactList: Flow {
        id: factList
        required property var facts
        property string evidence
        property bool statistics: false
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.preferredHeight: implicitHeight
        visible: facts.length > 0
        spacing: (statistics ? 12 : 7) * pane.uiScale
        Repeater {
            model: factList.facts
            delegate: HubBadge {
                required property var modelData
                uiScale: pane.uiScale
                fact: modelData
                statistic: factList.statistics
                hint: modelData.tip || factList.evidence
                width: Math.min(implicitWidth, factList.width)
            }
        }
    }

    readonly property real radius: Themes.cornerRadius ? (Themes.cornerRadius + 3) * uiScale : 0
    readonly property color outline: Qt.tint(palette.base, Qt.alpha(palette.text, 0.22))
    readonly property color accent: palette.highlight
    readonly property var deviceInfo: (runtimeInfo.devices ?? []).find(d =>
        d.key === (pane.hub.device || pane.runtimeInfo.defaultDevice || ""))

    component FlatAction: Basic.ToolButton {
        id: flat
        padding: 5 * pane.uiScale
        spacing: 6 * pane.uiScale
        background: Rectangle {
            radius: pane.radius
            color: flat.hovered || flat.down ? Qt.alpha(pane.palette.highlight, 0.13) : "transparent"
            border.width: flat.visualFocus ? pane.uiScale : 0
            border.color: pane.palette.highlight
        }
    }

    component ActionIcon: FlatAction {
        id: actionIcon
        required property string glyph
        property string hint: Accessible.name
        property bool infoOnly: false
        padding: 3 * pane.uiScale
        icon.source: "icons/" + glyph + ".svg"
        icon.width: 17 * pane.uiScale
        icon.height: 17 * pane.uiScale
        icon.color: palette.text
        onClicked: if (infoOnly) linger.restart()
        onVisibleChanged: if (!visible) linger.stop()
        Timer { id: linger; interval: 6000 }
        RoundedToolTip {
            uiScale: pane.uiScale
            visible: actionIcon.visible && !!text &&
                     (actionIcon.hovered || actionIcon.pressed || linger.running || (!actionIcon.infoOnly && actionIcon.visualFocus))
            text: actionIcon.hint
        }
    }

    component HubTab: Basic.TabButton {
        id: hubTab
        width: Math.min(implicitWidth, tabs.availableWidth / 3)
        horizontalPadding: (pane.compact ? 3 : 15) * pane.uiScale
        verticalPadding: 10 * pane.uiScale
        contentItem: Label {
            text: hubTab.text
            color: hubTab.checked ? pane.accent : pane.palette.windowText
            font.weight: hubTab.checked ? Font.DemiBold : Font.Normal
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
        }
        background: Rectangle {
            color: hubTab.hovered ? Qt.alpha(pane.palette.highlight, 0.09) : "transparent"
            border.width: hubTab.visualFocus ? pane.uiScale : 0
            border.color: pane.palette.highlight
            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 3 * pane.uiScale
                color: pane.palette.highlight
                visible: hubTab.checked
            }
        }
        RoundedToolTip {
            uiScale: pane.uiScale
            visible: hubTab.hovered || hubTab.visualFocus
            text: hubTab.text
        }
    }

    component HubButton: Basic.Button {
        id: button
        property bool primary: false
        spacing: 7 * pane.uiScale
        horizontalPadding: 14 * pane.uiScale
        verticalPadding: 6 * pane.uiScale
        icon.width: 17 * pane.uiScale
        icon.height: 17 * pane.uiScale
        icon.color: primary ? palette.highlightedText : palette.text
        palette.buttonText: primary ? pane.palette.highlightedText : pane.palette.text
        background: Rectangle {
            implicitHeight: (button.primary ? 36 : 40) * pane.uiScale
            radius: pane.radius
            color: button.primary ? pane.palette.highlight : pane.palette.base
            border.color: button.visualFocus ? pane.palette.text : button.primary ? color : pane.outline
            border.width: (button.visualFocus ? 2 : 1) * pane.uiScale
            Rectangle {
                anchors.fill: parent
                radius: parent.radius
                color: Qt.alpha(button.icon.color, button.down ? 0.15 : button.hovered ? 0.07 : 0)
            }
        }
        opacity: enabled ? 1 : 0.55
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10 * pane.uiScale

        GridLayout {
            Layout.fillWidth: true
            columns: pane.compact ? 1 : 2
            rowSpacing: 2 * pane.uiScale
            Basic.TabBar {
                id: tabs
                objectName: "modelHubTabs"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 0
                background: null
                currentIndex: pane.hub.tab
                onCurrentIndexChanged: {
                    if (currentIndex >= 0 && currentIndex !== pane.hub.tab)
                        pane.hub.setTab(currentIndex)
                }
                HubTab { text: qsTr("Discover") }
                HubTab { text: qsTr("Installed") }
                HubTab { text: qsTr("Downloads") }
            }
            RowLayout {
                Layout.maximumWidth: pane.compact ? pane.availableWidth : pane.availableWidth * 0.46
                Layout.alignment: Qt.AlignRight
                spacing: 9 * pane.uiScale
                FlatAction {
                    id: summary
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    icon.source: "icons/processor.svg"
                    icon.width: 19 * pane.uiScale
                    icon.height: 19 * pane.uiScale
                    text: [pane.deviceInfo?.key === "cpu" ? qsTr("CPU only") : pane.deviceInfo?.name ?? qsTr("Hardware"),
                           pane.runtimeInfo.ram ? qsTr("%1 RAM").arg(pane.runtimeInfo.ram) : "",
                           pane.deviceInfo?.vram ? qsTr("%1 VRAM").arg(pane.deviceInfo.vram) : ""].filter(Boolean).join(" · ")
                    Accessible.name: qsTr("Hardware settings · %1").arg(text)
                    onClicked: hardware.open()
                    RoundedToolTip {
                        uiScale: pane.uiScale
                        visible: summary.hovered || summary.visualFocus
                        text: summary.Accessible.name
                    }
                }
                Rectangle { implicitWidth: pane.uiScale; implicitHeight: 21 * pane.uiScale; color: pane.outline }
                ActionIcon {
                    glyph: "gear"
                    icon.width: 21 * pane.uiScale
                    icon.height: 21 * pane.uiScale
                    Accessible.name: qsTr("Hardware settings")
                    onClicked: hardware.open()
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: -10 * pane.uiScale
            implicitHeight: pane.uiScale
            color: pane.outline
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
                    spacing: 12 * pane.uiScale

                    GridLayout {
                        Layout.fillWidth: true
                        columns: pane.compact ? 1 : 2
                        columnSpacing: 12 * pane.uiScale
                        rowSpacing: 6 * pane.uiScale
                        Basic.TextField {
                            id: searchField
                            objectName: "modelHubSearch"
                            Layout.fillWidth: true
                            Layout.preferredWidth: 410 * pane.uiScale
                            Layout.minimumWidth: 0
                            leftPadding: 40 * pane.uiScale
                            visible: pane.hub.searchOptions.name ?? false
                            placeholderText: qsTr("Search models")
                            Accessible.name: placeholderText
                            maximumLength: 256
                            onAccepted: pane.submitSearch()
                            onTextEdited: debounce.restart()
                            onVisibleChanged: if (visible && !pane.restoring) Qt.callLater(pane.focusSearch)
                            Timer {
                                id: debounce
                                interval: 350
                                onTriggered: if (pane.discover && pane.visible && !pane.compactDetail) pane.submitSearch()
                            }
                            background: Rectangle {
                                implicitHeight: 40 * pane.uiScale
                                color: pane.palette.base
                                border.width: (searchField.activeFocus ? 2 : 1) * pane.uiScale
                                border.color: searchField.activeFocus ? pane.palette.highlight : pane.outline
                                radius: pane.radius
                                HubIcon {
                                    anchors.left: parent.left
                                    anchors.leftMargin: 12 * pane.uiScale
                                    anchors.verticalCenter: parent.verticalCenter
                                    uiScale: pane.uiScale
                                    extent: 20
                                    glyph: "search"
                                }
                            }
                        }
                        GridLayout {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 550 * pane.uiScale
                            Layout.minimumWidth: 0
                            columns: pane.availableWidth < 390 * pane.uiScale ? 2 : 3
                            columnSpacing: 12 * pane.uiScale
                            HubSelector {
                                id: repository
                                uiScale: pane.uiScale
                                Layout.preferredWidth: 180 * pane.uiScale
                                objectName: "modelHubRepository"
                                Accessible.name: qsTr("Repository")
                                model: pane.hub.repositories
                                textRole: "name"
                                valueRole: "key"
                                currentIndex: indexOfValue(pane.hub.repository)
                                onActivated: pane.hub.setRepository(currentValue)
                            }
                            HubSelector {
                                uiScale: pane.uiScale
                                Layout.preferredWidth: 180 * pane.uiScale
                                visible: pane.hub.purposes.length > 1
                                Accessible.name: qsTr("Intended use")
                                model: pane.hub.purposes
                                textRole: "label"
                                valueRole: "value"
                                currentIndex: indexOfValue(pane.hub.purpose)
                                onActivated: pane.hub.setPurpose(currentValue)
                            }
                            HubSelector {
                                id: sortField
                                uiScale: pane.uiScale
                                Layout.preferredWidth: 190 * pane.uiScale
                                objectName: "modelHubSort"
                                Accessible.name: qsTr("Sort results")
                                visible: (pane.hub.searchOptions.sorts ?? []).length > 0
                                model: pane.hub.searchOptions.sorts ?? []
                                textRole: "label"
                                valueRole: "value"
                                onActivated: pane.submitSearch()
                            }
                            HubButton {
                                id: filtersButton
                                Layout.minimumWidth: 0
                                Layout.fillWidth: true
                                Layout.preferredWidth: 140 * pane.uiScale
                                icon.source: "icons/filters.svg"
                                text: qsTr("Filters (%1)").arg(pane.chips.length)
                                enabled: pane.hub.repository.length > 0 && pane.hub.purpose.length > 0
                                onClicked: filtersDialog.open()
                                Accessible.description: [pane.hub.searchStatus.localFilters
                                    ? qsTr("Some filters are applied locally to repository results.") : "",
                                    pane.hub.searchStatus.partial ? qsTr("Coverage is limited to results returned within the selected discovery scope.") : ""]
                                    .filter(Boolean).join("\n")
                                RoundedToolTip {
                                    uiScale: pane.uiScale
                                    visible: filtersButton.hovered || filtersButton.visualFocus
                                    text: [filtersButton.text, filtersButton.Accessible.description].filter(Boolean).join("\n")
                                }
                            }
                        }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columns: pane.compact ? 1 : 2
                        ScrollView {
                            id: activeFilters
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            Layout.preferredHeight: Math.min(94 * pane.uiScale, chipFlow.implicitHeight)
                            contentWidth: availableWidth
                            contentHeight: chipFlow.implicitHeight
                            clip: true
                            Flow {
                                id: chipFlow
                                width: activeFilters.availableWidth
                                spacing: 7 * pane.uiScale
                                Repeater {
                                    model: pane.chips
                                    delegate: Basic.Button {
                                        id: chip
                                        required property var modelData
                                        width: Math.min(implicitWidth, chipFlow.width)
                                        horizontalPadding: 10 * pane.uiScale
                                        verticalPadding: 5 * pane.uiScale
                                        text: modelData.label
                                        Accessible.name: qsTr("Remove %1 · %2").arg(modelData.label).arg(pane.stateLabels[modelData.state])
                                        background: Rectangle {
                                            radius: height / 2
                                            color: Qt.tint(pane.palette.base, Qt.alpha(pane.palette.highlight, chip.hovered ? 0.24 : 0.15))
                                            border.width: chip.visualFocus ? pane.uiScale : 0
                                            border.color: pane.palette.highlight
                                        }
                                        contentItem: RowLayout {
                                            spacing: 5 * pane.uiScale
                                            HubIcon { uiScale: pane.uiScale; glyph: chip.modelData.state === 1 ? "check" : "deny"; extent: 14 }
                                            Label { Layout.minimumWidth: 0; Layout.fillWidth: true; text: chip.text; elide: Text.ElideRight }
                                            HubIcon { uiScale: pane.uiScale; glyph: "cancel"; extent: 14 }
                                        }
                                        RoundedToolTip {
                                            uiScale: pane.uiScale
                                            visible: chip.hovered || chip.visualFocus
                                            text: chip.Accessible.name
                                        }
                                        onClicked: {
                                            const update = {}
                                            update[modelData.key] = ["format", "downloads", "minSize", "maxSize"].includes(modelData.key) ? "" : 0
                                            if (pane.applied[modelData.key])
                                                pane.applied = Object.assign({}, pane.applied, update)
                                            else
                                                pane.extras = Object.assign({}, pane.extras, update)
                                            pane.submitSearch()
                                        }
                                    }
                                }
                                FlatAction {
                                    text: qsTr("Reset")
                                    palette.buttonText: pane.accent
                                    onClicked: pane.reset()
                                }
                            }
                        }
                        Basic.Switch {
                            id: unsuitable
                            objectName: "modelHubUnsuitable"
                            Layout.alignment: Qt.AlignRight
                            Layout.maximumWidth: pane.availableWidth * (pane.compact ? 1 : 0.41)
                            readonly property int hiddenCount: pane.hub.searchStatus.hidden ?? 0
                            text: hiddenCount ? qsTr("Show unsuitable (%n hidden)", "", hiddenCount) : qsTr("Show unsuitable")
                            padding: 4 * pane.uiScale
                            spacing: 10 * pane.uiScale
                            indicator: Rectangle {
                                implicitWidth: 40 * pane.uiScale
                                implicitHeight: 22 * pane.uiScale
                                x: unsuitable.leftPadding
                                anchors.verticalCenter: parent.verticalCenter
                                radius: height / 2
                                color: unsuitable.checked ? pane.palette.highlight : Qt.alpha(pane.palette.windowText, 0.3)
                                border.width: unsuitable.visualFocus ? 2 * pane.uiScale : 0
                                border.color: pane.palette.windowText
                                Rectangle {
                                    width: 16 * pane.uiScale
                                    height: width
                                    radius: width / 2
                                    anchors.verticalCenter: parent.verticalCenter
                                    x: 3 * pane.uiScale + unsuitable.visualPosition * (parent.width - width - 6 * pane.uiScale)
                                    color: unsuitable.checked ? pane.palette.highlightedText : pane.palette.base
                                }
                            }
                            contentItem: Label {
                                leftPadding: unsuitable.indicator.width + unsuitable.spacing
                                text: unsuitable.text
                                wrapMode: Text.Wrap
                                verticalAlignment: Text.AlignVCenter
                            }
                            checked: pane.hub.showUnsuitable
                            onToggled: pane.hub.showUnsuitable = checked
                            RoundedToolTip {
                                uiScale: pane.uiScale
                                visible: unsuitable.hovered || unsuitable.visualFocus
                                text: unsuitable.text + "\n" + qsTr("Include incompatible and over-budget results within the selected purpose.")
                            }
                        }
                    }
                    Button {
                        visible: !!pane.hub.searchStatus.error || !!pane.hub.searchStatus.retryInspection
                        text: qsTr("Retry")
                        onClicked: pane.hub.retrySearch()
                    }
                    HubText {
                        visible: text.length > 0
                        text: pane.hub.searchStatus.error ?? ""
                    }
                }

                Button {
                    visible: pane.discover && !!pane.hub.searchStatus.more && !pane.hub.searchStatus.busy
                        && !pane.hub.searchStatus.error
                    text: qsTr("Load more")
                    onClicked: pane.hub.loadMore()
                }

                BusyIndicator {
                    Layout.alignment: Qt.AlignHCenter
                    visible: results.count === 0 && (pane.hub.tab === ModelHubModel.Discover
                        ? pane.hub.searchStatus.busy ?? false : pane.detail.loading ?? false)
                    running: visible
                    Accessible.name: pane.discover && pane.hub.searchStatus.checking
                        ? qsTr("Checking variant sizes") : qsTr("Loading models")
                }

                HubText {
                    horizontalAlignment: Text.AlignHCenter
                    visible: pane.discover && results.count === 0 && !!pane.hub.searchStatus.checking
                    text: qsTr("Checking variant sizes… %n checked", "", pane.hub.searchStatus.checked ?? 0)
                }

                HubText {
                    visible: results.count === 0 && !pane.hub.searchStatus.error && !(pane.hub.searchStatus.busy ?? false) && !(pane.detail.loading ?? false)
                    text: pane.hub.tab === ModelHubModel.Installed ? qsTr("No installed packages.")
                        : pane.hub.tab === ModelHubModel.Downloads ? qsTr("No download jobs.")
                        : !pane.hub.purpose.length ? qsTr("This build has no runtime integration for model discovery.")
                        : (pane.hub.searchStatus.hidden ?? 0) > 0
                            ? qsTr("Turn on Show unsuitable to see the excluded models.")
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
                        text: pane.hub.searchStatus.checking ? qsTr("Checking variant sizes…")
                            : qsTr("Loading more models…")
                    }
                    spacing: 12 * pane.uiScale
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
                        function restoreFocus() { if (pane.discover) card.forceActiveFocus(Qt.TabFocusReason); else libraryRow.forceActiveFocus(Qt.TabFocusReason) }
                        Basic.ItemDelegate {
                            id: card
                            visible: pane.discover
                            width: resultRow.width
                            padding: 16 * pane.uiScale
                            verticalPadding: 13 * pane.uiScale
                            implicitHeight: Math.max(148 * pane.uiScale, implicitContentHeight + topPadding + bottomPadding)
                            readonly property var info: resultRow.rowCard ?? ({})
                            readonly property var choices: info.choices ?? []
                            property string chosen: ""
                            readonly property int choice: Math.max(0, choices.findIndex(item => item.variant === (chosen || info.activeVariant)))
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
                            background: Surface {
                                over: card.hovered
                                focused: card.visualFocus
                            }
                            contentItem: GridLayout {
                                columns: pane.compact ? 1 : 3
                                columnSpacing: 16 * pane.uiScale
                                rowSpacing: 10 * pane.uiScale
                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    Layout.alignment: Qt.AlignTop
                                    spacing: 16 * pane.uiScale
                                    PublisherTile {
                                        visible: card.width > 370 * pane.uiScale
                                        info: card.info
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: 4 * pane.uiScale
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 6 * pane.uiScale
                                            Label {
                                                Layout.minimumWidth: 0
                                                Layout.maximumWidth: implicitWidth
                                                Layout.fillWidth: true
                                                font.pointSize: pane.font.pointSize * 1.27
                                                font.weight: Font.DemiBold
                                                textFormat: Text.PlainText
                                                text: card.info.title || resultRow.rowLabel
                                                elide: Text.ElideRight
                                                HoverHandler { id: titleHover }
                                                RoundedToolTip {
                                                    uiScale: pane.uiScale
                                                    visible: titleHover.hovered
                                                    text: resultRow.rowKey
                                                }
                                            }
                                            ActionIcon {
                                                glyph: "info"
                                                infoOnly: true
                                                Accessible.name: qsTr("Model information for %1").arg(resultRow.rowLabel)
                                                Accessible.description: hint
                                                hint: card.info.evidence || resultRow.rowKey
                                            }
                                            ActionIcon {
                                                visible: !!card.info.browser
                                                glyph: "external"
                                                Accessible.name: qsTr("Open in Browser")
                                                onClicked: pane.hub.openBrowser(resultRow.rowKey)
                                            }
                                            Item { Layout.fillWidth: true; Layout.preferredWidth: 0 }
                                        }
                                        HubText {
                                            text: card.info.publisher ?? ""
                                            visible: !!text
                                            maximumLineCount: 1
                                            elide: Text.ElideRight
                                            opacity: 0.74
                                        }
                                        HubText {
                                            text: card.info.description ?? ""
                                            visible: !!text
                                            maximumLineCount: 2
                                            elide: Text.ElideRight
                                        }
                                        FactList {
                                            facts: card.info.badges ?? []
                                            evidence: card.info.evidence ?? ""
                                        }
                                        FactList {
                                            facts: card.info.stats ?? []
                                            statistics: true
                                            Layout.topMargin: 3 * pane.uiScale
                                        }
                                    }
                                }
                                Rectangle {
                                    visible: !pane.compact
                                    Layout.fillHeight: true
                                    implicitWidth: pane.uiScale
                                    color: pane.outline
                                }
                                ColumnLayout {
                                    Layout.preferredWidth: 254 * pane.uiScale
                                    Layout.maximumWidth: pane.compact ? card.availableWidth : 254 * pane.uiScale
                                    Layout.minimumWidth: 0
                                    Layout.fillWidth: pane.compact
                                    Layout.alignment: Qt.AlignVCenter
                                    spacing: 9 * pane.uiScale
                                    HubText {
                                        visible: text.length > 0
                                        text: card.choices.length ? card.variant.quickFit ?? ""
                                            : card.info.reason || card.info.quickFit || ""
                                        horizontalAlignment: Text.AlignHCenter
                                    }
                                    HubSelector {
                                        id: variantChoice
                                        uiScale: pane.uiScale
                                        Layout.preferredHeight: Math.max(33 * pane.uiScale, implicitContentHeight + verticalPadding * 2)
                                        visible: card.choices.length > 0
                                        model: card.choices
                                        textRole: "display"
                                        recommended: card.variant.recommended ?? false
                                        hint: [card.variant.display, recommended ? qsTr("Recommended variant") : "", card.variant.variant]
                                            .filter(Boolean).join("\n")
                                        Accessible.name: qsTr("Variant · %1").arg(resultRow.rowLabel)
                                        Accessible.description: hint
                                        onActivated: card.chosen = card.choices[currentIndex].variant
                                        currentIndex: card.choice < card.choices.length ? card.choice : 0
                                    }
                                    Flow {
                                        id: compatibility
                                        readonly property bool split: indicatorList.count === 2 &&
                                            (indicatorList.itemAt(0)?.implicitWidth ?? Infinity) +
                                            (indicatorList.itemAt(1)?.implicitWidth ?? Infinity) + spacing <= width
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        Layout.preferredHeight: implicitHeight
                                        visible: !!card.variant.variant
                                        spacing: 5 * pane.uiScale
                                        Repeater {
                                            id: indicatorList
                                            model: card.variant.indicators ?? []
                                            delegate: HubBadge {
                                                required property var modelData
                                                uiScale: pane.uiScale
                                                fact: modelData
                                                hint: fact.icon.toUpperCase() + "\n" + (card.variant.tooltip ?? "")
                                                required property int index
                                                width: !compatibility.split ? compatibility.width
                                                    : index === 0 ? implicitWidth
                                                    : compatibility.width - compatibility.spacing - indicatorList.itemAt(0).implicitWidth
                                            }
                                        }
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        visible: card.variant.tab === ModelHubModel.Downloads
                                        spacing: 4 * pane.uiScale
                                        FlatAction {
                                            id: jobState
                                            Layout.minimumWidth: 0
                                            Layout.fillWidth: true
                                            text: card.variant.action ?? ""
                                            Accessible.name: qsTr("Open download · %1").arg(text)
                                            contentItem: ColumnLayout {
                                                Label {
                                                    Layout.fillWidth: true
                                                    Layout.minimumWidth: 0
                                                    text: jobState.text + (card.variant.progress !== undefined
                                                        ? " " + Math.round(100 * card.variant.progress) + "%" : "")
                                                    elide: Text.ElideRight
                                                }
                                                ProgressBar {
                                                    Layout.fillWidth: true
                                                    Layout.minimumWidth: 0
                                                    indeterminate: card.variant.progress === undefined && !!card.variant.pause
                                                    value: card.variant.progress ?? 0
                                                }
                                            }
                                            onClicked: pane.hub.followPackage(resultRow.rowKey, card.variant.variant)
                                        }
                                        ActionIcon {
                                            visible: !!card.variant.pause || !!card.variant.resume || !!card.variant.retry
                                            enabled: !pane.detail.actionBusy
                                            glyph: card.variant.pause ? "pause" : card.variant.retry ? "refresh" : "play"
                                            Accessible.name: card.variant.pause ? qsTr("Pause") : card.variant.retry ? qsTr("Retry") : qsTr("Resume")
                                            onClicked: pane.hub.controlCardDownload(card.variant.target, card.variant.pause ? "pause" : "resume")
                                        }
                                        ActionIcon {
                                            visible: !!card.variant.cancel
                                            enabled: !pane.detail.actionBusy
                                            glyph: "cancel"
                                            Accessible.name: qsTr("Cancel download")
                                            onClicked: pane.hub.controlCardDownload(card.variant.target, "cancel")
                                        }
                                    }
                                    HubButton {
                                        Layout.fillWidth: true
                                        visible: !card.variant.action && !card.variant.indicators?.length
                                        text: qsTr("Review variants")
                                        onClicked: card.click()
                                    }
                                    HubButton {
                                        id: downloadButton
                                        primary: !card.variant.action
                                        icon.source: primary ? "icons/download.svg" : "icons/check.svg"
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        visible: !!card.variant.variant && (!!card.variant.action || !!card.variant.indicators?.length)
                                            && card.variant.tab !== ModelHubModel.Downloads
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
                                            confirmation.risk = card.variant.risk ?? ""
                                            confirmation.open()
                                        }
                                    }
                                }
                            }
                        }
                        Basic.ItemDelegate {
                            id: libraryRow
                            visible: !pane.discover
                            width: resultRow.width
                            padding: Math.min(13 * pane.uiScale, width * 0.08)
                            readonly property var summary: resultRow.rowCard ?? ({})
                            highlighted: pane.hub.selectedKey === resultRow.rowKey
                            Accessible.name: resultRow.rowLabel
                            Accessible.description: [resultRow.rowSubtitle, libraryRow.summary.state].filter(Boolean).join(" · ")
                            Keys.onReturnPressed: click()
                            onClicked: {
                                results.currentIndex = resultRow.index
                                pane.hub.select(resultRow.rowKey)
                                pane.compactDetail = true
                                if (pane.compact)
                                    backButton.forceActiveFocus()
                            }
                            background: Surface {
                                id: librarySurface
                                selected: libraryRow.highlighted
                                over: libraryRow.hovered
                                focused: libraryRow.visualFocus
                            }
                            contentItem: ColumnLayout {
                                spacing: 7 * pane.uiScale
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8 * pane.uiScale
                                    HubIcon {
                                        visible: libraryRow.width > 160 * pane.uiScale
                                        uiScale: pane.uiScale
                                        glyph: pane.hub.tab === ModelHubModel.Installed ? "models" : "download"
                                        extent: 19
                                    }
                                    Heading {
                                        text: resultRow.rowLabel
                                        maximumLineCount: 2
                                        elide: Text.ElideRight
                                    }
                                    ActionIcon {
                                        id: deleteAction
                                        objectName: "modelHubDeleteDownload"
                                        visible: !!libraryRow.summary.deleteKey
                                        enabled: !pane.detail.actionBusy
                                        glyph: "trash"
                                        Accessible.name: qsTr("Delete downloaded model %1").arg(resultRow.rowLabel)
                                        onClicked: {
                                            deleteConfirmation.packageKey = libraryRow.summary.deleteKey
                                            deleteConfirmation.description = resultRow.rowLabel + "\n" + resultRow.rowSubtitle
                                            deleteConfirmation.open()
                                        }
                                    }
                                }
                                HubText {
                                    visible: !!text
                                    text: resultRow.rowSubtitle
                                    maximumLineCount: 2
                                    elide: Text.ElideRight
                                    opacity: 0.75
                                    font.pointSize: pane.font.pointSize * 0.93
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    HubText {
                                        text: libraryRow.summary.state ?? ""
                                        font.weight: Font.DemiBold
                                        color: libraryRow.summary.tone >= 0
                                            ? Themes.statusColor(libraryRow.summary.tone, librarySurface.color) : pane.palette.text
                                    }
                                    Label {
                                        visible: libraryRow.summary.progress !== undefined && libraryRow.width > 155 * pane.uiScale
                                        text: Math.round((libraryRow.summary.progress ?? 0) * 100) + "%"
                                    }
                                }
                                TransferBar { summary: libraryRow.summary }
                            }
                            RoundedToolTip {
                                uiScale: pane.uiScale
                                visible: libraryRow.visible && !deleteAction.hovered && !deleteAction.visualFocus
                                    && (libraryRow.hovered || libraryRow.visualFocus)
                                text: resultRow.rowLabel + "\n" + libraryRow.Accessible.description
                            }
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
                    spacing: 12 * pane.uiScale

                    FlatAction {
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
                    Section {
                        visible: !!pane.detail.title || !!pane.detail.browser || !!pane.detail.error
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 14 * pane.uiScale
                            PublisherTile {
                                visible: !!pane.detail.presentation && scroll.availableWidth > 330 * pane.uiScale
                                info: pane.detail.presentation ?? ({})
                            }
                            HubIcon {
                                visible: !pane.discover && scroll.availableWidth > 260 * pane.uiScale
                                uiScale: pane.uiScale
                                glyph: pane.hub.tab === ModelHubModel.Installed ? "models" : "download"
                                extent: 30
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 4 * pane.uiScale
                                Heading {
                                    text: pane.detail.title ?? ""
                                    font.pointSize: pane.font.pointSize * 1.27
                                }
                                HubText {
                                    visible: !!text
                                    text: pane.detail.publisher || pane.detail.source || pane.detail.variant || ""
                                    opacity: 0.76
                                }
                            }
                        }
                        HubText {
                            visible: !!text
                            text: pane.detail.description ?? ""
                        }
                        FactList {
                            facts: pane.detail.presentation?.badges ?? []
                            evidence: pane.detail.presentation?.evidence ?? ""
                        }
                        FactList {
                            facts: pane.detail.presentation?.stats ?? []
                            statistics: true
                        }
                        HubText {
                            visible: !pane.discover && !!text
                            text: (pane.detail.facts ?? []).join(" · ")
                            color: pane.detail.available === undefined ? pane.palette.text
                                : Themes.statusColor(pane.detail.available ? StatusMessages.Success : StatusMessages.Error, pane.palette.base)
                        }
                        FlatAction {
                            visible: !!pane.detail.browser
                            Layout.maximumWidth: Math.max(0, scroll.availableWidth - 32 * pane.uiScale)
                            icon.source: "icons/external.svg"
                            icon.width: 17 * pane.uiScale
                            icon.height: 17 * pane.uiScale
                            text: qsTr("Open in Browser")
                            onClicked: pane.hub.openBrowser(pane.hub.selectedKey)
                        }
                        Disclosure {
                            id: evidenceToggle
                            visible: pane.discover && !!pane.detail.facts?.length
                            text: qsTr("Capabilities and evidence")
                        }
                        HubText {
                            visible: evidenceToggle.visible && evidenceToggle.checked
                            text: (pane.detail.facts ?? []).join("\n")
                        }
                        Disclosure {
                            id: technical
                            visible: !!pane.detail.revision
                            text: qsTr("Technical details")
                        }
                        HubText {
                            visible: technical.visible && technical.checked
                            text: [qsTr("Revision %1").arg(pane.detail.revision ?? ""), ...(pane.detail.technical ?? [])].join("\n")
                        }
                        HubText {
                            visible: !!text
                            text: pane.detail.error ?? ""
                            color: Themes.statusColor(StatusMessages.Error, pane.palette.base)
                        }
                        HubButton {
                            visible: pane.discover && !!pane.detail.error
                            text: qsTr("Retry details")
                            onClicked: pane.hub.select(pane.hub.selectedKey)
                        }
                    }

                    Section {
                        visible: pane.hub.tab === ModelHubModel.Discover && (pane.detail.title ?? "").length > 0

                        Heading { text: qsTr("Quantizations and variants") }
                        GridLayout {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            columns: scroll.availableWidth < 570 * pane.uiScale ? 1 : 2
                            columnSpacing: 12 * pane.uiScale
                            rowSpacing: 9 * pane.uiScale
                            HubSelector {
                                Layout.preferredWidth: 390 * pane.uiScale
                                uiScale: pane.uiScale
                                visible: pane.hub.variants.length > 0
                                model: pane.hub.variants
                                textRole: "label"
                                valueRole: "key"
                                currentIndex: pane.hub.variants.findIndex(item => item.key === pane.hub.selectedVariant)
                                displayText: [pane.selected.label, pane.selected.size].filter(Boolean).join(" · ")
                                recommended: !!pane.hub.selectedVariant && pane.hub.selectedVariant === pane.hub.recommendedVariant
                                hint: recommended ? qsTr("Recommended · %1").arg(displayText) : displayText
                                Accessible.name: qsTr("Variant")
                                Accessible.description: hint
                                onActivated: pane.hub.selectVariant(currentValue)
                            }
                            HubButton {
                                Layout.fillWidth: true
                                visible: pane.discover && !!pane.detail.canVerify
                                enabled: !pane.detail.fitBusy && !pane.detail.actionBusy
                                text: pane.detail.fitBusy ? qsTr("Verifying fit…")
                                    : pane.detail.checkedFit ? qsTr("Verify fit again") : qsTr("Verify fit")
                                objectName: "modelHubVerifyFit"
                                onClicked: pane.hub.verifyFit()
                            }
                            HubButton {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                Layout.preferredWidth: 235 * pane.uiScale
                                Layout.maximumWidth: 270 * pane.uiScale
                                primary: !pane.detail.action
                                icon.source: primary ? "icons/download.svg" : "icons/chevron-right.svg"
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
                                    confirmation.risk = pane.detail.risk ?? ""
                                    confirmation.open()
                                }
                            }
                        }
                        HubText {
                            visible: !(pane.detail.fitBusy ?? false) && !pane.hub.variants.length
                            text: (pane.detail.hiddenVariants ?? 0) > 0 ? qsTr("All variants are unsuitable for these assumptions.")
                                : pane.detail.restricted ? qsTr("Access is restricted. Check your repository credentials.")
                                : qsTr("No installable variants are available.")
                        }
                        FlatAction {
                            Layout.maximumWidth: Math.max(0, scroll.availableWidth - 32 * pane.uiScale)
                            visible: pane.hub.variants.length > 1
                            text: pane.variantsExpanded ? qsTr("Hide variants") : qsTr("Show all variants (%1)").arg(pane.hub.variants.length)
                            onClicked: pane.variantsExpanded = !pane.variantsExpanded
                        }
                        Repeater {
                            model: pane.variantsExpanded ? pane.hub.variants : []
                            delegate: Basic.ItemDelegate {
                                id: variant
                                required property var modelData
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                padding: 10 * pane.uiScale
                                background: Surface {
                                    selected: variant.highlighted
                                    over: variant.hovered
                                    focused: variant.visualFocus
                                }
                                highlighted: pane.hub.selectedVariant === modelData.key
                                text: qsTr("%1 · %2 · %3").arg(modelData.label).arg(modelData.size).arg(modelData.plan)
                                contentItem: Label {
                                    text: variant.text
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    color: pane.palette.text
                                }
                                onClicked: pane.hub.selectVariant(modelData.key)
                            }
                        }
                        HubText {
                            visible: (pane.detail.hiddenVariants ?? 0) > 0
                            text: qsTr("%n unsuitable variant(s) hidden", "", pane.detail.hiddenVariants ?? 0)
                        }
                        FlatAction {
                            visible: (pane.detail.hiddenVariants ?? 0) > 0
                            Layout.maximumWidth: Math.max(0, scroll.availableWidth - 32 * pane.uiScale)
                            text: qsTr("Show unsuitable variants")
                            onClicked: pane.hub.showUnsuitable = true
                        }
                    }

                    Section {
                        visible: pane.detail.fit !== undefined || !!pane.detail.quickFit || !!pane.detail.fitBusy

                        Heading {
                            text: pane.detail.fitBusy ? qsTr("Assessing fit…") : pane.detail.fit?.plan ?? pane.detail.quickFit ?? ""
                        }
                        HubText {
                            visible: !!pane.detail.quickFit && !pane.detail.fitBusy
                            text: qsTr("The quick estimate uses package size. Verify fit checks the selected variant’s GGUF metadata against your device and workload.")
                        }
                        Repeater {
                            model: pane.detail.fit?.memory ?? []
                            delegate: HubBadge {
                                required property var modelData
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                uiScale: pane.uiScale
                                fact: ({ icon: modelData.icon, tone: modelData.tone,
                                         text: qsTr("%1 · %2").arg(modelData.label).arg(modelData.text) })
                                hint: pane.detail.fit?.confidence ?? ""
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

                    Section {
                        visible: pane.detail.files !== undefined || !!pane.detail.otherFiles?.length

                        Disclosure {
                            id: fileToggle
                            text: qsTr("Repository files (%1)").arg((pane.detail.files ?? []).length + (pane.detail.otherFiles ?? []).length)
                        }
                        HubText {
                            visible: !!pane.detail.total
                            text: qsTr("%1 · Total %2").arg(pane.detail.format ?? "").arg(pane.detail.total ?? "")
                        }
                        ListView {
                            visible: fileToggle.checked && fileToggle.visible
                            Layout.fillWidth: true
                            Layout.preferredHeight: 200 * pane.uiScale
                            spacing: 6 * pane.uiScale
                            clip: true
                            model: visible ? [...(pane.detail.files ?? []), ...(pane.detail.otherFiles ?? [])] : []
                            ScrollBar.vertical: ScrollBar { id: fileBar }
                            delegate: DetailFile {
                                required property var modelData
                                width: Math.max(0, ListView.view.width - fileBar.width)
                                file: modelData
                            }
                        }
                    }
                    Section {
                        visible: pane.hub.tab === ModelHubModel.Downloads && pane.detail.state !== undefined
                        RowLayout {
                            Layout.fillWidth: true
                            Heading {
                                text: pane.detail.state ?? ""
                                color: pane.detail.tone >= 0 ? Themes.statusColor(pane.detail.tone, pane.palette.base) : pane.palette.text
                            }
                            Label {
                                visible: pane.detail.progress !== undefined
                                font.weight: Font.DemiBold
                                text: Math.round((pane.detail.progress ?? 0) * 100) + "%"
                            }
                        }
                        TransferBar { summary: pane.detail }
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
                            HubButton {
                                width: Math.min(implicitWidth, parent.width)
                                primary: true
                                icon.source: "icons/pause.svg"
                                visible: pane.detail.pause ?? false
                                enabled: !(pane.detail.actionBusy ?? false)
                                text: qsTr("Pause")
                                onClicked: pane.hub.controlDownload("pause")
                            }
                            HubButton {
                                width: Math.min(implicitWidth, parent.width)
                                primary: true
                                icon.source: pane.detail.retry ? "icons/refresh.svg" : "icons/play.svg"
                                visible: (pane.detail.resume ?? false) || (pane.detail.retry ?? false)
                                enabled: !(pane.detail.actionBusy ?? false)
                                text: (pane.detail.retry ?? false) ? qsTr("Retry") : qsTr("Resume")
                                onClicked: pane.hub.controlDownload("resume")
                            }
                            HubButton {
                                width: Math.min(implicitWidth, parent.width)
                                primary: false
                                icon.source: "icons/cancel.svg"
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
        id: deleteConfirmation
        objectName: "modelHubDeleteConfirmation"
        property string packageKey
        property string description
        anchors.centerIn: parent
        width: Math.min(pane.width - 16 * pane.uiScale, 450 * pane.uiScale)
        title: qsTr("Delete downloaded model?")
        modal: true
        standardButtons: Dialog.Yes | Dialog.Cancel
        contentItem: Label {
            text: deleteConfirmation.description + "\n\n" +
                  qsTr("This permanently deletes the downloaded files and removes the model from this profile.")
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        onAccepted: pane.hub.deleteDownload(packageKey)
    }

    Dialog {
        id: confirmation
        objectName: "modelHubInstallConfirmation"
        property string entry
        property string revision
        property string variant
        property string summary
        property string risk
        onOpened: riskAcknowledgement.checked = false
        anchors.centerIn: parent
        width: Math.min(pane.width - 16 * pane.uiScale, 450 * pane.uiScale)
        title: qsTr("Install model package")
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        Binding {
            target: confirmation.standardButton(Dialog.Ok)
            property: "enabled"
            when: target !== null
            value: !confirmation.risk.length || riskAcknowledgement.checked
        }
        contentItem: ColumnLayout {
            Label {
                Layout.fillWidth: true
                text: [confirmation.summary, qsTr("Revision %1").arg(confirmation.revision),
                       confirmation.risk].filter(Boolean).join("\n")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            CheckBox {
                id: riskAcknowledgement
                visible: !!confirmation.risk.length
                text: qsTr("I understand the model may fail to load")
            }
        }
        onAccepted: pane.hub.install(entry, revision, variant, riskAcknowledgement.checked)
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
                        readonly property bool budget: modelData.key === "ram_budget_gib" || modelData.key === "vram_budget_gib"
                        visible: budget ? modelData.key === "ram_budget_gib" || (!!pane.deviceInfo && pane.deviceInfo.key !== "cpu")
                                        : modelData.key === "context" || advanced.checked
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
                            inputMethodHints: Qt.ImhFormattedNumbersOnly
                            text: {
                                const value = pane.hub.workload[parameter.modelData.key]
                                if (value === undefined)
                                    return ""
                                return parameter.budget ? Number(value).toLocaleString(Qt.locale(), "g", 12) : String(value)
                            }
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
            minSize.text = pane.extras.minSize || ""
            maxSize.text = pane.extras.maxSize || ""
        }
        onApplied: {
            if (sizeError.text) {
                minSize.forceActiveFocus()
                return
            }
            pane.applied = pane.draft
            pane.extras = { architecture: architecture.currentIndex, uncensored: uncensored.currentIndex,
                            abliterated: abliterated.currentIndex, downloads: minimum.text,
                            minSize: minSize.text.trim(), maxSize: maxSize.text.trim(),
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

                Button {
                    text: qsTr("Clear all")
                    onClicked: {
                        pane.draft = {}
                        architecture.currentIndex = 0
                        uncensored.currentIndex = 0
                        abliterated.currentIndex = 0
                        format.currentIndex = 0
                        minimum.clear()
                        minSize.clear()
                        maxSize.clear()
                    }
                }
                Heading { text: qsTr("Model size (GiB)") }
                GridLayout {
                    Layout.fillWidth: true
                    columns: filterScroll.availableWidth < 260 * pane.uiScale ? 1 : 2
                    columnSpacing: 8 * pane.uiScale
                    TextField {
                        id: minSize
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        placeholderText: qsTr("Minimum")
                        Accessible.name: qsTr("Minimum model size in GiB")
                        inputMethodHints: Qt.ImhFormattedNumbersOnly
                    }
                    TextField {
                        id: maxSize
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        placeholderText: qsTr("Maximum")
                        Accessible.name: qsTr("Maximum model size in GiB")
                        inputMethodHints: Qt.ImhFormattedNumbersOnly
                    }
                }
                HubText {
                    id: sizeError
                    visible: !!text
                    text: pane.hub.sizeRangeError(minSize.text, maxSize.text)
                    color: Themes.statusColor(StatusMessages.Error, pane.palette.window)
                }
                HubText {
                    text: qsTr("Leave either limit blank for no bound. Only variants with a known total download size can match a size limit.")
                    font.pointSize: pane.font.pointSize * 0.9
                }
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
