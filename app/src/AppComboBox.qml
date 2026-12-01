// SPDX-License-Identifier: GPL-3.0-or-later
// A drop-down list at the app's one control height (34 u), the height of buttons and chips. Its
// list sits on a theme surface: Material's elevated popup background doesn't paint here.
// The shown text ends in "…" when the box is too narrow: Material's TextField can't elide, and no
// AppComboBox is editable.
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

ComboBox {
    id: control
    implicitHeight: 34 * ui.unit
    contentItem: Text {
        leftPadding: control.Material.textFieldHorizontalPadding
        text: control.displayText
        font: control.font
        color: control.enabled ? control.Material.foreground : control.Material.hintTextColor
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    popup.background: Rectangle {
        radius: theme.radius
        color: theme.overlay
        border.color: theme.chipHover
    }
    FocusRing {}
}
