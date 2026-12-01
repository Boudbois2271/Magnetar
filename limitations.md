# Limitations and open questions

Things touched but not finished, known issues, and doubts. Remove an entry once it is solved and
reflected in `akko-protocol.md`.

## Protocol gaps

### Partly decoded
- **Macros** (`akko-capture7.txt`): blob, actions and binding decoded (`akko-capture7.txt`, `7b`).
  A key bound past the last macro sends one empty mouse report and nothing else;
  modifier steps (dir `10`/`90`) work on the board, but the firmware sends the modifier on interface 0
  and the keys on interface 1 (NKRO), so on Linux (Hyprland) the modifier doesn't apply: a Shift+A
  macro types "a" (seen again on the board). Workaround: a shortcut in Keys → Action.
  Pressing the key again while its macro plays restarts it; the cut-off run's pending steps (e.g.
  the Shift release) are never sent. Directories over 56 bytes are read in packets, as the vendor
  app does (`akko-capture13.txt`). Mouse steps (dir `20`/`a0`): left button only captured.

### Not captured at all
- **Combo Optimization**: the toggle is decoded; what it does is not known, and no public doc,
  review or forum post explains it (see `akko-protocol.md` Base Functions).
- **Adaptive Calibration vs bottom drift**: most likely the vendor's documented "Dynamic
  Calibration" (the board re-calibrates travel by itself), which fits the drift we saw; not tested
  on the board (would need calibration read-backs with it off).
- `82 xx` read blocks and `82 01` (`11 00 00 00 00 59`) are unknown; they are not Base Functions.

### Captured but not decoded
- **Mural**: the app streams an audio visualiser only (no paint or still-image page: Lighting's
  per-key colours already store a still). How long the board keeps the last frame was only timed
  by eye (1–3 s; about 4 s on video after a kill), and there is no stop command, so
  after another effect is picked or the app quits the board keeps the last frame that long before its own effect comes back; frames more than 6 packets long can't happen (83 LEDs × 4 B at most). Between
  ~1 s streaming sessions the board gets no frames for ~60 ms (longer while an action runs), far
  under that fallback. Audio source (Lighting, Source row): a device (the default output, a
  named output through its monitor, or an input) or one app's sound (`pa_stream_set_monitor_stream`
  on its sink input). The capture reads the server's sinks, sources and sink inputs on every
  change (libpulse subscribe) and reopens where the target now is. Default output switching
  checked on the board; the source picker used in the app on the board
  (devices, inputs, one app among several, unplug/replug, choices kept across restarts).
  An app is known by its streams' `application.name`: two apps with the same name are one entry,
  and an app that renames its stream is a new entry. An app playing several streams (browser
  tabs) is heard through one of them only: the newest that isn't paused. A device or app that
  isn't there stays chosen and listed under its saved label. Following an app that isn't playing
  counts as silence, not as "can't hear".
  The board shows Mural frames as sent, ignoring its brightness: the app scales the colours by
  the board's brightness itself (linearly; the board's own curve for effects is not known).
  The Visualiser background has its own brightness on the same 0–20 scale, also linear; it goes
  dark only with the lights off. Bars and background brightness checked on the board
  (independent, change as intended).
  The spectrum curve over the app's drawings (Lighting, Mural) eases toward each spectrum every
  screen frame (FrameAnimation); it was seen gliding smoothly in the running app with the board. Its CPU cost at 144 Hz wasn't measured.
  Visualiser is an app effect, not the board's: `magctl` and the bar widget show the board's own
  effect underneath while it runs, and setting an effect there doesn't stop it.
- **DKS stage bits** (`02` down, `04` hold, `08` up) fit five captured cases (captures 10, 11).
  `04` alone and `08` alone are dropped by the board (read back `00`, the key types nothing).
- **System (`07`) actions** in the keymap: guessed from the factory Fn layer only; the System &
  Shortcuts tab gave a plain RGui key, not `07`. Lighting (`08`), mouse 4/5, media and "www" (`11`)
  actions are SEEN (`akko-capture13.txt`); Magnetar offers all but "www"; lighting, mouse back/forward and media used on the board.
  "www" types `r`, the vendor's URL and Enter (`akko-capture14.txt`), so Magnetar leaves it out.
  `08 09 nn` (select effect) is not in the vendor's list; seen on the board only as the factory Fn keys.
  Lighting on/off (`07 00 00 0b`, factory Fn+L, checked on the board) is offered under
  Action → Lighting (named on the drawing, restored by profile backup on any key); assigned to another
  key on Fn1 by Magnetar works on the board. The app can't see it toggled, as it sends no report.
- **Layer reset** `11 LL` payload `01`: SEEN on Default, Fn and Fn1 (`akko-capture14.txt`). The Fn read
  after it matches our factory Fn table (`tests/fixtures/vendor-actions.txt`). Fn1's reset was captured
  on an unmodified layer, so its effect wasn't seen; the read after it matches our factory Fn1
  table (a copy of Default). Magnetar's Fn1 reset used on the board.
- **Key calibration**: Finish (`94 04`) is understood, but the stored bottom of F12 after a full
  press (2225) is not exactly the lowest `94 02` min seen (2204). The bit-15 flag in `94 02` is a
  unknown (not "reached bottom": it is set on untouched keys too). Bottom drift between sessions is
  guessed to be Adaptive Calibration. Calibration mode stops the keys typing.
- **Calibration timeout**: when the app is killed mid-session (no Finish), the keys stay dead for
  15 s or more, until the next command from any tool (a read is enough). How long the board
  waits on its own is not known. Magnetar sends Finish on quit, on leaving the page and on errors.
