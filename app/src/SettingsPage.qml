// SPDX-License-Identifier: GPL-3.0-or-later
// Settings: which keyboard to use, base functions (Win Key Lock, Combo Optimization, Adaptive
// Calibration; the v1's WASD swap, anti-mistouch, debounce, Rapid Trigger stability and sleep
// times), the way into key calibration, polling rate, profile backup to a file and back,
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
    // Every row in the page is this tall, so rows sit at an even pitch whatever their control.
    readonly property real rowHeight: 34 * ui.unit

    // One setting: name on the left, its control right after it (the column is narrow).
    component OptionRow: RowLayout {
        id: option
        property string name
        Layout.fillWidth: true
        Layout.preferredHeight: page.rowHeight
        spacing: 16 * ui.unit
        readonly property real nameWidth: nameLabel.implicitWidth
        property bool fullName: false  // the name never elides: the control beside it shrinks
        Label {
            id: nameLabel
            Layout.fillWidth: true
            Layout.minimumWidth: option.fullName ? implicitWidth : 0
            text: option.name
            elide: Text.ElideRight
        }
    }
    // A backup row: Save… and Restore… side by side, the second under the first when the name
    // and both don't fit on one line.
    component BackupRow: OptionRow {
        id: backupRow
        property string kind  // "profile" or "keyboard"
        property string saveName
        property string restoreName
        // Stacked, a little air above and below so it doesn't touch the next row.
        Layout.preferredHeight: buttons.implicitHeight + (buttons.columns === 1 ? 2 * buttons.rowSpacing : 0)
        GridLayout {
            id: buttons
            // Decided once the layout has settled: a binding would chase the page's own one/two
            // column choice, which depends on this row's height.
            readonly property real oneLineWidth: backupRow.nameWidth + backupRow.spacing + saveButton.implicitWidth
                                                 + columnSpacing + restoreButton.implicitWidth
            function place() { columns = backupRow.width >= oneLineWidth ? 2 : 1 }
            onOneLineWidthChanged: Qt.callLater(place)
            Connections { target: backupRow; function onWidthChanged() { Qt.callLater(buttons.place) } }
            columns: 2
            columnSpacing: 8 * ui.unit
            rowSpacing: 6 * ui.unit
            AppButton {
                id: saveButton
                objectName: backupRow.saveName
                Layout.fillWidth: buttons.columns === 1  // one width when stacked
                text: qsTr("Save…")
                enabled: !backend.profileFileBusy
                onClicked: page.saveTo(backupRow.kind)
            }
            AppButton {
                id: restoreButton
                objectName: backupRow.restoreName
                Layout.fillWidth: buttons.columns === 1
                text: qsTr("Restore…")
                enabled: !backend.profileFileBusy
                onClicked: page.restoreFrom(backupRow.kind)
            }
        }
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
    // A number setting (baseValues): shows the read-back, not the click.
    component NumberRow: OptionRow {
        id: numberRow
        property string setting
        property alias box: spin
        AppSpinBox {
            id: spin
            objectName: numberRow.setting + "Box"
            from: 0
            to: backend.features.baseSettingMax[numberRow.setting] || 0
            value: backend.baseValues[numberRow.setting] || 0
            onValueModified: {
                backend.setBaseValue(numberRow.setting, value)
                value = Qt.binding(() => backend.baseValues[numberRow.setting] || 0)
            }
        }
    }
    // A sleep time, in whole minutes (the board keeps seconds): a time read that isn't one
    // shows in seconds until it is changed.
    component SleepBox: AppSpinBox {
        id: sleepBox
        property string setting
        readonly property int seconds: backend.baseValues[setting] || 0
        objectName: setting + "Box"
        // Narrow windows: both shrink, down to what "Never" and the buttons need.
        Layout.fillWidth: true
        Layout.preferredWidth: 150 * ui.unit
        Layout.maximumWidth: 150 * ui.unit
        Layout.minimumWidth: 110 * ui.unit
        from: 0
        to: Math.floor((backend.features.baseSettingMax[setting] || 0) / 60)
        editable: true
        value: Math.round(seconds / 60)
        textFromValue: (v) => v === 0 && seconds === 0 ? qsTr("Never")
                              : v === Math.round(seconds / 60) && seconds % 60 !== 0 ? qsTr("%1 s").arg(seconds)
                              : v === 0 ? qsTr("Never") : qsTr("%1 min").arg(v)
        valueFromText: (t) => parseInt(t) || 0
        onValueModified: {
            backend.setBaseValue(setting, value * 60)
            value = Qt.binding(() => Math.round(sleepBox.seconds / 60))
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

    // What the last save or restore did, in the user's language.
    function profileFileStatus() {
        const r = backend.profileFileResult
        if (backend.profileFileBusy)
            return qsTr("Working… keep the keyboard plugged in.")
        if (r.action === undefined)
            return ""
        const name = r.file.split("/").pop()
        const all = r.scope === "keyboard"
        if (r.ok) {
            if (r.action === "save")
                return qsTr("Saved to %1.").arg(name)
            if (r.changes === 0)
                return all ? qsTr("Nothing to restore: the keyboard already matches %1.").arg(name)
                           : qsTr("Nothing to restore: the profile already matches %1.").arg(name)
            if (r.action === "undo")
                return qsTr("Restore undone.")
            return r.matches ? qsTr("Restored from %1.").arg(name)
                             : qsTr("Restored from %1, but some values read back differently.").arg(name)
        }
        switch (r.refusal) {
        case "notProfile": return qsTr("Not restored: %1 isn't a Magnetar profile file.").arg(name)
        case "notKeyboard": return qsTr("Not restored: %1 isn't a Magnetar file of all profiles.").arg(name)
        case "otherDevice": return qsTr("Not restored: %1 is for another device.").arg(name)
        case "newerVersion": return qsTr("Not restored: %1 comes from a newer Magnetar.").arg(name)
        case "badValue": return qsTr("Not restored: the keyboard can't take a value in %1 (%2).").arg(name).arg(r.detail)
        case "unreadable": return qsTr("Couldn't read %1 (%2).").arg(name).arg(r.detail)
        case "unwritable": return qsTr("Couldn't save %1 (%2).").arg(name).arg(r.detail)
        case "backupFailed": return all ? qsTr("Not restored: the current profiles couldn't be backed up first (%1).").arg(r.detail)
                                        : qsTr("Not restored: the current profile couldn't be backed up first (%1).").arg(r.detail)
        }
        if (r.action === "save")
            return qsTr("Saving stopped (%1).").arg(r.detail)
        if (!r.backup)
            return qsTr("Restoring stopped (%1).").arg(r.detail)
        return all ? qsTr("Restoring stopped partway (%1). Undo restore puts the previous profiles back.").arg(r.detail)
                   : qsTr("Restoring stopped partway (%1). Undo restore puts the previous profile back.").arg(r.detail)
    }

    // The file dialogs serve both: the active profile ("profile") or all of them ("keyboard").
    function saveTo(scope) {
        saveDialog.scope = scope
        saveDialog.selectedFile = saveDialog.currentFolder + "/"
            + (scope === "keyboard" ? backend.keyboardFileName() : backend.profileFileName())
        saveDialog.open()
    }
    function restoreFrom(scope) {
        restoreDialog.scope = scope
        restoreDialog.open()
    }

    FileDialog {
        id: saveDialog
        objectName: "saveProfileDialog"
        property string scope: "profile"
        title: scope === "keyboard" ? qsTr("Save all profiles to file") : qsTr("Save profile to file")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Magnetar profiles (*.json)"), qsTr("All files (*)")]
        defaultSuffix: "json"
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        onAccepted: scope === "keyboard" ? backend.saveKeyboardFile(selectedFile) : backend.saveProfileFile(selectedFile)
    }

    FileDialog {
        id: restoreDialog
        objectName: "restoreProfileDialog"
        property string scope: "profile"
        title: scope === "keyboard" ? qsTr("Restore all profiles from file") : qsTr("Restore profile from file")
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("Magnetar profiles (*.json)"), qsTr("All files (*)")]
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        onAccepted: scope === "keyboard" ? backend.restoreKeyboardFile(selectedFile) : backend.restoreProfileFile(selectedFile)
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
            // The app's copy (offline) takes changes too, except what needs the board itself.
            readonly property bool live: backend.editable && !backend.restarting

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
                                fullName: true
                                AppComboBox {
                                    id: keyboardBox
                                    objectName: "keyboardChoiceBox"
                                    Layout.fillWidth: true
                                    Layout.preferredWidth: 300 * ui.unit
                                    Layout.maximumWidth: 300 * ui.unit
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
                            SettingRow {
                                objectName: "wasdSwap"
                                visible: frame.shown && page.has("wasdSwap")
                                enabled: frame.live
                                name: qsTr("Swap WASD and Arrows")
                                value: !!backend.baseValues.wasdSwap
                                onToggled: (on) => backend.setBaseValue("wasdSwap", on ? 1 : 0)
                            }
                            SettingRow {
                                objectName: "antiMistouch"
                                visible: frame.shown && page.has("antiMistouch")
                                enabled: frame.live
                                name: qsTr("Anti-Mistouch")
                                value: !!backend.baseValues.antiMistouch
                                onToggled: (on) => backend.setBaseValue("antiMistouch", on ? 1 : 0)
                            }
                            NumberRow {
                                visible: frame.shown && page.has("debounce")
                                enabled: frame.live
                                name: qsTr("Debounce")
                                setting: "debounce"
                                box.textFromValue: (v) => qsTr("%1 ms").arg(v)
                            }
                            // Levels shown in ms: one step (Model::rtStabilityStepMs) each, 0 = off.
                            NumberRow {
                                visible: frame.shown && page.has("rtStability")
                                enabled: frame.live
                                name: qsTr("Rapid Trigger stability")
                                setting: "rtStability"
                                box.textFromValue: (v) => qsTr("%1 ms").arg(v * backend.features.rtStabilityStepMs)
                            }
                        }
                    }

                    Card {
                        objectName: "calibrationSection"
                        visible: frame.shown && backend.features.calibration
                        enabled: backend.connected && !backend.restarting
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

                    // The active profile, or every profile, to a file and back; a restore keeps
                    // what it replaces in an automatic backup. Offline, the app's copy can go back
                    // to the keyboard's last known state.
                    Card {
                        objectName: "profileBackupSection"
                        visible: frame.shown
                        enabled: frame.live
                        title: qsTr("Backup")
                        Rows {
                            // The two rows' buttons would touch: the gap the stacked buttons have.
                            spacing: 6 * ui.unit
                            BackupRow {
                                name: qsTr("Active profile")
                                kind: "profile"
                                saveName: "saveProfileButton"
                                restoreName: "restoreProfileButton"
                            }
                            BackupRow {
                                name: qsTr("All %1 profiles").arg(backend.profileCount)
                                kind: "keyboard"
                                saveName: "saveKeyboardButton"
                                restoreName: "restoreKeyboardButton"
                            }
                        }
                        // Offline: the app's copy back to the keyboard's last known state.
                        ColumnLayout {
                            objectName: "lastKnownRow"
                            Layout.fillWidth: true
                            visible: backend.offline
                            spacing: 6 * ui.unit
                            Label {
                                objectName: "lastKnownLabel"
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: isNaN(backend.lastKnownTime) ? qsTr("Last known state")
                                      : qsTr("Last known state: %1").arg(backend.lastKnownTime.toLocaleString(Qt.locale(), Locale.ShortFormat))
                            }
                            AppButton {
                                objectName: "resetLastKnownButton"
                                text: qsTr("Replace the app's state with it")
                                enabled: backend.appChanged && !backend.profileFileBusy
                                onClicked: backend.resetToLastKnown()
                            }
                        }
                        AppButton {
                            objectName: "undoRestoreButton"
                            kind: "quiet"
                            text: qsTr("Undo restore")
                            visible: backend.canUndoRestore
                            enabled: !backend.profileFileBusy
                            onClicked: backend.undoRestore()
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

                    // Wireless only: a wired board keeps them but doesn't use them.
                    Card {
                        objectName: "sleepSection"
                        visible: frame.shown && page.has("idleSleepBt")
                        enabled: frame.live
                        title: qsTr("Sleep (wireless)")
                        GridLayout {
                            Layout.fillWidth: true
                            columns: 3
                            columnSpacing: 8 * ui.unit
                            rowSpacing: 0
                            Item { Layout.fillWidth: true }
                            Label { text: qsTr("Bluetooth"); color: theme.secondary; Layout.alignment: Qt.AlignHCenter }
                            Label { text: qsTr("2.4 GHz"); color: theme.secondary; Layout.alignment: Qt.AlignHCenter }
                            Label {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                Layout.preferredHeight: page.rowHeight
                                verticalAlignment: Text.AlignVCenter
                                text: qsTr("Light sleep")
                                elide: Text.ElideRight
                            }
                            SleepBox { setting: "idleSleepBt" }
                            SleepBox { setting: "idleSleep24g" }
                            Label {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                Layout.preferredHeight: page.rowHeight
                                verticalAlignment: Text.AlignVCenter
                                text: qsTr("Deep sleep")
                                elide: Text.ElideRight
                            }
                            SleepBox { setting: "deepSleepBt" }
                            SleepBox { setting: "deepSleep24g" }
                        }
                    }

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
