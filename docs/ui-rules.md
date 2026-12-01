# UI rules

How Magnetar's pages are built. Every UI correction I make becomes a rule here, so it never has to
be made twice. Rules marked *(test)* fail `bin/test` when broken; the rest are checked with
screenshots (end of this file). R1–R8 are my desktop review in `docs/ui-plan.md`.

## Sizes and colours

- Lengths are `n * ui.unit`, font sizes `Math.round(n * ui.unit)`, n being the size at 14 px body
  text (`ui` = the desktop's text size). No bare pixel sizes in QML.
- Colours come from `theme` (Omarchy `colors.toml`, light and dark). Hard-code only real LED colours
  and the text drawn on them; legends on LED colours reach WCAG 4.5:1 against the drawn cap.
- One control height: 34 u (buttons, segments, boxes, option rows).

## Layout

- Pages don't scroll. Lay out in columns; only a list that grows scrolls, in its own box, and a list
  that fits shows no scrollbar. *(test)*
- Every page fits at the default window, half (960 × 1030) and a third (640 × 1030) of a 1080p
  screen, and a short tiled window (1028 × 574), in English and French, with 12 px text. *(test:
  `pagesFitTheDefaultWindow`)*
- A narrow window reflows, it never clips: bars wrap, the colour picker goes under the options, the
  Macros list goes above the editor, the Advanced key list under the keyboard. Prefer the smallest
  change that fits (e.g. one button wraps, not the whole row).
- No two visible controls overlap (what is drawn: background, track, label). *(test)*
- A control sits next to its label, not half a page away; option rows are 34 u high, 6 u apart,
  every row the same height (R3, R6).
- Controls under a keyboard drawing sit right under its selection bar, never anchored to the page
  bottom, so they don't jump (R2).
- A label that names a box shows in full; the box shrinks instead (Settings → Keyboard to use:
  `OptionRow.fullName`, box at most 300 u).
- A layout choice that depends on sizes (wrap or not, one or two columns) is made once the layout
  has settled (`Qt.callLater`), never as a binding the page's own layout depends on: such a loop
  spins forever (it hung a test run).

## Spacing

- Filled buttons (primary, secondary) are at least 6 u apart, side by side or stacked. *(test:
  `kButtonGap` in `tests/tst_app.cpp`)*
- Bars of buttons use 6 u spacing.
- A pair of buttons for one option (Backup's Save… / Restore…) sits 8 u apart. When the label and
  both don't fit on one line, only the second button wraps under the first; stacked, both take one
  width and sit 6 u apart, with 6 u of air above and below the row.
- Rows of button pairs are 6 u apart, so buttons in neighbouring rows never touch.
- Joined chips (`Segmented`, tab bars, the profile picker) touch on purpose; quiet (text-only)
  buttons in list rows (macro steps' ↑ ↓ ✕) are exempt from the gap.

## Pages

- Sidebar order: Keys, Lighting, Macros, Settings (R4). Mural has no entry while no effect is being
  worked on.
- Keys holds the Action, Travel and Advanced tabs around one shared selection and one keyboard
  drawing; per-key colour lives on Lighting (R8).
- Calibration is pushed from Settings, not a sidebar page.
- A page or control appears when it works on the board, never as a placeholder; what the board's
  model lacks is hidden.

## Behaviour

- Show only values read back from the board (offline: the app's copy, said so).
- The user knows what they're doing: never grey out, warn about or ask to confirm a choice that
  merely looks odd; block only what can't work on the board.
- A plain click on the only selected key deselects it; on one of several it keeps only that key (R1).
- While recording a macro, the newest step shows on top (R5).
- Every control shows keyboard focus (`FocusRing`); keys are reachable with Tab.

## Text

- Every visible string is `qsTr()` with a French entry in `app/src/i18n/fr.json`. *(test)*
- App text uses American spelling ("color"); code comments and docs keep British (R3b).
- No platform-specific symbols (no Mac ⌘) (R7).
- Text on small keycaps is short enough to fit a 1u key at the minimum window (MT, TG, RL…); the
  editor and lists keep the full names.

## Checking a UI change

1. `bin/test` (fit, overlaps, gaps, French strings).
2. Screenshots of the page touched, both languages, dark and light themes:
   `MAGNETAR_SUITES=app MAGNETAR_SCREENSHOTS=<dir> MAGNETAR_SHOT_PAGES=<page> bin/test screenshots`.
   Look at them before calling the change done.
3. A new correction from me: add its rule here in the same commit, and a test when it can be measured.