- `84 11` (`01`), `84 13` (`00 b4`), `84 1d`/`84 1e` (`00`), `84 20` (`01`), `85 00`, `87 00`, `a6 ff`: unknown.

### Units
- Travel is 0.005 mm per unit, confirmed against the UI by actuation, RT and dead-zone writes
  (`akko-capture3.txt`).
- Trailing byte of the `13`/`19` entries: always `00`, meaning unknown. Magnetar writes back what it read.
- Factory travel values: `akko-capture2.txt` reads 0.6 mm (matching the UI); `akko-capture.txt` read
  1.00 mm on 83 keys (and `0028` on another read). Where 1.00 came from isn't known; the board under test
  had 1.00 mm on every key.

## Existing tooling (`magctl`, widget)

- Omarchy only loads plugins from `~/.config/omarchy/plugins/`, which a package can't write to:
  `bin/package` links the packaged widget there, so installing the `.pkg.tar.zst` by other means
  leaves it unlinked. The running shell keeps the widget QML it loaded: `bin/package` always runs
  `omarchy-shell shell rescanPlugins` (a reinstall behind an unchanged link went unnoticed: after the
  `magctl` rename the shell still ran the old `akkoctl` QML and showed "not connected"). Installing
  the package by other means needs that rescan (or a shell restart). Used after `bin/package`: the widget (linked from the package)
  changes profile and colour, and Magnetar catches up when its window regains focus. A dev
  `~/.local/bin/magctl` (from `bin/install`) wins over the packaged one, in the widget
  and in most shells' `PATH`, and goes stale unless reinstalled.
- The CLI's `state.json`: other keys are kept as written, but a file that isn't a valid JSON object
  is replaced by `{"lastBrightness": N}` on the next save (as the Python version did).
- The CLI's behaviour is pinned to recorded runs of the old Python tool
  (`tests/fixtures/python-cli.jsonl`), against a fake keyboard. Real-board checks were done by hand.
- The widget depends on Omarchy's own QML modules
  (`qs.Commons`, `qs.Ui`), so it only runs inside Omarchy's shell.
- The widget shows the colour picker on profile 1 only.
- `profileCount()` reads `82 0F` payload[3]. Only one sample (value 3) backs that offset; a value
  outside 1–8 falls back to 3.
- `transact()` matches responses on `cmd`/`sub`/packet index, not `arg` (which only advanced keys use).
- The CLI covers profile, global lighting (`10/90 00`, `04/84 01`), the keymap (`83/03/11 LL`) and
  the Base Functions settings (`04/84 15–19`); travel, advanced keys, macros, per-key colours and
  calibration are app-only. `magctl key` (set and `factory`) and `settings
  win-key-lock` worked on the board; `keymap` and the other settings are tested against the fake
  keyboard only. After `settings polling-rate` the keyboard re-enumerates, so
  the other three values printed are the ones read before the write. Keys are named by hex ID, not
  by label. `magctl key` refuses the GUESS action forms (`07`, `09`, `08 09`) unless they are the
  key's factory action.

## Magnetar (desktop app)

- Settings → Backup: the Save… / Restore… buttons are 8 units apart, and Restore… goes under
  Save… when the name and both buttons don't fit: checked on my desktop (2026-12-01), keep it.
  The "Active profile" and "All N profiles" rows have a 6-unit vertical gap (checked on my
  desktop, 2026-12-01).
- Settings → Keyboard to use: the label shows in full in a narrow window, the box shrinks instead
  (offscreen screenshots, EN/FR). In the narrowest window the box's own text is clipped
  ("Automatique (Akko") without "…".
- Keyboard to use: the last choice is remembered (correct). On Automatic with both boards plugged
  in, the v2 wins over the v1 (`chooseBoard` picks by registry order, unit-tested; checked in the
  app with both boards, 2026-12-01).
- Profile shortcuts: Ctrl+1..N follow the board's profile count (Ctrl+4 only when it has 4),
  Ctrl+, opens Settings, the `?` overlay lists them (Ctrl+1..4 on the v1, 1..3 on the v2).
  Checked in the app on the v1 (2026-12-01: Ctrl+4, Ctrl+, and the overlay). No test covers
  shortcuts.
- Pages: Keys (tabs Action, Travel, Advanced), Lighting (with per-key colours and the Visualiser
  effect), Macros, Settings (with Calibration, Backup and Device). Mural (workbench for app-streamed
  effects) has no sidebar entry: its code and tests stay, it comes back while a new effect is worked on. Sidebar
  checked in the installed package.
- Settings page: used by hand on the board: Win Key Lock and polling rates 8000,
  4000, 2000 and 1000 Hz all work (typing checked after each). Win Key Lock is per profile (checked);
  the polling rate looks global and the other two are unknown. All four are read with every batch, so a
  profile switch shows the board's values either way. The page shows the
  switches by name only: Combo Optimization's effect is unknown and Adaptive Calibration's is a
  likely match, not confirmed (see above).
- All-profiles backup (Settings → Backup → All N profiles, `docs/profile-file.md`): tested against a
  fake only (the fake keeps one keymap for all profiles, so per-profile differences are only covered
  by `MemoryBoard` tests).
