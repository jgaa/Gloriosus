pragma Singleton

import QtQml

QtObject {
    readonly property var choices: [
        { value: 0, label: qsTr("Full history") },
        { value: 1, label: qsTr("No history") },
        { value: 2, label: qsTr("FIFO") },
        { value: 3, label: qsTr("Compact") },
        { value: 4, label: qsTr("Smart") }
    ]

    function label(value: int): string {
        return choices.find(choice => choice.value === value)?.label ?? qsTr("Full history")
    }
}
