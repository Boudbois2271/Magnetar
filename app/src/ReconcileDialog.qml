// SPDX-License-Identifier: GPL-3.0-or-later
// Shown after plugging in when the keyboard, the app's copy and the keyboard's last known state
// don't agree (backend.reconcile). Three ways out, each saying which side gets replaced; it can't
// be dismissed otherwise.
import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "reconcileDialog"
    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
    closePolicy: Popup.NoAutoClose
    visible: backend.reconcile !== ""
    background: Rectangle {
        radius: theme.radius
        color: theme.overlay
    }
    Overlay.modal: Rectangle { color: Qt.alpha(theme.background, 0.7) }

    // The app has changes of its own (with or without the keyboard changed elsewhere).
    readonly property bool appChanged: backend.reconcile === "appChanged" || backend.reconcile === "both"
    readonly property string since: isNaN(backend.lastKnownTime) ? "" : backend.lastKnownTime.toLocaleString(Qt.locale(), Locale.ShortFormat)

    // A full-width choice whose label wraps (the French ones are long).
    component ChoiceButton: AppButton {
        id: choice
        Layout.fillWidth: true
        implicitWidth: 0  // the column gives the width; the label wraps in it
        implicitHeight: Math.max(34 * ui.unit, wrapped.implicitHeight + 16 * ui.unit)
        contentItem: Label {
            id: wrapped
            text: choice.text
            wrapMode: Text.WordWrap
            color: theme.foreground
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    // The heading sits in the body: a long wrapped Material title makes a sizing loop.
    ColumnLayout {
        spacing: 12 * ui.unit
        Label {
            objectName: "reconcileTitle"
            Layout.preferredWidth: 460 * ui.unit
            wrapMode: Text.WordWrap
            font.pixelSize: ui.section
            font.weight: Font.DemiBold
            text: backend.reconcile === "appChanged" ? qsTr("The keyboard's state doesn't match the app's")
                  : backend.reconcile === "keyboardChanged" ? qsTr("The keyboard's state differs from its last known state")
                  : qsTr("The keyboard's state matches neither the app's nor its last known state")
        }
        Label {
            Layout.preferredWidth: 460 * ui.unit
            wrapMode: Text.WordWrap
            color: theme.secondary
            text: backend.reconcile === "appChanged" ? qsTr("%1 doesn't have the changes made in the app while it was unplugged.").arg(backend.boardName)
                  : backend.reconcile === "keyboardChanged" ? qsTr("%1 was changed outside this app since %2.").arg(backend.boardName).arg(dialog.since)
                  : qsTr("The app has changes made while %1 was unplugged, and %1 was changed outside this app since %2.").arg(backend.boardName).arg(dialog.since)
        }
        ColumnLayout {
            Layout.preferredWidth: 460 * ui.unit
            spacing: 8 * ui.unit
            enabled: !backend.reconcileBusy
            ChoiceButton {
                objectName: "reconcileExportButton"
                text: dialog.appChanged ? qsTr("Export the app's changes to a file, then load the keyboard's state")
                                        : qsTr("Export the app's outdated state to a file, then load the keyboard's state")
                onClicked: {
                    exportDialog.selectedFile = exportDialog.currentFolder + "/" + backend.keyboardFileName()
                    exportDialog.open()
                }
            }
            ChoiceButton {
                objectName: "reconcileWriteButton"
                text: dialog.appChanged ? qsTr("Write the app's changes to the keyboard")
                                        : qsTr("Write the last known state back to the keyboard")
                onClicked: backend.reconcileWrite()
            }
            ChoiceButton {
                objectName: "reconcileLoadButton"
                text: dialog.appChanged ? qsTr("Discard the app's changes and load the keyboard's state")
                                        : qsTr("Load the keyboard's new state")
                onClicked: backend.reconcileLoad()
            }
        }
        Label {
            objectName: "reconcileStatus"
            Layout.preferredWidth: 460 * ui.unit
            wrapMode: Text.WordWrap
            font.pixelSize: ui.small
            visible: text !== ""
            color: backend.reconcileBusy ? theme.secondary : theme.error
            text: backend.reconcileBusy ? qsTr("Writing to the keyboard…")
                  : backend.reconcileError !== "" ? qsTr("Stopped: %1").arg(backend.reconcileError) : ""
        }
    }

    FileDialog {
        id: exportDialog
        objectName: "reconcileExportDialog"
        title: qsTr("Export the app's state to a file")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Magnetar keyboards (*.json)"), qsTr("All files (*)")]
        defaultSuffix: "json"
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        onAccepted: backend.reconcileExport(selectedFile)
    }
}