- Profile backup (Settings, `docs/profile-file.md`): used on the board: save,
  restore, restore onto a near-factory profile, Undo restore, a file saved under another effect,
  swapping a SOCD pair, and hand-edited files refused with nothing changed all passed.
  The file holds the active effect's colour and speed only (each effect keeps its own; the others
  aren't read); the effect is set with `04 02`, then the whole `04 01` block. A stock profile name
  (all `ff`) can't be written back, so restoring a file with a stock name over a renamed profile
  keeps the new name. Polling rate, Combo Optimization, Adaptive Calibration, switch model and
  calibration are not in the file. A restore writes only what differs, but on a factory profile
  that is still up to 249 single-key `03 LL` writes; acceptable on the board, not timed precisely.
  A write the board doesn't keep stops the restore partway (error banner); Undo restore puts back
  the automatic backup, the newest 20 kept in `~/.config/magnetar/backups/`. Keymap actions in
  GUESS forms (`07`, `09`, `08 09`) are refused unless they are the key's factory action, like
  `magctl key` (the check is duplicated in `core/profile.cpp`, the CLI's copy left alone). Lighting
  on/off `07 00 00 0b` is accepted on any key by the restore, still refused by `magctl key`.
- Effect keys (Keys → Action → Lighting, "Effect: <name>", one per Lighting page effect, Visualiser
  included): the board has no "select effect" action (`08 09 nn` only cycles a group), so the key sends
  consumer usage `07` + effect (`02 00 00 07`–`1b`, reserved, ignored by the desktop) and Magnetar, while
  running, hears it read-only on the consumer node and sets the effect like the Lighting page. Needs the app
  running (no hint shown, on purpose); over 2.4 GHz/Bluetooth there is no node, so nothing happens. Used on
  the board from Fn1: the effect switches, nothing shows on the desktop. Other OSes
  ignore reserved usages, likely.
- Polling rate: the board drops off USB right after the write and is back after ~1 s. The app waits
  1.2 s, then retries quietly for up to 10 s before showing an error. Anything queued in the same
  batch after the change is dropped.
- Per-key colours (Lighting page): used on the board: the LEDs match the drawing,
  and a colour set while Breathing runs is there on switching back to Custom. Per profile
  (akko-protocol.md, Profile & device). No per-key brightness or effects.
- Per-key colours, Undo/Redo and the saved copy ("differ", Keep the board's): used on the board. Undo/Redo
  (20 steps, in memory, this profile) covers key colours only, not brightness, effect or the board
  colour. The saved copy (`~/.config/magnetar/key-colors.ini`) is taken from a profile's first full
  read, then follows the app's own colour writes key by key; a read that differs never replaces
  it. So colours changed with another tool also show as "differ" until Keep the board's is
  clicked, and if the board resets before Magnetar has ever read that profile, there is no copy.
- Lighting page: the brightness slider offers 0, 1, 5, 10, 15 and 20 only; other levels are set with
  `magctl` (and shown as read). The Lighting drawing shares the Keys sizing rule and matches it,
  except in a window too short for the Lighting options stacked under it: there it is smaller.
- Keys page: editing many keys at once (one action, one advanced function on each, Remove on several)
  was used on the board for Nothing / Restore default on three keys, and one action on
  three keys.
- Advanced keys past 28: the `92 00` list answer is one frame whose len counts every ID (`a0` for
  80 keys) while only 28 fit. The core asks for the rest in packets as the vendor app does
  (`92 00 00 nn ii`, seen only on a 108-ID layout table in `akko-capture6b.txt`); if they don't add
  up, it reads each other key on its own and throws if the count differs. On the board with 40
  advanced keys the packets added up and every record read back; the per-key
  fallback still runs against the fake device only.
- Advanced keys: Toggle (holds the action until the next tap), Multi-Point, Release and DKS were
  used from the page on the board; Mod-Tap and SOCD too.
- Advanced tab: hold time 0–1000 ms and Multi-Point depths 0.10–3.40 mm are the vendor app's
  (`akko-capture13.txt`). Hold time was captured on Mod-Tap only; Toggle uses the same range,
  assumed. DKS depths are the vendor app's 0.10–4.00 mm in 0.005 mm steps, one travel unit
  (`akko-capture14.txt` marks 5, 7); a 4.00 mm depth saved, read back and worked on the board. Depth boxes show
  three decimals whole (`3.000`, installed package). Multi-Point
  depths move in 0.01 mm steps (the vendor's step isn't known).
- Advanced tab: an advanced key fires on the Default layer only: Fn+Insert with a Release trigger
  on Insert did not fire it. How it combines with the key's keymap action isn't
  known. Per profile (checked), read again on a profile switch.
- Advanced tab: clearing one key of a SOCD pair leaves the other key's record on the board
  (checked). Magnetar always clears both, like the vendor app, so it never makes that
  state; if another tool did, Magnetar would show the whole pair from the one key left, and
  clearing it from Magnetar clears both. Whether such a leftover still acts as SOCD isn't known.
- Advanced tab: a DKS row can hold several strokes (e.g. once at ↓1, then held ↑1→↑2): all 34
  patterns of the four points are offered. Rows of several strokes are composed from the stage
  bits (`02`/`04`/`08`), never captured; "Once ↓1 ↑1" typed b then b on the board as expected, and other multi-stroke rows worked; not all 34 tried. Whether the vendor app can make them is unknown. Stage bytes that match no pattern are still shown as "another pattern" and kept.
- Advanced tab: Undo walks back the last 20 saves or removals and Redo walks forward again, both
  held in memory only (gone when the app closes) and cleared on a profile switch; a new save or
  removal drops what is left to redo. No keyboard shortcuts. Several undos in a row worked on the
  board, and so did Redo.
- Advanced tab: keycap tags are short (MT, TG, RL, Multi, DKS, SOCD, the same in French) so they
  fit 1u keys from the minimum window size up; the editor and key list keep the full names.
- Travel tab: each key shows its name (one line) over its actuation point, beside the full-height
  depth gauge. In the smallest window at small text sizes, a few French names on 1u keys end in "…"
  (Échap, Suppr, Début, Pg préc, Pg suiv, Alt Gr); whole at the default window size.
- Advanced tab: the keyboard is drawn smaller than on Action and Travel (the key list sits beside
  it, and the editor under it is taller), so the keys shift when switching to that tab. In a narrow
  window the key list keeps 220 px (at 14 px text) and the keyboard gets small; the action picker
  then replaces the editor column while it is open instead of sitting beside it, until an action
  is picked or Back is pressed (Save is in the column). In a short window DKS puts its four points
  beside its four actions. Saving from a tiled window (1028 × 574, a 1440p screen at 125 %)
  worked on the desktop.
- Macros page: recording maps a key event's `nativeScanCode()` to a HID
  usage assuming the Linux XKB keycode (evdev + 8), the same on Wayland and xcb (both record the
  right keys, checked by hand). Keys outside the evdev table (media keys, ...) record as nothing.
  The vendor app's recorder takes real mouse clicks but not volume keys (they act on the system).
- Macros page: steps use keyboard usages or a mouse button: every one the Action tab offers (left,
  right, middle, back, forward; not shortcuts, not nothing). Left click (`20`/`a0` button `01`) is SEEN in
  `akko-capture13.txt`; all five buttons (`01`–`05`, the keymap's numbering) run on the board. Clicks aren't recorded (add them by hand); the vendor's
  recorder takes them. Steps of unknown kinds are shown as "Unknown step" and kept on save. The
  vendor recorder has no media steps either. A step's key is changed from its row's list, along with
  its press or release partner (the next release / last press of that key); keys the list doesn't
  offer (recorded beyond `52`, e.g. keypad) show their name and can be changed, not picked back.
  Releases of keys pressed before Record are dropped on purpose (the macro would release a key it
  never pressed); keys still held at Stop get a release step at Stop's time.
  In a narrow steps box (< 560 u) the ↑ ↓ buttons hide to leave the key list room; dragging moves steps.
- Macros page: a macro with a name and no steps can be saved (the blob format allows it); on the
  board its key sends one empty keyboard report and nothing else.
- Travel page: Rapid Trigger 0.005–3.5 mm and dead zones 0–0.5 mm are the vendor app's ranges
  (`akko-capture13.txt`), so nothing the vendor app sets falls outside the sliders. Dragging a
  3.5 mm slider moves about 0.02 mm per pixel; finer values are typed in the mm box.
- Calibration screen (Settings → Calibrate): "pressed all the way down" (green) means 95 % of the travel stored at Start.
  A key whose stored bottom is already too shallow turns green early. No undo: Finish is the
  board's only way out, and the old values can't be written back.
- Calibration screen: while a session runs, other changes (profile shortcuts included) wait for Finish;
  the profile picker is disabled.
- Travel page: per profile (checked), read again on a profile switch.
- Travel page: no "restore default" (the vendor app has none either; factory values aren't certain,
  see Units) and no presets. Undo walks back the last 20 changes and Redo walks forward again,
  held in memory only and cleared on a profile switch; a new change drops what is left to redo.
  Used on the board. Switch model (`15 00`) and calibration aren't on the page.
- Travel page: dead zones are sent 7 keys per frame (12 frames for all keys), each a single packet,
  the form checked on the board (all 83 keys). The vendor app sends one key per frame; a multi-packet `16 00` was
  never sent.
- Travel page: the keycap numbers are one size on every key, the largest that fits a 1u cap
  beside its depth gauge; at the minimum window size that is about 8 px with 14 px text
  (7 px with 12 px text). Larger needs a larger drawing or shorter numbers.
- Keys page: system (`07`, except Lighting on/off `07 00 00 0b`), profile (`09`), "www" (`11`) and select-effect (`08 09 nn`) actions are
  shown but can't be assigned; the Fn layer's factory ones show as "System function" / "Profile N" /
  "Lighting control". The vendor's 15 lighting actions, mouse back/forward and media keys are
  offered (Lighting, Mouse, Media), used on the board; Fn+Left/Right show the vendor's swapped
  "Direction right"/"Direction left".
- Keys page: "Reset … layer to factory" (`11 LL`, then the layer read again) is offered on all three
  layers; Default and Fn used on the board, Fn1 (`11 02`, `akko-capture14.txt`). It resets at once, no confirmation; undone
  only by setting the keys again. Per-key "Restore default" uses the factory table in `core/keymap.cpp`.
- Keycap labels follow the desktop's layout (Wayland compositor keymap, else `XKB_DEFAULT_LAYOUT`,
  first group), read at start. On Qt's Wayland platform the app then follows a new keymap and the
  active group (`wl_keyboard.modifiers`, sent only while Magnetar has keyboard focus: a switch made
  in another window shows when Magnetar gets focus back). Until the first focus, a second group
  active at start shows as the first. Seen live: the compositor's keymap reaches the app's own
  `wl_keyboard`; a layout switch worked on the desktop. X11/XWayland keeps what it read at
  start, and sessions without those variables keep the US names. Only the typing keys change;
  Enter, F1, arrows… keep their names. The CLI stays on US names.
- Keys page: keycap legends fit whole from the app's minimum window size up (the drawing never
  goes under 560 px at 14 px text). In a window tiled narrower than that (a third of a 1080p
  screen) the longest 1u names ("Échap") can still be cut; no window rule forces the
  minimum size (kept on purpose). At the minimum window height the
  pages run past the bottom edge (they already did before the larger drawing).
- Legends on LED colours (Lighting, Mural, and lit legends, which no page uses since per-key
  colour moved to Lighting) reach WCAG 4.5:1 against the cap as drawn (tests, offscreen screenshots
  in tokyo-night and flexoki-light): a coloured cap gets black or white ink; a lit legend too dark
  to read is lifted in OKLCH, same hue, so a deep blue shows as a lighter blue. Not judged against
  the board's real LEDs. Keys → Travel's depth gauge is
  linear over the board's whole range, so 0.30 and 0.60 mm differ by a few pixels; the value says it.
- A key write the board doesn't keep shows as a connection error banner, then the keymap is re-read.
- Profile names (`1a`/`9a PP`): the app reads and renames them (1–55 printable ASCII characters),
  renaming used on the board. The vendor app's own length limit and non-ASCII names are
  unknown; a name can't be set back to the stock all-`ff` (never captured), so an empty name is
  refused. `magctl` and the bar widget still show "Profile N" (their JSON stays byte for byte), and
  so does a key bound to a profile switch on the Keys page.
- Changes made on the board (Fn shortcuts): effect, brightness, speed, colour and profile show at
  once from the board's unsolicited `fe 0b` / `fe 09` reports (vendor node opened read-only,
  reopened after every read of the board); after an effect, colour or profile report the board is
  read again (reads only), since those change more than the report carries. Win lock (Fn+Win) sends
  no report: it shows when the window regains focus, when a page is shown, on Ctrl+R, and within
  2 s while Settings is shown in the active window (read again every 2 s there, reads only, not
  while calibrating; `84 15` followed every Fn+Win within a second on the board).
  Fn+Left/Right (direction) and Fn+W (WASD swap) send nothing and aren't shown by the app.
  Effect, speed, colour, brightness and profile were checked on the board; the 2 s
  Win lock read too. Brightness on the board was missed once, most likely a listener left closed
  after its node went away unseen; fixed against the fake keyboard only. Changes made by `magctl` or
  the bar widget show when Magnetar's window regains focus (their write echoes reach the listener too,
  but aren't used).
