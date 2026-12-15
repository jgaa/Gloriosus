pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Pane {
    id: page

    required property TranslateModel translator
    property VoiceModel voice
    required property real uiScale
    signal openSettingsRequested

    property string fromCode: ""
    property string toCode: ""
    readonly property string targetCode: translator.languageCodes.includes(toCode) ? toCode : translator.preferredTarget
    readonly property string detectedName: translator.languageName(translator.detectedLanguage)
    readonly property string reversibleSource: fromCode || translator.detectedLanguage
    readonly property bool compact: availableWidth < 565 * uiScale
    readonly property bool acceptsMedia: translator.imageInput || translator.audioInput
    readonly property bool canTranslate: !translator.busy && translator.modelLabel.length > 0
        && (source.text.trim().length > 0 || translator.attachments.length > 0)

    padding: 8 * uiScale
    onVisibleChanged: if (!visible) microphone.close()

    function swap(): void {
        const translation = translator.result
        const previousSource = reversibleSource
        fromCode = targetCode
        toCode = previousSource
        if (translation.length) {
            translator.clear()
            source.text = translation
        }
        translator.resetResult()
    }

    function paste(): void {
        source.forceActiveFocus()
        if (!translator.pasteImage())
            source.paste()
    }

    Connections {
        target: page.translator
        function onLanguagesChanged(): void {
            if (!page.translator.languageCodes.includes(page.fromCode))
                page.fromCode = ""
            page.translator.resetResult()
        }
    }

    contentItem: ScrollView {
        id: viewport
        contentWidth: availableWidth
        implicitHeight: body.implicitHeight + topPadding + bottomPadding
        contentHeight: Math.max(availableHeight, body.implicitHeight)
        clip: true

        ColumnLayout {
            id: body
            width: viewport.availableWidth
            height: viewport.contentHeight
            spacing: 8 * page.uiScale

            RowLayout {
                Layout.fillWidth: true
                spacing: 4 * page.uiScale

                Button {
                    objectName: "startTranslation"
                    Layout.maximumWidth: page.availableWidth
                    text: page.translator.translating ? qsTr("Cancel") : qsTr("Translate")
                    enabled: page.translator.translating || page.canTranslate
                    onClicked: {
                        if (page.translator.translating)
                            page.translator.cancel()
                        else
                            page.translator.start(source.text, page.fromCode, page.targetCode)
                    }
                }

                BusyIndicator {
                    running: page.translator.busy
                    visible: running
                    Layout.preferredWidth: 24 * page.uiScale
                    Layout.preferredHeight: 24 * page.uiScale
                }

                Label {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    elide: Text.ElideRight
                    text: page.translator.modelLabel || qsTr("Choose a translation model")
                }

                ActionIcon {
                    objectName: "translationSettings"
                    text: qsTr("Translation settings")
                    icon.source: "icons/settings.svg"
                    onClicked: page.openSettingsRequested()
                }
            }

            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                wrapMode: Text.Wrap
                text: page.translator.error
                Accessible.role: Accessible.AlertMessage
            }

            GridLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                columns: 3
                columnSpacing: 4 * page.uiScale
                rowSpacing: 4 * page.uiScale

                TranslationSurface {
                    id: sourceSurface
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumWidth: 0
                    Layout.minimumHeight: (page.acceptsMedia ? 190 : 155) * page.uiScale
                        + (attachmentStrip.visible ? attachmentStrip.Layout.preferredHeight : 0)
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 1
                    Layout.row: 0
                    Layout.column: 0
                    Layout.columnSpan: page.compact ? 2 : 1
                    highlighted: files.containsDrag || source.activeFocus

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 8 * page.uiScale
                        spacing: 4 * page.uiScale

                        Label { text: qsTr("Translate from") }

                        ComboBox {
                            objectName: "translateFrom"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            enabled: !page.translator.busy
                            textRole: "name"
                            valueRole: "code"
                            model: [{ code: "", name: qsTr("Auto") }].concat(page.translator.enabledLanguages)
                            currentIndex: Math.max(0, indexOfValue(page.fromCode))
                            Accessible.name: qsTr("Translate from")
                            onActivated: {
                                page.fromCode = String(currentValue)
                                page.translator.resetResult()
                            }
                        }

                        ScrollView {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 0
                            contentWidth: availableWidth
                            clip: true

                            TextArea {
                                id: source
                                objectName: "translationSource"
                                readOnly: page.translator.busy
                                textFormat: TextEdit.PlainText
                                wrapMode: TextEdit.Wrap
                                placeholderText: qsTr("Enter text")
                                Accessible.name: qsTr("Source text")
                                background: null
                                onTextChanged: page.translator.resetResult()
                                Keys.onPressed: event => {
                                    if (event.matches(StandardKey.Paste) && page.translator.pasteImage())
                                        event.accepted = true
                                }
                            }
                        }

                        ScrollView {
                            id: attachmentStrip
                            visible: page.translator.attachments.length > 0
                            Layout.fillWidth: true
                            Layout.preferredHeight: attachments.implicitHeight
                            contentWidth: attachments.implicitWidth
                            contentHeight: attachments.implicitHeight
                            ScrollBar.vertical.policy: ScrollBar.AlwaysOff
                            clip: true

                            Row {
                                id: attachments
                                spacing: 4 * page.uiScale

                                Repeater {
                                    model: page.translator.attachments
                                    ToolButton {
                                        id: attachment
                                        required property string modelData
                                        required property int index
                                        text: qsTr("%1 ×").arg(modelData)
                                        Accessible.name: qsTr("Remove attachment %1").arg(modelData)
                                        width: Math.min(implicitWidth, attachmentStrip.availableWidth)
                                        contentItem: Label {
                                            text: attachment.text
                                            elide: Text.ElideRight
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        enabled: !page.translator.busy
                                        onClicked: page.translator.removeAttachment(index)
                                    }
                                }
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: page.acceptsMedia
                            wrapMode: Text.Wrap
                            text: page.translator.imageInput && page.translator.audioInput ? qsTr("Drop images or audio here")
                                : page.translator.imageInput ? qsTr("Drop or paste images here") : qsTr("Drop audio here")
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 2 * page.uiScale

                            ActionIcon {
                                text: qsTr("Clear source")
                                icon.source: "icons/cancel.svg"
                                enabled: !page.translator.busy && (source.length > 0 || page.translator.attachments.length > 0)
                                onClicked: {
                                    source.clear()
                                    page.translator.clear()
                                }
                            }

                            Item { Layout.fillWidth: true }

                            ActionIcon {
                                text: qsTr("Paste")
                                icon.source: "icons/paste.svg"
                                enabled: !page.translator.busy
                                onClicked: page.paste()
                            }

                            ActionIcon {
                                objectName: "translationMicrophone"
                                text: qsTr("Microphone input")
                                icon.source: "icons/voice.svg"
                                visible: page.voice?.enabled ?? false
                                enabled: !page.translator.busy && (page.voice?.available ?? false)
                                onClicked: microphone.start()
                            }
                        }
                    }

                    DropArea {
                        id: files
                        anchors.fill: parent
                        enabled: page.acceptsMedia && !page.translator.busy
                        onEntered: drag => drag.accepted = drag.hasUrls
                        onDropped: drop => {
                            if (drop.hasUrls) {
                                page.translator.addFiles(drop.urls)
                                drop.accept(Qt.CopyAction)
                            }
                        }
                    }
                }

                ActionIcon {
                    objectName: "swapTranslationLanguages"
                    Layout.row: 0
                    Layout.column: page.compact ? 2 : 1
                    Layout.alignment: Qt.AlignTop
                    Layout.topMargin: 28 * page.uiScale
                    text: qsTr("Swap languages")
                    icon.source: "icons/swap.svg"
                    enabled: !page.translator.busy && page.translator.languageCodes.includes(page.reversibleSource)
                        && page.reversibleSource !== page.targetCode
                    onClicked: page.swap()
                }

                TranslationSurface {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumWidth: 0
                    Layout.minimumHeight: 155 * page.uiScale
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 1
                    Layout.row: page.compact ? 1 : 0
                    Layout.column: page.compact ? 0 : 2
                    Layout.columnSpan: page.compact ? 3 : 1
                    highlighted: resultArea.activeFocus

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 8 * page.uiScale
                        spacing: 4 * page.uiScale

                        Label { text: qsTr("Translate to") }

                        ComboBox {
                            objectName: "translateTo"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            enabled: !page.translator.busy
                            textRole: "name"
                            valueRole: "code"
                            model: page.translator.enabledLanguages
                            currentIndex: indexOfValue(page.targetCode)
                            Accessible.name: qsTr("Translate to")
                            onActivated: {
                                page.toCode = String(currentValue)
                                page.translator.resetResult()
                            }
                        }

                        ScrollView {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 0
                            contentWidth: availableWidth
                            clip: true

                            TextArea {
                                id: resultArea
                                objectName: "translationResult"
                                readOnly: true
                                selectByMouse: true
                                textFormat: TextEdit.PlainText
                                wrapMode: TextEdit.Wrap
                                text: page.translator.result
                                Accessible.name: qsTr("Translation result")
                                background: null
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Label {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                elide: Text.ElideRight
                                text: page.detectedName.length ? qsTr("Detected: %1").arg(page.detectedName)
                                    : !page.fromCode && page.translator.result.length ? qsTr("Language undetermined") : ""
                            }
                            ActionIcon {
                                objectName: "copyTranslation"
                                text: qsTr("Copy translation")
                                icon.source: "icons/copy.svg"
                                enabled: page.translator.result.length > 0
                                onClicked: page.translator.copyText(page.translator.result)
                            }
                        }
                    }
                }
            }
        }
    }

    MicrophoneDialog {
        id: microphone
        voice: page.voice
        uiScale: page.uiScale
        onTranscriptReady: text => {
            const start = source.selectionStart
            source.remove(start, source.selectionEnd)
            const before = start > 0 && !/\s/.test(source.text.charAt(start - 1)) ? " " : ""
            const after = start < source.length && !/\s/.test(source.text.charAt(start)) ? " " : ""
            source.insert(start, before + text + after)
            source.cursorPosition = start + before.length + text.length + after.length
            source.forceActiveFocus()
        }
    }

    component TranslationSurface: Rectangle {
        property bool highlighted: false
        color: page.palette.base
        border.color: highlighted ? page.palette.highlight : page.palette.mid
        radius: Themes.cornerRadius * page.uiScale
    }

    component ActionIcon: ToolButton {
        id: actionButton
        flat: true
        display: AbstractButton.IconOnly
        implicitWidth: 30 * page.uiScale
        implicitHeight: 30 * page.uiScale
        icon.width: 16 * page.uiScale
        icon.height: 16 * page.uiScale
        icon.color: palette.buttonText
        Accessible.name: text
        RoundedToolTip {
            uiScale: page.uiScale
            visible: actionButton.hovered || actionButton.visualFocus
            text: actionButton.text
        }
    }
}
