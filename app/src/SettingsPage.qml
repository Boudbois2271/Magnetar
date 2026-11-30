// SPDX-License-Identifier: GPL-3.0-or-later
// Settings: which keyboard to use, base functions (Win Key Lock, Combo Optimization, Adaptive
// Calibration), the way into key calibration, polling rate, profile backup to a file and back,
// what the app knows about the keyboard, and About (the not-affiliated notice and the licence).
// Only what the keyboard's model has is shown. Controls show what the keyboard reported; after a
// change they go back to that read-back. The keyboard choice and About show without a keyboard.
// Calibration opens as its own screen pushed over Settings; leaving Settings closes it.
import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

Item {
    id: page

    // Coming back to Settings shows Settings, not a calibration screen left open; showing it looks
    // again at which keyboards are plugged in.
    onVisibleChanged: {
        if (!visible && stack.depth > 1)
            stack.pop(null, StackView.Immediate)
        if (visible)
            backend.findKeyboards()
    }
    function has(setting) {
        return backend.features.baseSettings.indexOf(setting) >= 0
    }
    // The profile backup's contents, as this keyboard stores them.
    function backupParts() {
        const f = backend.features
        const parts = [qsTr("keymap")]
        if (f.travel)
            parts.push(qsTr("travel"))
        if (f.advancedTypes.length > 0)
            parts.push(qsTr("advanced keys"))
        if (f.macros)
            parts.push(qsTr("macros"))
        if (f.perKeyColors)
            parts.push(qsTr("key colours"))
        parts.push(qsTr("lighting"))
        if (f.profileNames)
            parts.push(qsTr("name"))
        if (page.has("winKeyLock"))
            parts.push(qsTr("the Win Key Lock setting"))
        return qsTr("%1 and %2").arg(parts.slice(0, -1).join(", ")).arg(parts[parts.length - 1])
    }

    // Every row in the page is this tall, so rows sit at an even pitch whatever their control.
    readonly property real rowHeight: 34 * ui.unit

    // One setting: name on the left, its control right after it (the column is narrow).
    component OptionRow: RowLayout {
        id: option
        property string name
        Layout.fillWidth: true
        Layout.preferredHeight: page.rowHeight
        spacing: 16 * ui.unit
        Label { Layout.fillWidth: true; text: option.name; elide: Text.ElideRight }
    }
    // A switch setting: shows the read-back, not the click.
    component SettingRow: OptionRow {
        id: row
        property bool value
        signal toggled(bool on)
        AppSwitch {
            objectName: row.objectName + "Switch"
            checked: row.value
            onToggled: {
                row.toggled(checked)
                checked = Qt.binding(() => row.value)
            }
        }
    }
    // A fact about the keyboard: name in the secondary colour, then the value.
    component InfoRow: RowLayout {
        id: info
        property string name
        property string value
        property string valueName  // the value label's objectName
        property bool mono: false
        Layout.fillWidth: true
        Layout.preferredHeight: page.rowHeight
        spacing: 16 * ui.unit
        Label { Layout.preferredWidth: 170 * ui.unit; text: info.name; color: theme.secondary; elide: Text.ElideRight }
        Label {
            objectName: info.valueName
            Layout.fillWidth: true
            text: info.value
            elide: Text.ElideRight
            font.features: { "tnum": 1 }
            Component.onCompleted: if (info.mono) font.family = "monospace"
        }
    }
    // A card's rows, packed: the row height is their spacing.
    component Rows: ColumnLayout {
        Layout.fillWidth: true
        spacing: 0
    }

    StackView {
        id: stack
        objectName: "settingsStack"
        anchors.fill: parent
        initialItem: settings
    }

    // What the last profile save or restore did, in the user's language.
    function profileFileStatus() {
        const r = backend.profileFileResult
        if (backend.profileFileBusy)
            return qsTr("Working… keep the keyboard plugged in.")
        if (r.action === undefined)
            return ""
        const name = r.file.split("/").pop()
        if (r.ok) {
            if (r.action === "save")
                return qsTr("Saved to %1.").arg(name)
            if (r.changes === 0)
                return qsTr("Nothing to restore: the profile already matches %1.").arg(name)
            if (r.action === "undo")
                return qsTr("Restore undone.")
            return r.matches ? qsTr("Restored from %1.").arg(name)
                             : qsTr("Restored from %1, but some values read back differently.").arg(name)
        }
        switch (r.refusal) {
        case "notProfile": return qsTr("Not restored: %1 isn't a Magnetar profile file.").arg(name)
        case "otherDevice": return qsTr("Not restored: %1 is for another device.").arg(name)
        case "newerVersion": return qsTr("Not restored: %1 comes from a newer Magnetar.").arg(name)
        case "badValue": return qsTr("Not restored: the keyboard can't take a value in %1 (%2).").arg(name).arg(r.detail)
        case "unreadable": return qsTr("Couldn't read %1 (%2).").arg(name).arg(r.detail)
        case "unwritable": return qsTr("Couldn't save %1 (%2).").arg(name).arg(r.detail)
        case "backupFailed": return qsTr("Not restored: the current profile couldn't be backed up first (%1).").arg(r.detail)
        }
        if (r.action === "save")
            return qsTr("Saving stopped (%1).").arg(r.detail)
        return r.backup ? qsTr("Restoring stopped partway (%1). Undo restore puts the previous profile back.").arg(r.detail)
                        : qsTr("Restoring stopped (%1).").arg(r.detail)
    }

    FileDialog {
        id: saveDialog
        objectName: "saveProfileDialog"
        title: qsTr("Save profile to file")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Magnetar profiles (*.json)"), qsTr("All files (*)")]
        defaultSuffix: "json"
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        onAccepted: backend.saveProfileFile(selectedFile)
    }

    FileDialog {
        id: restoreDialog
        objectName: "restoreProfileDialog"
        title: qsTr("Restore profile from file")
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("Magnetar profiles (*.json)"), qsTr("All files (*)")]
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        onAccepted: backend.restoreProfileFile(selectedFile)
    }

    Component {
        id: calibrationScreen
        CalibrationPage { objectName: "calibrationPage" }
    }

    // One column, options first, then Device and About. Narrow, so each control sits near its
    // label. In a window too short for it, Device and About go in a second column beside it.
    Item {
        id: settings

        PageLayout {
            id: frame
            title: qsTr("Settings")
            // What the keyboard reported shows once it has been read (no made-up values), and can
            // be changed while it answers.
            readonly property bool shown: backend.ready
            readonly property bool live: backend.connected && !backend.restarting

            GridLayout {
                id: columns
                objectName: "settingsColumns"
                // The one column's height, from the cards' (About wraps a little more in two
                // columns, so going back to one waits until it surely fits).
                readonly property real oneColumnHeight: options.implicitHeight + columns.rowSpacing + device.implicitHeight
                readonly property bool two: columns.oneColumnHeight > frame.height - frame.headerHeight - 2 * frame.spacing
                Layout.fillWidth: true
                Layout.maximumWidth: (columns.two ? 2 : 1) * 460 * ui.unit + (columns.two ? columns.columnSpacing : 0)
                columns: columns.two ? 2 : 1
                columnSpacing: 48 * ui.unit
                rowSpacing: 8 * ui.unit

                ColumnLayout {
                    id: options
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.maximumWidth: 460 * ui.unit
                    spacing: 8 * ui.unit

                    Card {
                        title: qsTr("Keyboard")
                        Rows {
                            // Which keyboard Magnetar talks to: the first plugged in, or one model
                            // (with two plugged in, the one to use). One entry per known model, so
                            // a new keyboard needs nothing here.
                            OptionRow {
                                name: qsTr("Keyboard to use")
                                AppComboBox {
                                    id: keyboardBox
                                    objectName: "keyboardChoiceBox"
                                    Layout.preferredWidth: 250 * ui.unit
                                    readonly property var choices: [{ id: "", name: qsTr("Automatic"), plugged: false }]
                                                                   .concat(backend.keyboards)
                                    function choiceIndex() {
                                        return Math.max(0, keyboardBox.choices.findIndex(c => c.id === backend.keyboardChoice))
                                    }
                                    model: keyboardBox.choices
                                    textRole: "name"
                                    currentIndex: keyboardBox.choiceIndex()
                                    // Automatic says which one it found.
                                    displayText: backend.keyboardChoice === "" && backend.connected
                                                 ? qsTr("Automatic (%1)").arg(backend.boardName) : currentText
                                    popup.width: Math.max(width, 300 * ui.unit)
                                    delegate: ItemDelegate {
                                        id: choice
                                        required property int index
                                        required property var modelData
                                        objectName: "keyboardChoice_" + index
                                        width: ListView.view ? ListView.view.width : implicitWidth
                                        highlighted: keyboardBox.highlightedIndex === index
                                        contentItem: RowLayout {
                                            spacing: 12 * ui.unit
                                            Label {
                                                Layout.fillWidth: true
                                                text: choice.modelData.name
                                                elide: Text.ElideRight
                                            }
                                            Label {
                                                objectName: "pluggedIn"
                                                visible: choice.modelData.plugged
                                                text: qsTr("Plugged in")
                                                color: theme.secondary
                                                font.pixelSize: ui.small
                                            }
                                        }
                                    }
                                    onActivated: (index) => {
                                        backend.keyboardChoice = keyboardBox.choices[index].id
                                        currentIndex = Qt.binding(() => keyboardBox.choiceIndex())
                                    }
                                }
                            }
                            SettingRow {
                                objectName: "winKeyLock"
                                visible: frame.shown && page.has("winKeyLock")
                                enabled: frame.live
                                name: qsTr("Win Key Lock")
                                value: backend.winKeyLock
                                onToggled: (on) => backend.setWinKeyLock(on)
                            }
                            SettingRow {
                                objectName: "comboOptimization"
                                visible: frame.shown && page.has("comboOptimization")
                                enabled: frame.live
                                name: qsTr("Combo Optimization")
                                value: backend.comboOptimization
                                onToggled: (on) => backend.setComboOptimization(on)
                            }
                            SettingRow {
                                objectName: "adaptiveCalibration"
                                visible: frame.shown && page.has("adaptiveCalibration")
                                enabled: frame.live
                                name: qsTr("Adaptive Calibration")
                                value: backend.adaptiveCalibration
                                onToggled: (on) => backend.setAdaptiveCalibration(on)
                            }
                        }
                    }

                    Card {
                        objectName: "calibrationSection"
                        visible: frame.shown && backend.features.calibration
                        enabled: frame.live
                        title: qsTr("Calibration")
                        Rows {
                            OptionRow {
                                name: qsTr("Key travel")
                                AppButton {
                                    objectName: "openCalibrationButton"
                                    kind: "secondary"
                                    text: qsTr("Calibrate")
                                    onClicked: stack.push(calibrationScreen)
                                }
                            }
                        }
                    }

                    Card {
                        objectName: "connectionSection"
                        visible: frame.shown && page.has("pollingRate")
                        enabled: frame.live
                        title: qsTr("Connection")
                        Rows {
                            OptionRow {
                                name: qsTr("Polling rate")
                                AppComboBox {
                                    id: rateBox
                                    objectName: "pollingRateBox"
                                    Layout.preferredWidth: 150 * ui.unit
                                    model: backend.pollingRates
                                    currentIndex: backend.pollingRates.indexOf(backend.pollingRate)
                                    displayText: qsTr("%1 Hz").arg(currentValue)
                                    font.features: { "tnum": 1 }
                                    delegate: ItemDelegate {
                                        required property int index
                                        required property int modelData
                                        width: ListView.view ? ListView.view.width : implicitWidth
                                        text: qsTr("%1 Hz").arg(modelData)
                                        highlighted: rateBox.highlightedIndex === index
                                    }
                                    onActivated: (index) => {
                                        const hz = backend.pollingRates[index]
                                        if (hz !== backend.pollingRate)
                                            backend.setPollingRate(hz)
                                        currentIndex = Qt.binding(() => backend.pollingRates.indexOf(backend.pollingRate))
                                    }
                                }
                            }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                color: theme.secondary
                                font.pixelSize: ui.small
                                visible: backend.restarting
                                text: qsTr("Restarting the keyboard…")
                            }
                        }
                    }

                    // The active profile to a file and back. The file holds everything the
                    // profile stores; a restore keeps the profile as it was in an automatic backup.
                    Card {
                        objectName: "profileBackupSection"
                        visible: frame.shown
                        enabled: frame.live
                        title: qsTr("Profile backup")
                        Label {
                            objectName: "profileBackupContents"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: theme.secondary
                            font.pixelSize: ui.small
                            text: qsTr("Everything %1 stores: %2.")
                                  .arg(backend.profileNames[backend.profile - 1] || qsTr("Profile %1").arg(backend.profile))
                                  .arg(page.backupParts())
                        }
                        // Wraps when the labels are long (French) rather than running past the column.
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8 * ui.unit
                            AppButton {
                                objectName: "saveProfileButton"
                                text: qsTr("Save to file…")
                                enabled: !backend.profileFileBusy
                                onClicked: {
                                    saveDialog.selectedFile = saveDialog.currentFolder + "/" + backend.profileFileName()
                                    saveDialog.open()
                                }
                            }
                            AppButton {
                                objectName: "restoreProfileButton"
                                text: qsTr("Restore from file…")
                                enabled: !backend.profileFileBusy
                                onClicked: restoreDialog.open()
                            }
                            AppButton {
                                objectName: "undoRestoreButton"
                                kind: "quiet"
                                text: qsTr("Undo restore")
                                visible: backend.canUndoRestore
                                enabled: !backend.profileFileBusy
                                onClicked: backend.undoRestore()
                            }
                        }
                        Label {
                            objectName: "profileFileStatus"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            font.pixelSize: ui.small
                            visible: text !== ""
                            color: backend.profileFileResult.ok === false && !backend.profileFileBusy ? theme.error : theme.secondary
                            text: page.profileFileStatus()
                        }
                    }

                }

                ColumnLayout {
                    id: device
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                    Layout.maximumWidth: 460 * ui.unit
                    spacing: 8 * ui.unit

                    Card {
                        objectName: "deviceSection"
                        visible: frame.shown
                        enabled: frame.live
                        title: qsTr("Device")
                        Rows {
                            InfoRow { name: qsTr("Model"); value: backend.modelName + " (" + backend.usbId + ")"; valueName: "modelLabel" }
                            InfoRow { name: qsTr("Firmware"); value: backend.firmware || "—"; valueName: "firmwareLabel" }
                            InfoRow { name: qsTr("Onboard profiles"); value: backend.profileCount }
                            InfoRow { name: qsTr("Device node"); value: backend.devicePath || "—"; mono: true }
                            InfoRow { name: qsTr("Status"); value: backend.connected ? qsTr("Connected") : qsTr("Not connected") }
                        }
                    }

                    // The app's one statement that it is unofficial (the README has it too).
                    Card {
                        objectName: "aboutSection"
                        title: qsTr("About")

                        Label {
                            objectName: "disclaimer"
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: theme.secondary
                            text: qsTr("Magnetar is a free, open-source configurator. It is not made, endorsed or supported by Akko or the keyboard's firmware vendor. Writing settings changes what is stored on the keyboard.")
                        }
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            color: theme.secondary
                            font.pixelSize: ui.small
                            text: qsTr("License: GPL-3.0-or-later")
                        }
                    }
                }
            }
            Item { Layout.fillHeight: true }
        }
    }
}