- Plugging in and out is noticed through a udev watch (`hidraw` add events of `38ee:0016`; remove
  events of the vendor node in use, matched by devpath). Unplug and
  replug checked on the board. Without
  udev, unplugging is noticed on the next read and "not found" is retried every 3 s; with it, every
  10 s as a fallback.
- Firmware version byte order (`82 02` = `08 01` → v1.08, low byte first) rests on one sample.
- Colour picker (Lighting): used by hand on the desktop with the board. A colour is sent when the field or hue strip is let go (or 300 ms
  after the last arrow key), so the board doesn't follow the drag; the drawing does. After a send,
  the picker keeps the chosen colour until the read-back changes it: a write that fails without an
  error would leave it showing that colour. When the page is too narrow for it beside the option
  rows, it goes under them, and its swatches wrap to the width left.
  Saved colours live in `~/.config/magnetar/settings.ini`, shared by every profile.
- Text size: follows GNOME's `text-scaling-factor` (what `omarchy display text size` sets) times the
  interface font Qt gets from its gtk3 platform theme. It updates live, no restart (checked on the
  desktop). Other desktops without that key (KDE) get Qt's own font size, unscaled.
- UI redesign (`docs/ui-plan.md`, items 1–18): checked offscreen (tests, EN/FR screenshots in
  a dark and the flexoki-light theme), reviewed on the desktop (findings R1–R8 in
  `docs/ui-plan.md`, all fixed), then used with the board: mouse and keyboard navigation work on every page, a second light theme looks
  right, and the fullscreen layout is fine. Space toggles the lights only while no control has keyboard focus.
