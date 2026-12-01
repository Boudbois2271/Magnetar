// SPDX-License-Identifier: GPL-3.0-or-later
// Shown after plugging in when the keyboard, the app's copy and the keyboard's last known state
// don't agree (backend.reconcile; the lighting never asks). Exports save one state to a file and
// leave the question open; every other button does what it says and settles it. It can't be
// dismissed otherwise.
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

    readonly property string kind: backend.reconcile
    readonly property bool appAhead: kind === "appChanged" || kind === "both"
    readonly property bool lastKnownDiffers: kind === "keyboardChanged" || kind === "both"
    readonly property real columnWidth: 460 * ui.unit
    readonly property real gap: 8 * ui.unit

    // A choice whose label wraps (the French ones are long).
    component ChoiceButton: AppButton {
        id: choice
        Layout.fillWidth: true
        implicitWidth: 0  // the layout gives the width; the label wraps in it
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

    // Saves one state (source: "keyboard", "app", "lastKnown") to a file; the dialog stays open.
    component ExportButton: ChoiceButton {
        required property string source
        objectName: "reconcileExport_" + source
        onClicked: {
            exportDialog.source = source
            exportDialog.title = text
            exportDialog.selectedFile = exportDialog.currentFolder + "/" + backend.reconcileFileName(source)
            exportDialog.open()
        }
    }

    // The heading sits in the body: a long wrapped Material title makes a sizing loop.
    ColumnLayout {
        spacing: 12 * ui.unit
        Label {
            objectName: "reconcileTitle"
            Layout.preferredWidth: dialog.columnWidth
            wrapMode: Text.WordWrap
            font.pixelSize: ui.section
            font.weight: Font.DemiBold
            text: dialog.kind === "appChanged" ? qsTr("The keyboard's state doesn't match the app's")
                  : dialog.kind === "keyboardChanged" ? qsTr("The keyboard's state differs from its last known state")
                  : qsTr("The keyboard's state matches neither the app's nor its last known state")
        }
        ColumnLayout {
            Layout.preferredWidth: dialog.columnWidth
            spacing: 2 * ui.unit
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: theme.secondary
                visible: dialog.appAhead
                text: qsTr("App's state is ahead of the keyboard's")
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: theme.secondary
                visible: dialog.lastKnownDiffers
                text: qsTr("Last known state: %1").arg(Qt.formatDate(backend.lastKnownTime, "yyyy/MM/dd"))
            }
        }
        ColumnLayout {
            Layout.preferredWidth: dialog.columnWidth
            spacing: dialog.gap
            enabled: !backend.reconcileBusy
            RowLayout {
                Layout.fillWidth: true
                spacing: dialog.gap
                ExportButton {
                    source: "keyboard"
                    text: qsTr("Export keyboard's state")
                }
                ExportButton {
                    source: dialog.appAhead ? "app" : "lastKnown"
                    text: dialog.appAhead ? qsTr("Export app's state") : qsTr("Export last known state")
                }
            }
            ExportButton {
                visible: dialog.kind === "both"
                Layout.fillWidth: false
                Layout.preferredWidth: (dialog.columnWidth - dialog.gap) / 2
                Layout.alignment: Qt.AlignHCenter
                source: "lastKnown"
                text: qsTr("Export last known state")
            }
        }
        ColumnLayout {
            Layout.preferredWidth: dialog.columnWidth
            spacing: dialog.gap
            enabled: !backend.reconcileBusy
            ChoiceButton {
                objectName: "reconcileLoadButton"
                visible: dialog.kind === "keyboardChanged"
                text: qsTr("Load the keyboard's new state")
                onClicked: backend.reconcileLoad()
            }
            ChoiceButton {
                objectName: "reconcileRestoreButton"
                visible: dialog.kind === "keyboardChanged"
                text: qsTr("Restore the keyboard to last known state")
                onClicked: backend.reconcileWrite("lastKnown")
            }
            ChoiceButton {
                objectName: "reconcileWriteButton"
                visible: dialog.kind === "appChanged"
                text: qsTr("Write changes to the keyboard")
                onClicked: backend.reconcileWrite("app")
            }
            ChoiceButton {
                objectName: "reconcileLoadKeyboardButton"
                visible: dialog.appAhead
                text: qsTr("Load the keyboard's state")
                onClicked: backend.reconcileLoad()
            }
            ChoiceButton {
                objectName: "reconcileLoadAppButton"
                visible: dialog.kind === "both"
                text: qsTr("Load the app's state")
                onClicked: backend.reconcileWrite("app")
            }
            ChoiceButton {
                objectName: "reconcileLoadLastKnownButton"
                visible: dialog.kind === "both"
                text: qsTr("Load last known state")
                onClicked: backend.reconcileWrite("lastKnown")
            }
        }
        Label {
            objectName: "reconcileStatus"
            Layout.preferredWidth: dialog.columnWidth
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
        property string source
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("Magnetar keyboards (*.json)"), qsTr("All files (*)")]
        defaultSuffix: "json"
        currentFolder: StandardPaths.writableLocation(StandardPaths.DocumentsLocation)
        onAccepted: backend.reconcileExport(source, selectedFile)
    }
}
