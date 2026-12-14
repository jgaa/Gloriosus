pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: pane
    required property real uiScale
    required property SearchModel searchModel
    signal proxyRequested(string id)
    signal sidebarWidthAdjusted(real width)

    property real sidebarWidth: 250

    property string selectedId: ""
    property var saved: ({})
    property bool adding: false
    readonly property var selectedProvider: searchModel.sources.find(source => source.id === selectedId) ?? null
    readonly property bool editing: adding || selectedProvider !== null
    readonly property var providerRows: searchModel.sources.filter(source => source.enabled)
        .concat(searchModel.sources.filter(source => !source.enabled)).map(source => ({
            key: source.id,
            label: source.name,
            section: source.enabled ? qsTr("Enabled providers") : qsTr("Disabled providers")
        }))
    property string status: ""
    property bool testShown: false
    readonly property string type: types.currentValue ?? ""
    readonly property bool commercial: type === "brave" || type === "cloudflare"
    readonly property var orderChoices: searchModel.sources.map(source => ({
        id: source.id,
        name: source.enabled ? source.name : qsTr("%1 (disabled)").arg(source.name),
        type: source.type
    }))
    padding: 12 * uiScale

    function edit(id: string): void {
        adding = id.length === 0
        status = ""
        detailScroll.contentItem.contentY = 0
        selectedId = id
        saved = searchModel.form(id)
        types.currentIndex = Math.max(0, types.indexOfValue(saved.type ?? "duckduckgo"))
        providerName.text = saved.name ?? types.currentText
        endpoint.text = saved.endpoint ?? ""
        local.checked = saved.local ?? false
        edition.text = saved.edition ?? "en"
        account.text = saved.account ?? ""
        upstream.currentIndex = Math.max(0, upstream.find(saved.upstream ?? "ceramic"))
        gateway.text = saved.gateway ?? "default"
        credential.clear()
        clearCredential.checked = false
        metered.checked = saved.metered ?? false
        testShown = false
    }

    function clearSelection(): void {
        credential.clear()
        selectedId = ""
        adding = false
        testShown = false
        status = ""
    }

    component ProviderField: TextField {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        selectByMouse: true
        enabled: !pane.searchModel.testing
        Accessible.name: placeholderText
    }

    component ProviderCheckBox: CheckBox {
        id: check
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        enabled: !pane.searchModel.testing
        contentItem: Label {
            text: check.text
            wrapMode: Text.Wrap
            verticalAlignment: Text.AlignVCenter
            leftPadding: check.mirrored ? 0 : check.indicator.width + check.spacing
            rightPadding: check.mirrored ? check.indicator.width + check.spacing : 0
        }
    }

    ResizableSidebar {
        anchors.fill: parent
        preferredWidth: pane.sidebarWidth
        uiScale: pane.uiScale
        onWidthAdjusted: width => pane.sidebarWidthAdjusted(width)

        sidebar: ColumnLayout {
            anchors.fill: parent
            spacing: 6 * pane.uiScale

            Button {
                id: addProvider
                objectName: "addSearchProvider"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                display: width < 130 * pane.uiScale ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
                text: qsTr("Add provider")
                icon.source: "icons/new-chat.svg"
                enabled: !pane.searchModel.testing
                onClicked: {
                    pane.edit("")
                    types.forceActiveFocus()
                }
                RoundedToolTip {
                    uiScale: pane.uiScale
                    visible: addProvider.hovered && addProvider.display === AbstractButton.IconOnly
                    text: addProvider.text
                }
            }

            SidebarList {
                objectName: "searchProviderList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                uiScale: pane.uiScale
                model: pane.providerRows
                selectedKey: pane.selectedId
                settingsVisible: false
                onActivated: key => {
                    if (!pane.searchModel.testing && key !== pane.selectedId)
                        pane.edit(key)
                }
            }

            Button {
                id: optionsButton
                objectName: "openSearchOptions"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                display: width < 130 * pane.uiScale ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
                text: qsTr("Search options")
                icon.source: "icons/settings.svg"
                enabled: !pane.searchModel.testing
                onClicked: searchOptions.open()
                RoundedToolTip {
                    uiScale: pane.uiScale
                    visible: optionsButton.hovered && optionsButton.display === AbstractButton.IconOnly
                    text: optionsButton.text
                }
            }
        }

        detail: Item {
            anchors.fill: parent

            Label {
                objectName: "noSearchProviderSelected"
                anchors.centerIn: parent
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                visible: !pane.editing
                text: qsTr("No provider is selected")
            }

            ScrollView {
                id: detailScroll
                objectName: "searchProviderDetail"
                anchors.fill: parent
                visible: pane.editing
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                clip: true

                ColumnLayout {
                    width: detailScroll.availableWidth
                    spacing: 6 * pane.uiScale

                    Label {
                        Layout.fillWidth: true
                        font.bold: true
                        text: pane.adding ? qsTr("Add provider") : pane.selectedProvider?.name ?? ""
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                    }

                    ComboBox {
                        id: types
                        objectName: "searchProviderType"
                        visible: pane.selectedId === ""
                        enabled: !pane.searchModel.testing
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        model: pane.searchModel.types
                        textRole: "name"
                        valueRole: "id"
                        Accessible.name: qsTr("Provider type")
                        onActivated: providerName.text = currentText
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: pane.saved.description ?? ""
                        textFormat: Text.PlainText
                        visible: text.length > 0
                    }

                    Switch {
                        id: providerEnabled
                        objectName: "searchProviderEnabled"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        visible: pane.selectedProvider !== null
                        text: qsTr("Enable provider")
                        checked: pane.selectedProvider?.enabled ?? false
                        enabled: (pane.selectedProvider?.configured ?? false) && !pane.searchModel.testing
                        onToggled: {
                            const requested = checked
                            checked = Qt.binding(() => pane.selectedProvider?.enabled ?? false)
                            pane.status = pane.searchModel.setEnabled(pane.selectedId, requested)
                            pane.testShown = false
                        }
                    }

                    ProviderField {
                        id: providerName
                        objectName: "searchProviderName"
                        placeholderText: qsTr("Provider name")
                        maximumLength: 80
                    }
                    ProviderField {
                        id: endpoint
                        objectName: "searchProviderEndpoint"
                        visible: pane.type === "searxng"
                        placeholderText: qsTr("SearXNG search endpoint")
                        maximumLength: 1024
                    }
                    ProviderCheckBox {
                        id: local
                        visible: endpoint.visible
                        text: qsTr("Allow this loopback service, including HTTP")
                    }
                    ProviderField {
                        id: edition
                        visible: pane.type === "wikipedia"
                        placeholderText: qsTr("Wikipedia language edition, such as en")
                        maximumLength: 21
                    }
                    ProviderField {
                        id: account
                        visible: pane.type === "cloudflare"
                        placeholderText: qsTr("Cloudflare account ID")
                        maximumLength: 32
                    }
                    ProviderField {
                        id: gateway
                        visible: account.visible
                        placeholderText: qsTr("AI Gateway ID")
                        maximumLength: 64
                    }
                    ComboBox {
                        id: upstream
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        visible: account.visible
                        enabled: !pane.searchModel.testing
                        Accessible.name: qsTr("Cloudflare upstream")
                        model: ["ceramic", "exa", "linkup"]
                    }
                    ProviderField {
                        id: credential
                        visible: pane.commercial
                        placeholderText: pane.saved.hasCredentials ? qsTr("Credential saved. Enter a replacement.") : qsTr("API token")
                        maximumLength: 2048
                        echoMode: TextInput.Password
                    }
                    ProviderCheckBox {
                        id: clearCredential
                        visible: credential.visible && (pane.saved.hasCredentials ?? false)
                        text: qsTr("Remove saved credential")
                    }
                    ProviderCheckBox {
                        id: metered
                        visible: pane.commercial
                        text: qsTr("Allow metered search requests")
                    }

                    Flow {
                        Layout.fillWidth: true
                        spacing: 6 * pane.uiScale
                        Button {
                            objectName: "saveSearchProvider"
                            text: qsTr("Save provider")
                            enabled: providerName.text.trim().length > 0 && !pane.searchModel.testing
                            onClicked: {
                                const result = pane.searchModel.save(pane.selectedId, {
                                    type: pane.type, name: providerName.text, enabled: pane.selectedProvider?.enabled ?? true, endpoint: endpoint.text,
                                    local: local.checked, edition: edition.text, account: account.text, gateway: gateway.text,
                                    upstream: upstream.currentText, metered: metered.checked
                                }, credential.text, clearCredential.checked)
                                if (result.id) {
                                    pane.edit(result.id)
                                    pane.status = pane.saved.configured
                                        ? qsTr("Provider saved.")
                                        : qsTr("Complete the provider configuration to enable it.")
                                } else {
                                    pane.status = result.error
                                }
                                pane.testShown = false
                            }
                        }
                        Button {
                            visible: pane.selectedId.length > 0
                            text: qsTr("Proxy settings")
                            onClicked: pane.proxyRequested(pane.selectedId)
                        }
                        Button {
                            visible: pane.selectedId.length > 0
                            enabled: pane.saved.configured ?? false
                            text: pane.searchModel.testing ? qsTr("Cancel test") : qsTr("Test provider")
                            onClicked: {
                                if (pane.searchModel.testing)
                                    pane.searchModel.cancelTest()
                                else {
                                    pane.testShown = true
                                    pane.searchModel.test(pane.selectedId)
                                }
                            }
                        }
                        Button {
                            visible: pane.selectedId.length > 0
                            enabled: !pane.searchModel.testing
                            text: qsTr("Remove provider")
                            onClicked: confirmRemoval.open()
                        }
                        Button {
                            objectName: "closeSearchProvider"
                            text: pane.adding ? qsTr("Cancel") : qsTr("Close")
                            enabled: !pane.searchModel.testing
                            onClicked: pane.clearSelection()
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: pane.saved.configured ?? false
                        text: pane.commercial
                            ? qsTr("The test sends a fixed query to the saved source and may incur charges.")
                            : qsTr("The test sends a fixed query to the saved source.")
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        text: pane.testShown ? pane.searchModel.testStatus : pane.status
                        visible: text.length > 0
                        Accessible.role: Accessible.AlertMessage
                    }
                }
            }
        }
    }

    Dialog {
        id: searchOptions
        objectName: "searchOptionsDialog"
        property string status: ""
        anchors.centerIn: parent
        width: Math.min(pane.width, 520 * pane.uiScale)
        height: Math.min(pane.height, implicitHeight)
        title: qsTr("Search options")
        modal: true
        standardButtons: Dialog.Close
        onAboutToShow: status = ""

        contentItem: ScrollView {
            id: optionsScroll
            implicitHeight: optionsForm.implicitHeight
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            clip: true

            ColumnLayout {
                id: optionsForm
                width: optionsScroll.availableWidth
                spacing: 6 * pane.uiScale

                Label { text: qsTr("Default provider") }
                ComboBox {
                    id: preferred
                    objectName: "defaultSearchSource"
                    Layout.fillWidth: true
                    model: pane.orderChoices
                    textRole: "name"
                    valueRole: "id"
                    currentValue: pane.searchModel.defaultId
                    Accessible.name: qsTr("Default search source")
                }

                component FallbackBox: ComboBox {
                    required property int position
                    Layout.fillWidth: true
                    model: [{id: "", name: qsTr("None")}].concat(pane.orderChoices.filter(source => source.type !== "wikipedia"))
                    textRole: "name"
                    valueRole: "id"
                    currentValue: pane.searchModel.fallbackIds[position] ?? ""
                    Accessible.name: position === 0 ? qsTr("First fallback") : qsTr("Second fallback")
                }

                Label { text: qsTr("Fallback order") }
                FallbackBox { id: first; position: 0 }
                FallbackBox { id: second; position: 1 }

                Button {
                    text: qsTr("Save search order")
                    enabled: preferred.currentValue !== undefined && !pane.searchModel.testing
                    onClicked: {
                        const message = pane.searchModel.select(preferred.currentValue, [first.currentValue, second.currentValue].filter(value => !!value))
                        searchOptions.status = message || qsTr("Search order saved.")
                    }
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Allow unencrypted public fetch for one exact hostname. Each request still requires authorization. Leave blank for HTTPS only.")
                }
                ProviderField {
                    id: plainHttp
                    text: pane.searchModel.plainHttpHost
                    placeholderText: qsTr("Optional HTTP hostname")
                    maximumLength: 253
                }
                Button {
                    text: qsTr("Save HTTP fetch exception")
                    enabled: !pane.searchModel.testing
                    onClicked: {
                        const message = pane.searchModel.setPlainHttpHost(plainHttp.text)
                        searchOptions.status = message || qsTr("HTTP fetch setting saved.")
                    }
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    visible: text.length > 0
                    text: searchOptions.status
                    Accessible.role: Accessible.AlertMessage
                }
            }
        }
    }

    Dialog {
        id: confirmRemoval
        anchors.centerIn: parent
        title: qsTr("Remove this search provider?")
        modal: true
        standardButtons: Dialog.Yes | Dialog.Cancel
        onAccepted: {
            pane.status = pane.searchModel.remove(pane.selectedId)
            if (!pane.status)
                pane.clearSelection()
        }
    }
}