- Fitting the window: on the desktop, fullscreen fits. At the default size (1440 × 920 layout px,
  1234 × 789 at 12 px), at half a 1080p screen (960 × 1030) and at a third (640 × 1030) every page
  fits (tests, EN and FR); the narrow reflow (bars under the keyboards wrap, colour picker under
  the options, Advanced key list under the keyboard below ~640 u, Multi-Point depths under their
  action, Travel's "Separate" switch under the Rapid Trigger title and shorter Travel sliders,
  Macros list above the editor) checked on the desktop at half and a third of 1080p. Pages never
  scroll, even below the minimum size. At a third of the screen the Travel sliders are at their
  shortest (100 u, about 0.05 mm per pixel over Rapid Trigger's 3.5 mm): type exact values there.
- Short windows (1028 × 574, a tiled window on a 1440p screen at 125 %): every page fits. Lighting
  keeps the colour beside its settings, seven swatches a row and the hex field on the title's row;
  Settings puts Device and About in a second column; Calibration's drawing shrinks to the height
  left (never under the smallest drawing). Checked on the desktop (tiled window, 1440p at 125 %).

## Several keyboards (`core/board.h`, `core/models.h`)
- The `tac75he-v1` model entry (RongYuan `3151:502d`) is provisional: USB ID and report descriptors
  are read from our board's sysfs, the rest (effects 0–25, brightness and speed 0–4, polling rates,
  4 profiles, 2 layers, no profile names, 16 visualiser bands, 83 keys) is taken from
  monsgeek-akko-linux's docs and unchecked. Its backend (`RongYuanBoard`) is tested against a fake
  only: no v1 write has been sent to a board. What it hides on v1: profile names, Win lock, combo
  optimisation, adaptive calibration, Fn1, System actions, Mod-Tap, Toggle, Multi-Point, Release,
  SOCD modes other than "last input", Mural; macros have no names and no mouse steps.
- The feature-report path (`HidrawTransport::setFeature/getFeature`, `featureTransact`) is tested
  against a fake and against a non-HID node only, never a board. Its read delay and retry counts
  are left to the backend: none are measured.
