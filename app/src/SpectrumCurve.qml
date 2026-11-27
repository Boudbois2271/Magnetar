// SPDX-License-Identifier: GPL-3.0-or-later
// The Visualiser's spectrum drawn as a smooth curve over a KeyboardView, lined up with the lit
// keys: band b sits over the board where the visualiser centres it (layout x 2 to 64, quarter key
// widths), and a height of 1 reaches the top row, as in Visualiser::colors(). A line in the
// theme's text colour with a thin halo in its background colour, so it reads over any key colour.
// It moves every screen frame, easing toward the newest spectrum, so it glides instead of
// jumping with each one. Drawn only; nothing is sent. Fill the view with it (anchors.fill: the view).
import QtQuick
import QtQuick.Shapes

Shape {
    id: curve

    required property Item view  // the KeyboardView under it
    property var levels: []      // mural.levels: 0…1 per band, low notes first

    readonly property real lineWidth: Math.max(3 * ui.unit, view.unit * 0.22)
    readonly property real haloWidth: lineWidth + 3 * ui.unit

    // Layout positions (quarter key widths) of the first and last band, as kFirstCentre and
    // kLastCentre in visualiser.cpp; the curve goes on flat to the board's edges.
    readonly property real firstCentre: 2
    readonly property real lastCentre: 64
    // Where a height lands, in layout rows: t of the six rows lit from the bottom, t = 0…6, at
    // the top of each row (the bottom row starts at 21, keys are 4 high, the F-keys stand apart).
    readonly property var rowEdges: [25, 21, 17, 13, 9, 5, 0]
    readonly property int samplesPerBand: 8

    function layoutY(level) {
        const t = Math.max(0, Math.min(1, level)) * 6
        const r = Math.min(5, Math.floor(t))
        return rowEdges[r] + (rowEdges[r + 1] - rowEdges[r]) * (t - r)
    }
    function toPoint(lx, level) {
        return Qt.point(view.inset + lx * view.unit, view.inset + layoutY(level) * view.unit)
    }

    // Monotone cubic through the band heights (Fritsch–Carlson): smooth, and never above or
    // below the bands around it, so the curve shows no peak the sound didn't have.
    function points(ys) {
        const n = ys.length
        if (n < 2)
            return []
        const d = []
        for (let i = 0; i < n - 1; ++i)
            d.push(ys[i + 1] - ys[i])
        const m = [d[0]]
        for (let i = 1; i < n - 1; ++i)
            m.push(d[i - 1] * d[i] <= 0 ? 0 : 2 / (1 / d[i - 1] + 1 / d[i]))
        m.push(d[n - 2])
        const step = (lastCentre - firstCentre) / (n - 1)
        const out = [toPoint(0, ys[0])]
        for (let i = 0; i < n - 1; ++i) {
            for (let s = 0; s < samplesPerBand; ++s) {
                const u = s / samplesPerBand, u2 = u * u, u3 = u2 * u
                const y = (2 * u3 - 3 * u2 + 1) * ys[i] + (u3 - 2 * u2 + u) * m[i]
                        + (-2 * u3 + 3 * u2) * ys[i + 1] + (u3 - u2) * m[i + 1]
                out.push(toPoint(firstCentre + (i + u) * step, y))
            }
        }
        out.push(toPoint(lastCentre, ys[n - 1]))
        out.push(toPoint(view.columns, ys[n - 1]))
        return out
    }
    // What is drawn: the levels, eased toward each frame. A step covers 63 % of the way to the
    // levels in `ease` seconds, whatever the screen's refresh rate.
    property var shown: []
    readonly property real ease: 0.03
    onLevelsChanged: if (levels.length < 2) shown = []
    FrameAnimation {
        running: curve.visible
        onTriggered: {
            const target = curve.levels.map(Number)
            const from = curve.shown.length === target.length ? curve.shown : target.map(() => 0)
            const k = 1 - Math.exp(-Math.min(frameTime, 0.1) / curve.ease)
            let moved = from !== curve.shown
            const next = from.map((v, i) => {
                const d = target[i] - v
                if (Math.abs(d) < 0.0005)
                    return target[i]
                moved = true
                return v + d * k
            })
            if (moved)
                curve.shown = next
        }
    }
    readonly property var path: points(shown)

    visible: levels.length > 1
    z: 1  // over the caps
    preferredRendererType: Shape.CurveRenderer  // smooth edges without multisampling

    ShapePath {
        strokeColor: theme.background
        strokeWidth: curve.haloWidth
        fillColor: "transparent"
        capStyle: ShapePath.RoundCap
        joinStyle: ShapePath.RoundJoin
        PathPolyline { path: curve.path }
    }
    ShapePath {
        strokeColor: theme.foreground
        strokeWidth: curve.lineWidth
        fillColor: "transparent"
        capStyle: ShapePath.RoundCap
        joinStyle: ShapePath.RoundJoin
        PathPolyline { path: curve.path }
    }
}
