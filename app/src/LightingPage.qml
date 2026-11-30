// SPDX-License-Identifier: GPL-3.0-or-later
// Lighting: on/off and brightness, effect and speed, colour or rainbow, and the colour of each
// key under the Custom effect: with keys selected on the drawing, the colour controls set those
// keys instead of the whole board. Controls show what the keyboard reported; a control being
// dragged or edited keeps the user's value until they let go.
// Visualiser, last in the effect list, is not the board's: it is the Mural visualiser (`mural`),
// streamed by the app while it is open; rainbow and colour then set its colours. The board keeps
// its own effect underneath and goes back to it when another effect is picked. Its background
// (every key a colour where no bar lights it) has a switch, a brightness of its own and a colour:
// the picker's Background tab. A board with its own music visualiser instead of Mural frames
// (features.mural false, visualiserBands) draws the bars itself, in its rainbow: no colour or
// background there. Effects, ranges and per-key colours follow the board's model.
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    objectName: "lightingPage"

    // ---- selection: keys whose own colour is being set ---------------------
    property var selection: []  // key IDs, in the order they were picked
    // A click selects only that key, or clears it when it is the only one selected; Ctrl or
    // Shift adds it, or takes it out. A box selects the keys in it; with Ctrl or Shift it adds
    // them. As on the Keys page.
    function click(id, modifiers) {
        if (modifiers & (Qt.ControlModifier | Qt.ShiftModifier)) {
            const i = page.selection.indexOf(id)
            let s = page.selection.slice()
            if (i >= 0)
                s.splice(i, 1)
            else
                s.push(id)
            page.selection = s
        } else if (page.selection.length === 1 && page.selection[0] === id) {
            page.selection = []
        } else {
            page.selection = [id]
        }
    }
    function box(ids, modifiers) {
        if (modifiers & (Qt.ControlModifier | Qt.ShiftModifier))
            page.selection = page.selection.concat(ids.filter(id => page.selection.indexOf(id) < 0))
        else
            page.selection = ids.slice()
    }
    function select(ids) {
        page.selection = ids.slice()
    }
    function allKeys() {
        return backend.layout.map(k => k.id)
    }

    readonly property bool perKey: page.selection.length > 0
    readonly property bool perKeyColors: backend.features.perKeyColors
    readonly property bool visualiserOn: mural.on && backend.features.visualiser
    // The board draws the bars itself (band levels): their colour and background are its own.
    readonly property bool onBoardBars: page.visualiserOn && !backend.features.mural
    readonly property bool customOn: !page.visualiserOn && backend.effect === backend.customEffect
    readonly property var keyColors: backend.colorsReady ? backend.keyColors : ({})
    // The colour every selected key has, or "" when they differ.
    readonly property var picked: page.selection.map(id => page.keyColors[String(id)]).filter(c => c !== undefined)
    readonly property string shared: page.picked.length > 0 && page.picked.every(c => c === page.picked[0]) ? page.picked[0] : ""
    // With the visualiser's background on, what the picker sets: 0 the bars, 1 the background.
    property int colorTab: 0
    readonly property bool backgroundTabs: page.visualiserOn && !page.onBoardBars && mural.background && !page.perKey
    readonly property bool editingBackground: page.backgroundTabs && page.colorTab === 1
    // What the colour controls show: the selected keys' colour, or the board's.
    readonly property string shownColor: page.perKey ? page.shared
        : page.editingBackground ? mural.backgroundColor
        : page.visualiserOn ? mural.color : backend.color
    readonly property bool shownRainbow: page.visualiserOn ? mural.rainbow : backend.rainbow

    // A colour for the selected keys, or for the whole board when none is selected.
    function apply(color) {
        if (page.perKey)
            return backend.setKeyColors(page.selection, color)
        if (!page.visualiserOn)
            return backend.setColor(color)
        if (page.editingBackground)
            mural.backgroundColor = color
        else
            mural.color = color
        return true
    }

    // The board's effects in its model's order, then Visualiser when the board can show it.
    readonly property var effectNames: backend.effects.map(e => names.effectName(e.name))
        .concat(backend.features.visualiser ? [names.visualiser] : [])
    readonly property int visualiserEffect: backend.features.visualiser ? backend.effects.length : -1
    function effectIndex(id) {
        return backend.effects.findIndex(e => e.id === id)
    }
    readonly property int shownEffect: page.visualiserOn ? page.visualiserEffect : page.effectIndex(backend.effect)
    // An effect from the list: the visualiser, or one of the board's (which stops the visualiser).
    function setEffect(index) {
        if (index === page.visualiserEffect) {
            mural.on = true
        } else {
            mural.on = false
            backend.setEffect(backend.effects[index].id)
        }
    }
    // Black is "off" for a key; the board's colour has no black.
    readonly property var swatches: [
        "#ff0000", "#ff6a00", "#ffd000", "#00ff00", "#00ffc8", "#00a0ff",
        "#0000ff", "#8000ff", "#ff00c8", "#ffffff"
    ].concat(page.perKey ? ["#000000"] : [])
    readonly property real labelWidth: 140 * ui.unit  // fits "Key color" in French
    readonly property real rowHeight: 34 * ui.unit  // the app's control height
    readonly property real sliderWidth: 160 * ui.unit  // Brightness and Speed alike

    // The brightness levels offered: every step of a short scale; of a long one (the v2's 20,
    // barely told apart) 0, 1 and quarters. A level the board reports outside the list shows on
    // the nearest one, and is left as it is.
    readonly property var levels: {
        const max = backend.maxBrightness
        if (max <= 8)
            return Array.from({ length: max + 1 }, (_, i) => i)
        return [0, 1].concat([1, 2, 3, 4].map(q => Math.round(max * q / 4)))
    }
    function nearestLevel(value) {
        let best = 0
        for (let i = 1; i < page.levels.length; ++i)
            if (Math.abs(page.levels[i] - value) < Math.abs(page.levels[best] - value))
                best = i
        return best
    }

    // The drawing is the Keys page's (KeyboardView.pageWidth, the same room for the controls
    // under it), so the two match; only options taller than that room make it smaller.
    readonly property real drawingWidth: preview.pageWidth(frame.width, frame.height - frame.headerHeight - 2 * frame.spacing,
                                                            Math.max(preview.pageControls, options.implicitHeight))

    KeyNames { id: names }

    // A page action: an icon and a word, at the right of the header (as on the Keys page).
    component IconButton: AppButton {
        id: iconButton
        property string iconName
        property bool iconOnly: false  // in a narrow window: the word moves to a tooltip
        implicitWidth: iconRow.implicitWidth + (iconOnly ? 16 : 24) * ui.unit  // tighter around an icon alone
        ToolTip.visible: iconOnly && hovered
        ToolTip.text: text
        ToolTip.delay: 500
        contentItem: Item {
            implicitWidth: iconRow.implicitWidth
            implicitHeight: iconRow.implicitHeight
            Row {
                id: iconRow
                anchors.centerIn: parent
                spacing: 6 * ui.unit
                Icon {
                    anchors.verticalCenter: parent.verticalCenter
                    name: iconButton.iconName
                }
                Label {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: !iconButton.iconOnly
                    text: iconButton.text
                }
            }
        }
    }

    // The colour a key's LED shows, as read back: nothing with the lights or the effect off;
    // the per-key colours under Custom; a hue across the board for rainbow; else the global
    // colour. Brightness mixes it into the unlit cap: at 0 the cap looks unlit.
    // While a colour is being picked (not sent yet), the keys it will go to show it.
    function previewColor(k) {
        if (!backend.lightsOn)
            return ""
        if (page.visualiserOn)
            return page.visualiserColor(k.id)
        if (backend.effect === 0)
            return ""
        const draft = picker.dragging && picker.shown ? picker.liveColor : ""
        let led
        if (backend.effect === backend.customEffect)
            led = draft !== "" && page.selection.indexOf(k.id) >= 0 ? draft
                : backend.colorsReady ? backend.keyColors[String(k.id)] : undefined
        else if (backend.rainbow)
            led = Qt.hsva((k.x + k.w / 2) / 66, 1, 1, 1)
        else
            led = draft !== "" && !page.perKey ? draft : backend.color
        if (led === undefined)
            return ""
        const level = backend.maxBrightness > 0 ? Math.min(1, backend.brightness / backend.maxBrightness) : 1
        return Qt.tint(theme.capTop, Qt.alpha(led, level)).toString()
    }
    // A colour the visualiser sends, on the cap: its hue at full strength, mixed into the unlit
    // cap as much as the key is lit (the board's brightness is already in it).
    function visualiserColor(id) {
        const c = mural.colors[String(id)]
        if (c === undefined)
            return ""
        const led = Qt.color(c)
        const v = Math.max(led.r, led.g, led.b)
        if (v <= 0)
            return ""
        return Qt.tint(theme.capTop, Qt.rgba(led.r / v, led.g / v, led.b / v, v)).toString()
    }
    readonly property var keyById: {
        const m = {}
        for (const k of backend.layout)
            m[k.id] = k
        return m
    }

    // One column under the drawing, one option per row, each row the control height.
    PageLayout {
        id: frame
        // Nothing to show until the keyboard has been read once: no made-up values.
        visible: backend.ready
        enabled: backend.connected

        // The title, then the key colours' actions: back to the saved copy when the board's
        // colours differ from it (another tool, or keys reset on the board), Undo and Redo.
        RowLayout {
            Layout.fillWidth: true
            Layout.minimumHeight: frame.headerHeight
            Layout.maximumHeight: frame.headerHeight
            spacing: 8 * ui.unit
            PageTitle { text: qsTr("Lighting") }
            Item { Layout.fillWidth: true }
            AppButton {
                objectName: "restoreColors"
                visible: page.perKeyColors && backend.savedColorsDiffer
                kind: "primary"
                text: qsTr("Restore saved key colors")
                ToolTip.visible: hovered
                ToolTip.text: qsTr("The key colors on the board differ from the copy Magnetar saved.")
                ToolTip.delay: 500
                onClicked: backend.restoreSavedColors()
            }
            AppButton {
                objectName: "keepColors"
                visible: page.perKeyColors && backend.savedColorsDiffer
                text: qsTr("Keep the board's")
                onClicked: backend.keepBoardColors()
            }
            IconButton {
                objectName: "undoColors"
                visible: page.perKeyColors
                Layout.leftMargin: 16 * ui.unit
                iconName: "undo-2"
                iconOnly: frame.width < 640 * ui.unit || backend.savedColorsDiffer
                text: qsTr("Undo key colors")
                enabled: backend.canUndoColors
                onClicked: backend.undoColors()
            }
            IconButton {
                objectName: "redoColors"
                visible: page.perKeyColors
                iconName: "redo-2"
                iconOnly: frame.width < 640 * ui.unit || backend.savedColorsDiffer
                text: qsTr("Redo key colors")
                enabled: backend.canRedoColors
                onClicked: backend.redoColors()
            }
        }

        // What the board shows now; a click or a box picks keys to colour one by one.
        // The box takes in the drawing's drag margin, so a drag that starts there reaches it.
        Item {
            readonly property real margin: preview.dragMargin
            Layout.preferredWidth: preview.width + 2 * margin
            Layout.preferredHeight: preview.height + selectionBar.height + 2 * margin
            Layout.leftMargin: -margin
            Layout.topMargin: -margin
            Layout.bottomMargin: -margin

            KeyboardView {
                id: preview
                objectName: "lightingPreview"
                x: parent.margin
                y: parent.margin
                width: page.drawingWidth
                height: implicitHeight
                maxKeySize: 68 * ui.unit
                squareBottom: true
                labelFor: function (id) {
                    return backend.keymapReady ? names.capName(backend.keymap[0][String(id)]) : ""
                }
                colorFor: function (id) { return page.previewColor(page.keyById[id]) }
                selectedKeys: page.selection
                // Keys are picked to colour them one by one: not on a board without per-key colours.
                onKeyClicked: (id, modifiers) => { if (page.perKeyColors) page.click(id, modifiers) }
                onBoxSelected: (ids, modifiers) => { if (page.perKeyColors) page.box(ids, modifiers) }

                SpectrumCurve {
                    objectName: "spectrumCurve"
                    anchors.fill: parent
                    view: preview
                    levels: page.visualiserOn && mural.curve ? mural.levels : []
                }
            }

            // Attached under the plate, on the same surface.
            Rectangle {
                id: selectionBar
                x: preview.x
                y: preview.y + preview.height
                width: preview.width
                height: bar.implicitHeight + preview.inset
                bottomLeftRadius: theme.radius
                bottomRightRadius: theme.radius
                color: theme.plate

                BarRow {
                    id: bar
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.leftMargin: preview.inset
                    anchors.rightMargin: preview.inset

                    AppButton {
                        objectName: "lightingAllKeys"
                        visible: page.perKeyColors
                        text: qsTr("All keys")
                        onClicked: page.select(page.allKeys())
                    }
                    AppButton {
                        visible: page.perKeyColors
                        text: qsTr("Invert")
                        onClicked: page.select(page.allKeys().filter(id => page.selection.indexOf(id) < 0))
                    }
                    AppButton {
                        visible: page.perKey
                        text: qsTr("None")
                        onClicked: page.select([])
                    }
                    Label {
                        objectName: "lightingSelectedCount"
                        visible: page.perKey
                        Layout.leftMargin: 10 * ui.unit
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: page.selection.length === 1 ? qsTr("1 key selected")
                                                          : qsTr("%1 keys selected").arg(page.selection.length)
                        elide: Text.ElideRight
                        color: theme.secondary
                        font.features: { "tnum": 1 }
                    }

                    // Key colours only show under the Custom effect. Under the Visualiser with no
                    // key picked, the switch for its curve over the drawing (the app's own).
                    trailing: [
                        Label {
                            visible: page.visualiserOn && !page.perKey
                            text: qsTr("Spectrum curve")
                        },
                        AppSwitch {
                            objectName: "curveSwitch"
                            visible: page.visualiserOn && !page.perKey
                            checked: mural.curve
                            onToggled: {
                                mural.curve = checked
                                checked = Qt.binding(() => mural.curve)
                            }
                        },
                        Label {
                            objectName: "customHint"
                            visible: page.perKey && !page.customOn
                            text: qsTr("Custom effect is off")
                            color: theme.secondary
                        },
                        AppButton {
                            objectName: "switchToCustom"
                            visible: page.perKey && !page.customOn
                            kind: "primary"
                            text: qsTr("Switch to Custom")
                            onClicked: page.setEffect(page.effectIndex(backend.customEffect))
                        }
                    ]
                }
            }
        }

        // ---- the options: the settings, then the colour beside them -------------
        // In a narrow window the colour goes under the settings, unless that runs off the bottom
        // of a short window: then it stays beside them (squeezed), its swatches wrapping in the
        // room left and its hex field on its title's row.
        GridLayout {
            id: options
            objectName: "lightingOptions"
            readonly property real stackedHeight: settingsColumn.implicitHeight + options.rowSpacing + picker.naturalHeight
            readonly property bool squeezed: settingsColumn.implicitWidth + 32 * ui.unit + picker.leastWidth <= frame.width
                && options.stackedHeight > preview.pageControlsRoom(frame.height - frame.headerHeight - 2 * frame.spacing)
            readonly property bool stacked: settingsColumn.implicitWidth + 48 * ui.unit + picker.naturalWidth > frame.width
                                            && !options.squeezed
            readonly property real gap: options.squeezed ? 32 * ui.unit : 48 * ui.unit
            Layout.fillWidth: true
            columns: options.stacked ? 1 : 2
            columnSpacing: 0
            rowSpacing: 16 * ui.unit

            ColumnLayout {
                id: settingsColumn
                Layout.alignment: Qt.AlignTop
                spacing: 6 * ui.unit

                // Lights: a title carrying the switch.
                RowLayout {
                    Layout.minimumHeight: page.rowHeight
                    Layout.maximumHeight: page.rowHeight
                    spacing: 0
                    Label {
                        Layout.preferredWidth: page.labelWidth
                        text: qsTr("Lights")
                        font.pixelSize: ui.section
                        font.weight: Font.DemiBold
                    }
                    AppSwitch {
                        objectName: "lightsSwitch"
                        Layout.maximumHeight: page.rowHeight
                        Layout.leftMargin: -indicator.x  // the track lines up with the other controls
                        checked: backend.lightsOn
                        onToggled: backend.setLightsOn(checked)
                    }
                }
                RowLayout {
                    Layout.minimumHeight: page.rowHeight
                    Layout.maximumHeight: page.rowHeight
                    spacing: 12 * ui.unit
                    Label {
                        Layout.preferredWidth: page.labelWidth - parent.spacing
                        text: qsTr("Brightness")
                    }
                    Slider {
                        id: brightness
                        FocusRing {}
                        objectName: "brightnessSlider"
                        Layout.preferredWidth: page.sliderWidth
                        Layout.preferredHeight: page.rowHeight
                        Layout.leftMargin: -leftPadding - handle.width / 2  // the track lines up
                        // A position per level.
                        from: 0
                        to: page.levels.length - 1
                        readonly property int level: page.levels[Math.round(value)]
                        // No stepSize: Material would draw a tick dot per step.
                        onMoved: if (level !== backend.brightness) backend.setBrightness(level)
                        Binding on value {
                            when: !brightness.pressed
                            value: page.nearestLevel(backend.brightness)
                            restoreMode: Binding.RestoreNone
                        }
                    }
                    Label {
                        objectName: "brightnessValue"
                        text: (brightness.pressed ? brightness.level : backend.brightness) + " / " + backend.maxBrightness
                        font.features: { "tnum": 1 }
                    }
                }
                RowLayout {
                    Layout.minimumHeight: page.rowHeight
                    Layout.maximumHeight: page.rowHeight
                    spacing: 12 * ui.unit
                    Label {
                        Layout.preferredWidth: page.labelWidth - parent.spacing
                        text: qsTr("Effect")
                    }
                    AppComboBox {
                        objectName: "effectBox"
                        Layout.preferredWidth: 300 * ui.unit
                        model: page.effectNames
                        currentIndex: page.shownEffect
                        onActivated: (index) => page.setEffect(index)
                    }
                }
                // The visualiser has no speed: it follows the sound.
                RowLayout {
                    visible: !page.visualiserOn
                    Layout.minimumHeight: page.rowHeight
                    Layout.maximumHeight: page.rowHeight
                    spacing: 12 * ui.unit
                    Label {
                        Layout.preferredWidth: page.labelWidth - parent.spacing
                        text: qsTr("Speed")
                    }
                    Slider {
                        id: speed
                        FocusRing {}
                        objectName: "speedSlider"
                        Layout.preferredWidth: page.sliderWidth
                        Layout.preferredHeight: page.rowHeight
                        Layout.leftMargin: -leftPadding - handle.width / 2  // the track lines up
                        from: 0
                        to: backend.maxSpeed
                        // No stepSize: Material would draw a tick dot per step.
                        onMoved: backend.setSpeed(Math.round(value))
                        Binding on value {
                            when: !speed.pressed
                            value: backend.speed
                            restoreMode: Binding.RestoreNone
                        }
                    }
                    Label {
                        text: Math.round(speed.value) + " / " + backend.maxSpeed
                        font.features: { "tnum": 1 }
                    }
                }
                RowLayout {
                    visible: !page.onBoardBars
                    Layout.minimumHeight: page.rowHeight
                    Layout.maximumHeight: page.rowHeight
                    spacing: 0
                    Label {
                        Layout.preferredWidth: page.labelWidth
                        text: qsTr("Rainbow")
                    }
                    AppSwitch {
                        objectName: "rainbowSwitch"
                        Layout.maximumHeight: page.rowHeight
                        Layout.leftMargin: -indicator.x  // the track lines up with the other controls
                        checked: page.shownRainbow
                        onToggled: {
                            if (page.visualiserOn)
                                mural.rainbow = checked
                            else
                                backend.setRainbow(checked)
                            checked = Qt.binding(() => page.shownRainbow)
                        }
                    }
                }
                // The visualiser's background: a switch, then its own brightness on the same row.
                RowLayout {
                    objectName: "backgroundRow"
                    visible: page.visualiserOn && !page.onBoardBars
                    Layout.minimumHeight: page.rowHeight
                    Layout.maximumHeight: page.rowHeight
                    spacing: 0
                    Label {
                        Layout.preferredWidth: page.labelWidth
                        text: qsTr("Background")
                    }
                    AppSwitch {
                        id: backgroundSwitch
                        objectName: "backgroundSwitch"
                        Layout.maximumHeight: page.rowHeight
                        Layout.leftMargin: -indicator.x  // the track lines up with the other controls
                        checked: mural.background
                        onToggled: {
                            mural.background = checked
                            checked = Qt.binding(() => mural.background)
                        }
                    }
                    Slider {
                        id: backgroundBrightness
                        FocusRing {}
                        objectName: "backgroundBrightnessSlider"
                        visible: mural.background
                        Layout.preferredWidth: page.sliderWidth
                        Layout.preferredHeight: page.rowHeight
                        Layout.leftMargin: 12 * ui.unit - leftPadding - handle.width / 2
                        from: 0
                        to: page.levels.length - 1
                        readonly property int level: page.levels[Math.round(value)]
                        // No stepSize: Material would draw a tick dot per step.
                        onMoved: mural.backgroundBrightness = level
                        Binding on value {
                            when: !backgroundBrightness.pressed
                            value: page.nearestLevel(mural.backgroundBrightness)
                            restoreMode: Binding.RestoreNone
                        }
                    }
                    Label {
                        objectName: "backgroundBrightnessValue"
                        visible: mural.background
                        Layout.leftMargin: 12 * ui.unit
                        text: (backgroundBrightness.pressed ? backgroundBrightness.level : mural.backgroundBrightness)
                              + " / " + backend.maxBrightness
                        font.features: { "tnum": 1 }
                    }
                }
                // What the visualiser listens to: an audio device or an app's sound (the switch),
                // then which one; its drop-down list is at least the Effect box's width. The note
                // ends the row: the visualiser runs in the app, not on the board; while it can't
                // hear, the warning takes its place (a short window has no room for another row).
                RowLayout {
                    visible: page.visualiserOn
                    Layout.minimumHeight: page.rowHeight
                    Layout.maximumHeight: page.rowHeight
                    spacing: 6 * ui.unit
                    Label {
                        text: qsTr("Device")
                    }
                    AppSwitch {
                        objectName: "sourceKindSwitch"
                        Layout.maximumHeight: page.rowHeight
                        leftPadding: 0
                        rightPadding: 0
                        checked: mural.followApp
                        onToggled: {
                            mural.followApp = checked
                            checked = Qt.binding(() => mural.followApp)
                        }
                    }
                    Label {
                        text: qsTr("App")
                    }
                    AppComboBox {
                        id: sourceBox
                        objectName: "sourceBox"
                        Layout.preferredWidth: 180 * ui.unit
                        Layout.leftMargin: 6 * ui.unit
                        popup.width: Math.max(width, 300 * ui.unit)
                        model: mural.sources.map(s => s.key === "" && !mural.followApp ? qsTr("Default output")
                                                 : s.input ? qsTr("%1 (input)").arg(s.label) : s.label)
                        currentIndex: mural.sourceIndex
                        displayText: count === 0 ? qsTr("No app playing")
                                     : currentIndex < 0 ? qsTr("Choose an app") : currentText
                        onActivated: (index) => {
                            mural.chooseSource(index)
                            currentIndex = Qt.binding(() => mural.sourceIndex)
                        }
                    }
                    component Note: Label {
                        Layout.preferredWidth: 120 * ui.unit
                        Layout.leftMargin: 6 * ui.unit
                        font.pixelSize: Math.round(12 * ui.unit)
                        wrapMode: Text.WordWrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                    }
                    Note {
                        objectName: "visualiserNote"
                        visible: mural.hearing
                        text: qsTr("Needs the app open")
                        color: theme.secondary
                    }
                    Note {
                        objectName: "visualiserNoSound"
                        visible: !mural.hearing
                        text: qsTr("Can't hear the computer's sound")
                        color: theme.error
                    }
                }
            }

            // The colour: the board's, or the selected keys'.
            ColorPicker {
                id: picker
                objectName: "colorPicker"
                // On-board bars come in the board's own rainbow.
                visible: !page.onBoardBars || page.perKey
                Layout.alignment: Qt.AlignTop
                Layout.leftMargin: options.stacked ? 0 : options.gap
                Layout.fillWidth: true
                Layout.maximumWidth: naturalWidth
                title: page.perKey ? qsTr("Key color") : qsTr("Color")
                compact: options.squeezed
                color: page.shownColor
                classics: page.swatches
                tabs: page.backgroundTabs ? [qsTr("Bars"), qsTr("Background")] : []
                tab: page.colorTab
                onTabActivated: (index) => page.colorTab = index
                // With rainbow on, the board's colour is the one it goes back to.
                markCurrent: page.perKey || page.editingBackground || !page.shownRainbow
                onPicked: (color) => { if (!page.apply(color)) picker.sync() }
            }
        }
        Item { Layout.fillHeight: true }
    }
}