- App on the v1 board (installed package, v2 not plugged in), bugs found:
  - Checked on the board: Settings → Keyboard to use = v2 while only the v1 is plugged in drops
    the v1 at once and shows "Akko TAC75 HE v2 not found." (a session on another model than the one
    picked is refused; with a last known state of the v2, the pages then edit the app's copy). The read-only listeners (Fn reports, effect keys) stay open on
    the v1's nodes until another board is read.
  - Fixed, not checked on the board yet: on plug-in, the "no permission, install the udev rule"
    message flashed for ~3 s (udev announces one node before the others' access is granted). A
    refused open within 3 s of a plug-in now shows "Connecting…" and is retried every 250 ms.
- App, several keyboards (not checked on a board): the choice
  is a model id, so two boards of the same model plugged in at once can't be told apart (the
  first is used; `chooseBoard` also takes an identity, the app doesn't offer it). Automatic picks
  the model first in the registry (the v2) when a session opens, whatever the discovery order, and
  doesn't switch while connected.
- App on the v1: its events (report 05 on its consumer node, interface 1) map effect, brightness
  and profile directly, the rest to a read; the values (brightness 0–4, effect = LED mode,
  0-based profile) are assumed from the codec, not seen. That node also carries keystrokes,
  read and dropped by the listeners. Effect keys are hidden on the v1 (no Lighting actions);
  its effects 20–22 (host-fed music and screen modes) are listed like the others. The
  Visualiser streams 16 band levels (0–6, rounded from the spectrum) through `streamBands`,
  tested against a fake only; the page's preview draws rainbow bars without a background,
  as the board is expected to. Its music effect stays on between the ~1 s streaming sessions
  (checked on the board: no flash every second) and through read-only batches (the refresh when the
  window gains focus, Fn reports, the retry timer), and goes back only when the stream stops or a
  write needs the board. The focus case is checked on the board too (2026-12-01).
  While the music effect is held, a read keeps the lighting read before the stream (the board shows
  the music effect), so a lighting change made elsewhere meanwhile shows only after the stream.
- Last known state and offline editing (`app/src/offline_store.*`, `core/memory_board.*`).
  Checked on the boards (2026-12-01): the v1 profile cycle on connect; close and reopen; the
  offline v2 workflow (edit, save all, reset to last known, plug in: no dialog); the three reconcile
  cases appear when expected. Bugs found on the board, open:
  - Fixed: the v1 asked "differs from its last known state" on every connect. Cause: its `fb`
    table (top dead zone) drifts on its own (key `34` read 680, then 640, minutes apart; others
    0, 1, 256 or 257). The v1 no longer reads or writes it: no top dead zone on the v1 (its slider
    is hidden), and v1 files read with it zeroed. Checked read-only on the board (active profile
    against the last-known file); the connect itself is still to check by hand.
  - Fixed: unplug and replug showed "Another program is using the keyboard…" while loading. One
    Magnetar never waits on itself (one worker, one session at a time) and `magctl status` holds
    the lock 0.1 s; but two Magnetars were running, each reading the whole keyboard on plug-in
    (about 2.8 s per profile on the v1, lock held), and the one left waiting more than 5 s gave up.
    Now a second launch shows the running window and quits (`app/src/single_instance.*`, a socket
    in `$XDG_RUNTIME_DIR`). Checked with the unit test only; the replug is still to check by hand.
  - The v1's connect read holds the lock for about 10 s (4 profiles): a widget or `magctl` command
    in that time waits 5 s, then fails with "keyboard busy".
  - Reconcile dialogs redesigned (lighting left out, exports apart from loads, a way back to the
    last known state in the combined case): checked with the fake keyboard and offscreen
    screenshots only. Hand test of the three dialogs on the boards pending.
  - The lighting (effect, colour, brightness, speed, per-key colours) is left out of the
    comparison that decides whether to ask (`sameKeyboardExceptLighting`): the app takes the
    board's lighting silently, and writing the app's or the last known state keeps the board's
    lighting (`withLightingOf`). Offline lighting edits are therefore dropped at the next plug-in,
    and exports of the app's or the last known state carry their own lighting, not the board's.
  - "Last known state: YYYY/MM/DD" is the last-known file's modification date (when it last changed).
  - Each new connection (start, plug-in, another keyboard picked) reads every profile
    (`readKeyboard`: the board switches profile and back, so its lighting changes for a moment) and
    compares with the last known state in `~/.local/state/magnetar/<model>-last-known.json`. On the v1
    that is the `04` profile switch (KNOWN since 2026-12-01). Keys
    typed during that read (a second or two) use whichever profile is active at that moment.
  - While connected, the last known state follows the snapshot of the active profile (written 1 s
    after a change and when the app closes). It must match a full read exactly, or the next start asks
    "changed outside this app"; not checked on either board.
  - Anything but the lighting changed while Magnetar isn't running counts as changed elsewhere, the
    widget and `magctl` included (a key remapped with `magctl` asks at the next start).
  - The active profile isn't compared. Global settings compared: polling rate, Combo Optimization,
    Adaptive Calibration. Writing a polling rate back restarts the board last; the state is then
    taken as written, not read back.
  - Offline needs a manual choice (Settings → Keyboard to use) and a last known state of that model:
    without one the pages stay greyed (Magnetar never shows values it didn't read). Offline, the
    app's copy (`<model>-app.json`) takes every edit with the board's range checks where they are
    cheap (`MemoryBoard`); `setEffect` keeps the colour and speed (the board loads the effect's own,
    unknown offline). Calibration and the Visualiser need the board. Saved key colours
    (`key-colors.ini`) follow the board only.
  - "Reconcile" writes the whole state with `planKeyboard`/`applyKeyboard` (each profile's
    planRestore, profile by profile), after an automatic backup `keyboard-<time>.json` (Undo restore).
- Profile files record the model id and its USB ID; a restore refuses a file whose USB ID isn't
  the board's (files from before carry the v2's). planRestore checks a lighting value only when
  it differs from the board's.
- Board identity is `HID_PHYS` without `/inputN` (the USB port path): the same board moved to
  another port is a new identity. A board without `HID_PHYS` is known by its config node only, and
  its consumer node isn't matched to it.
- Idea, not designed yet (not to build until I work on it): tell two boards of the same model
  apart by a unique ID, if the board has one (serial or similar, unchecked). A second v2 that isn't
  mine would get the choice, the first time it's plugged in, between its own saved state (a
  separate profile set) and sharing the one of its model. A replacement board (same model, old
  one broken, no backup file) must still be able to take the model's last known state.

- `magctl` on a v1 (checked against a v2 fake behind the v1 model only): layers, settings and
  polling rates follow the model, but key IDs (`key`, `keymap`) and factory actions are still the
  v2's (`layout()`, `factoryAction`), `settings` prints all four Base Functions though the v1 has
  only the polling rate, and `capturedAction` allows v2-captured action forms. The remembered
  `lastBrightness` (state.json) is shared by both boards: a v2 value above 4 is clamped on a v1.
  `status` has no model field (the widget doesn't need one; `boards` has it).

## Firmware behaviour
- Older TAC75 HE units (serial's last 5 digits ≤ 32000) use a RongYuan controller, USB `3151:502d`,
  configured through 64-byte feature reports. Magnetar, `magctl` and the widget didn't find them
  (white K0028: `keyboard not found`). Magnetar now has a v1 backend (`RongYuanBoard`).
  Read-only check on the white board: `magctl --keyboard v1` `boards`, `status`,
  `settings`, `keymap default` and `keymap fn` read correctly over feature reports (no write sent).
  Not yet run on the board: the app, and any write.
  `magctl settings` on v1 still prints `comboOptimization`/`adaptiveCalibration` (v1 has neither;
  kept so the JSON keeps its shape).
  What's known and the capture plan: `akko-protocol-3151.md`.
- Two concurrent HID sessions wedge the keyboard: it stops sending keystrokes until a clean command
  arrives. Any tool must serialise access; the web app and our code can't run together.
- Each effect stores its own colour and speed; `04 02` loads them (it doesn't reset speed).
- Per-key colours (`06 00`): writes go in frames of at most 8 keys, the most ever captured in one
  frame. A frame of 11 keys works too (read back); Magnetar keeps 8. A write made while
  Breathing runs sticks (read back under Breathing, Custom and Steady).
- Per-key colours, unexplained reset: during a board read (Steady, Breathing, one key
  written, Custom, back), profile 0's layout was found replaced by another one (73 of 83 keys:
  1–7, QWER, ASDF, ZXC, Space coloured, rest black). No Fn shortcut; the bar widget or the vendor
  app may have caused it (not ruled out). The same steps run twice more changed nothing. Restored
  from a full read made 20 minutes before. Where that layout comes from (factory Custom layout?)
  and what loads it are unknown; Magnetar kept no copy of the colours then; now a profile saved to
  a file (Settings → Profile backup) can be restored.

## Repo / docs
- Capture logs are not published, so the evidence behind `akko-protocol.md` can't be checked
  from the public repo alone.
- The DKS and advanced-key decoding relied on screenshots of the web UI that are not in the repo.

## Legal
- The vendor web app's terms of use were not found, so it's unknown whether they forbid reverse
  engineering. In the EU, studying a program's behaviour (Directive 2009/24/EC, art. 5(3)) can't be
  taken away by contract (art. 8), and the project only observes USB traffic. This is not legal
  advice.
- The RongYuan (`3151:502d`) work uses monsgeek-akko-linux's public docs, whose authors decompiled
  the vendor's Windows driver and firmware. Interface facts aren't protected by copyright in the EU
  (CJEU C-406/10, SAS Institute) and decompiling for interoperability is allowed (2009/24/EC, art.
  6); we write our own code and credit them. Not legal advice.

## RongYuan codec (`3151:502d`, `core/rongyuan_*`)
Written from monsgeek-akko-linux's docs and code plus our read-only dump (`akko-capture-3151-reads1.txt`).
`RongYuanBoard` uses it; nothing has been sent to the board: every write is DOCUMENTED at best.
Every v1 write needs my yes before its first send (list in `akko-protocol-3151.md`, "What the
backend sends").
- **v1 was slow in the app (board result).** A profile switch showed ~3 s after the board, connect
  read for 10+ s: fixed sleeps (20 ms before each read, 250 ms after `04`). Now measured and polled
  (`akko-protocol-3151.md`, "Timing"): switch + profile read 2.7 s -> 0.16 s, connect read 12 s ->
  0.9 s in `core/`, then 0.78 s with `84` asked once per session. Not timed in the app yet (the
  installed Magnetar was running, so the dev build couldn't open). Not done, on purpose: showing a
  cached profile at once on a switch (the board read takes ~0.15 s; a cached view would show values
  not read and need writes blocked meanwhile). A connect still switches through the four profiles
  (the board blinks), as the lighting is read from the active profile only.
- `84` on profile 1 and `83` at 8000 Hz answer byte for byte as the request, so each such read
  waits 50 ms before it is believed. `84` is now read once per session and after each `04`; if the
  profile is changed on the board (Fn) during one session, its reads and writes go to the profile
  read at its start, and the end-of-batch `84` read catches the switch.
- v1 macros: an empty macro is stored as repeat 1 and no steps, a removed one as repeat 0 (the
  firmware has no "in use" flag; a slot the vendor app empties some other way may read as an empty
  macro). Names live in Magnetar's state folder (`tac75he-v1-macro-names.txt`), per slot and steps:
  lost with that file, not seen by the vendor app, and dropped for a slot whose steps changed
  elsewhere. A macro read without a name shows its step count until it is named and saved. Saving
  an empty macro and deleting it was checked on the board with `core/` (2026-12-01, ~2 s and ~4 s
  before the timing work; 0.30 s and 0.76 s after); not yet in the app. The macros are one set for
  every profile (`Model::macrosShared`): a deletion renumbers the bindings on every profile,
  switching to each with `04` and back (the board blinks), as writing a profile that isn't active
  was never tried. The "differs from last known" dialog seen once after a delete came from the
  last known state taking a macro change on the active profile only; fixed (it now takes the
  macros and the other profiles' rebound keys on every profile; regression test). A deletion that
  fails partway leaves the other profiles' keys it already rebound out of the last known state, so
  the next connect would ask once. Seen on the board (2026-12-01): after adding and naming a macro
  in the app, the next launch asked "differs from last known"; loading the keyboard's state showed
  the macro with its name. Adding, naming and renaming through the v1 backend keep the last known
  state right (test on the pretend v1). The one hole found: with Automatic and both boards
  plugged, the v2 unplugged and the next read opening the v1 with no error between, the v1 was
  never read whole and its last known state took none of its changes; now any other board is read
  whole (test). After that fix, add + name a macro, quit, relaunch shows no dialog (checked on the
  v1, 2026-12-01). Delete, empty save and naming across a restart work.
- Write timing is unmeasured: 30 ms after a write, 250 ms after one that commits (`07`, `03`,
  `0a`/`10` batches, macros, colours, travel). Only `04` is measured (50 ms). A write the board
  gets while busy is lost if a request follows before it is done: true for `04` (measured), assumed
  for the others, which the delays cover if they are long enough.
- A busy window caused on the board itself (Fn profile switch) while we read isn't detected beyond
  the 50 ms rule for answers equal to the request; the 100 ms answer timeout covers the rest.
- Colour mode: nibble 7 = rainbow is confirmed by eye on our board (it reads `07` and shows a
  rainbow). 8 = one colour and the music modes' 8 = rainbow, 4 = one colour follow their code, unchecked.
- `resetLayer` writes back the Default and Fn tables read on our board, taken as factory (GUESS for
  the Fn table: the vendor app had been used on this board).
- DKS: the second point is the key's actuation point (`65 00`, shared with Travel); a DKS key's
  layer 0 is its normal output too, so a DKS with an empty first row keeps the key's action there,
  and clearing a DKS leaves layer 0 as the first row's action. Rows read on keymatrix layers 2-3.
  Whether mode 2 must be set before or after the rows: their order kept.
- Snap Tap: only the partner table (`09`) is written, as their code does; whether key mode 7 is also
  needed is unknown.
- Calibration: no stored values to read; `readCalibration` reports progress units (rest 300,
  bottom 0, or 1 for keys pressed to the bottom in the last session of that Board object).
- `streamBands` switches to Music bars (rainbow) unless a music effect is on, and puts the lighting
  back with `07` afterwards; whether `07` saves to flash each time is unknown.
- Fn table writes (`10`) have no commit flag: assumed to save.
- An empty Fn entry falls through to Default (their docs; not checked on our board): it reads as
  the Default key's action, so the Fn layer looks like the v2's. Writing Default's action keeps an
  empty entry empty and empties one that is empty at the factory; an explicit copy stays explicit.
  So a Fn key can't be made unbound while its Default key is bound (refused), and a factory-empty
  Fn key restored with "factory" follows later Default changes, unlike on the v2.
- Factory actions (markers, `magctl key … factory`, profile restore checks) come from
  `RongYuanBoard::factoryAction`: our board's read tables. Fn `` ` `` = `0a 02` (Game mode in
  their names) has no Magnetar action and shows as a raw config.
- Echoed GETs (`80 83 84 85 86 89 97 e6`): "not handled" and "all fields 0" look the same. Change a
  value by Fn shortcut, then read again, before trusting profile 0, 8000 Hz, debounce 0 or the options.
- What v502 answers to a write (echo or not) is unknown.
- Colour mode 7 vs 8 (one colour / rainbow): their docs and code disagree; ours reads 7 in Constant white.
- Effect names 16-19 differ between their docs and code; effect 25 is only in the docs.
- Side LEDs: `88` answers, but whether the board has any is unknown.
- Magnetism `fb` (top dead zone in their docs) isn't one on ours: its values drift on their own, so
  the v1 has no top dead zone in Magnetar. What it holds is unknown. `09` (Snap Tap) page 0 starts
  `00 00 0b` on ours where `ff` is expected. Unexplained.
- `04` DKS travel: their docs say 4 bytes per key, their code a u16. The codec uses u16.
- Mod-Tap and Toggle key modes (3, 4, 5): where their actions live is not documented well enough to
  map (only the Mod-Tap time, `05`); not converted, not offered on v1.
- Mouse button numbering (`01 00 bb 00`) assumed 1-5 like Magnetar's: GUESS.
- Fn function codes `0a 02`, `0a 0b`, `0a 0c`, `0a 17` (on our `` ` ``, RAlt, L, RCtrl): meaning not
  confirmed (`0c` is "Fn lock" in their code, the event table calls a Fn+L report "backlight").
- Lighting keys `0d 02/03/05` paired with Magnetar's ± / colour actions by where each factory Fn
  table puts them, not by a test.
- DKS row → Magnetar stages: "held to the end" mapped to a stroke ending at the last stage (GUESS).
  Snap Tap shown as SOCD "last input" (GUESS: the board has no SOCD mode).
- Macro reads: the 512-byte `GET_MACRO` stride (documented on v407) is assumed on v502; only index
  0 and 2, page 0, were read. Odd slots (pages 4-7) untested.
- Keymatrix writes: per-key form only; the docs' paged form is not implemented.
- Factory reset (`01`) is documented only and must never be sent by Magnetar's normal flows.
