# Limitations

Open gaps only: not done, unverified, simplified, guessed. Solved items come out (git keeps them);
board facts live in `akko-protocol.md` and `akko-protocol-3151.md`; hand tests still to do are in
the handoff, not here.

## v2 protocol (`akko-protocol.md`)
- Macros: modifiers go out on interface 0, keys on interface 1, so on Linux a Shift+A macro types
  "a" (workaround: a shortcut action). Replaying mid-macro drops the cut-off run's pending steps.
- Combo Optimization: what it does is unknown (no public doc found).
- Adaptive Calibration: most likely the vendor's "Dynamic Calibration" (fits the bottom drift);
  untested (needs calibration read-backs with it off).
- Unknown reads: `82 xx` blocks, `82 01`, `84 11/13/1d/1e/20`, `85 00`, `87 00`, `a6 ff`. The `82 0F`
  profile count and `82 02` firmware byte order each rest on one sample.
- Per profile or global: polling rate looks global, Combo Optimization and Adaptive Calibration unknown.
- Mural: no stop command; the board keeps the last frame 1–4 s (timed by eye) after the app stops
  or another effect is picked. The board's brightness curve isn't known: the app scales linearly.
- DKS: the stage bits fit five captured cases; multi-stroke rows are composed from them, never
  captured; not all 34 patterns tried; whether the vendor app can make them is unknown.
- System (`07`) actions other than lighting on/off, profile (`09`) and select-effect (`08 09 nn`):
  guessed from the factory Fn layer, shown but not assignable. "www" (`11`) left out on purpose.
- Calibration: the stored bottom after a full press (F12 2225) isn't the lowest `94 02` min (2204);
  `94 02` bit 15 unknown; how long the board waits alone after the app dies (≥ 15 s) unknown.
- Factory travel: one read gave 0.6 mm, another 1.00 mm on 83 keys; which is factory is unknown,
  so Travel has no "restore default".
- Advanced keys: Toggle's hold range (0–1000 ms) is assumed from Mod-Tap's; Multi-Point's 0.01 mm
  step is ours. How one combines with the key's keymap action is unknown (fires on Default only).
- Advanced keys: whether a SOCD leftover (partner cleared by another tool) still acts is unknown;
  the per-key fallback past 28 keys (`92 00` packets not adding up) runs against the fake only.
- Per-key colours: profile 0's layout was once replaced (73 of 83 keys) during a board read; cause
  unknown, not reproduced.
- Profile names: the vendor's length limit and non-ASCII names are unknown; the stock all-`ff`
  name can't be written back, so an empty name is refused and a restore keeps a renamed profile's name.
- Dead zones: a multi-packet `16 00` was never sent (Magnetar sends 7 keys per single-packet frame).
- Fn+Left/Right (direction), Fn+W (WASD swap) and lighting on/off send no report: the app doesn't show them.
- Fn report listener: a brightness report was missed once on the board; the fix (listener reopened
  after its node goes away unseen) is checked against the fake only.

## magctl and the bar widget
- Installing the package other than with `bin/package` leaves the widget unlinked from
  `~/.config/omarchy/plugins/` and the shell not rescanned (`omarchy-shell shell rescanPlugins`).
- A dev `~/.local/bin/magctl` wins over the packaged one (widget and `PATH`) and goes stale unless reinstalled.
- The widget needs Omarchy's QML modules (`qs.Commons`, `qs.Ui`); its colour picker shows on profile 1 only.
- CLI behaviour is pinned to recorded Python runs against a fake; on the board only `key`, `key …
  factory`, `settings win-key-lock` and the v1 reads were run by hand.
- CLI scope: profile, global lighting, keymap, Base Functions (keys by hex ID); the rest is app-only.
  After `settings polling-rate`, the other three values printed are the ones read before the write.
- `magctl key` refuses GUESS action forms (`07`, `09`, `08 09`) unless factory, lighting on/off
  included; a profile restore accepts `07 00 00 0b` (the check is duplicated in `core/profile.cpp`).
- `transact()` matches answers on `cmd`/`sub`/packet index, not `arg`.
- On a v1: key IDs come from the v2's `layout()`, `capturedAction` allows v2-captured forms, and
  `settings` prints all four Base Functions (JSON shape kept). Checked against a fake only.
- `lastBrightness` is shared by both boards (a v2 value above 4 is clamped on a v1); `status` has
  no model field; profiles show as "Profile N" (names are app-only).

## Magnetar (desktop app)
- Settings → Keyboard to use: in the narrowest window the box's text is clipped without "…".
- No test covers the profile shortcuts (Ctrl+1..N follow the profile count, Ctrl+, opens Settings).
- Window fit: tested down to 640 × 1030 and 1028 × 574; the minimum (900 × 640 u) and anything
  shorter than 574 px is untested. Below the minimum width, "Échap" on 1u keys can be cut.
- All-profiles backup: tested against the fake only (one keymap for all profiles there); per-profile
  differences are covered by `MemoryBoard` tests.
- Profile file: holds the active effect's colour and speed only; polling rate, Combo Optimization,
  Adaptive Calibration, switch model and calibration aren't in it.
- Restore onto a factory profile: up to 249 single-key `03 LL` writes, not timed. A write the board
  doesn't keep stops a restore partway (Undo restore puts back the automatic backup).
- Polling rate change: anything queued after it in the same batch is dropped.
- Per-key colours: no per-key brightness or effects. The saved copy
  (`key-colors.ini`) shows colours changed by another tool as "differ" until "Keep the board's", and
  has nothing for a profile the board reset before Magnetar first read it.
- Lighting: the brightness slider offers 0, 1, 5, 10, 15, 20 only (other levels through `magctl`).
- Colour picker: after a send it keeps the chosen colour until a read-back changes it, so a write
  that fails without an error would leave it showing.
- Legend contrast is checked against the drawn cap colour, not the board's real LEDs.
- Undo/Redo (Advanced, Travel, key colours) live in memory only, cleared on a profile switch; no shortcuts.
- Travel: keycap numbers are ~8 px at the minimum window (14 px text); a few French names end in
  "…" in the smallest window at small text sizes. Sliders: ~0.02 mm per pixel (0.05 at a third of
  the screen); exact values are typed.
- Macros recording assumes XKB keycodes (evdev + 8); keys outside the evdev table (media…) record
  nothing; clicks aren't recorded (added by hand). Keys beyond usage `52` show by name and can't be
  picked back from the list.
- Calibration: no undo (Finish is the board's only way out); a key whose stored bottom is already
  too shallow turns green early.
- Keycap labels: X11/XWayland keeps the layout read at start; on Wayland a second group active at
  start shows as the first until Magnetar gets focus.
- Without udev an unplug is noticed on the next read. Text size scaling is GNOME's key only (KDE: unscaled).
- Effect keys need Magnetar running and a wired board; other OSes ignoring the reserved usages is
  likely, unchecked.
- Visualiser: two apps with the same `application.name` are one source; an app with several streams
  is heard through its newest unpaused one. CPU cost at 144 Hz unmeasured. `magctl` and the widget
  show the board's effect underneath, and setting an effect there doesn't stop it.

### Last known state, offline, reconcile
- Lighting is left out of the comparison: offline lighting edits are dropped at the next plug-in,
  and exports of the app's or last known state carry their own lighting.
- Each connection reads every profile: the board switches through them (lighting blinks), and keys
  typed meanwhile use whichever profile is active.
- The last known state follows the active profile's snapshot; that it always matches a full read
  is checked by tests, not in general on the boards.
- The active profile isn't compared. A polling rate written back is taken as written, not read back.
- A v1 macro deletion that fails partway leaves the other profiles' rebound keys out of the last
  known state, so the next connect asks once.
- Offline needs a manual model choice and a last known state; Calibration and the Visualiser need
  the board; `key-colors.ini` follows the board only.

### Several keyboards
- Two boards of the same model can't be told apart (the first is used; the app offers no identity).
  Identity = USB port path (`HID_PHYS`); without it, the config node, and the consumer node isn't matched.
- Idea, not to build until I work on it: a per-board unique ID (if the board has one), with the
  choice between its own saved state and its model's; a replacement board must still take the model's.

## v1 (RongYuan, `akko-protocol-3151.md`)
- Model entry provisional: effects 0–25, brightness and speed 0–4, polling rates, 2 layers, 16
  bands, 83 keys come from monsgeek-akko-linux's docs, unchecked (4 profiles confirmed by `magctl`).
- Writes checked on our board: `04`, `0b` and the Visualiser's `07`/`0d`. Every other write is
  DOCUMENTED and needs my yes before its first send.
- Debounce (`06`), sleep times (`11`), WASD swap / anti-mistouch / RT stability (`09`): in the
  backend, `magctl settings` and Settings, never sent to our board (DOCUMENTED; first send of each
  needs my yes). The hand test: each value written and read back (`magctl --keyboard v1 settings`),
  the vendor app shows the same, `09` keeps os/fnLayer, WASD swap and anti-mistouch felt on keys,
  RT stability felt with Rapid Trigger on, debounce 0 vs 50 ms, and whether a wired board sleeps
  at all (the Sleep card says wireless; the times may do nothing on ours).
- Debounce/options/sleep writes wait the commit delay (250 ms), a guess like the other writes.
  Debounce read back above 50 or RT stability above 5 shows as read and can't be written back.
- Sleep times are set in whole minutes in the app (`magctl` takes seconds); OS mode and the `09`
  alternate-layer switch are kept as read, not offered.
- Mod-Tap and Toggle (key modes 3, 4, 5): where their actions live is unknown; not offered (needs a capture).
- Write timings unmeasured: 30 ms after a write, 250 ms after one that commits. A write sent while
  the board is busy is lost if a request follows: measured for `04`, assumed for the others.
- A busy window caused on the board (Fn profile switch) during our reads is only covered by the 50 ms
  rule and the 100 ms timeout; reads and writes of that session go to the profile read at its start.
- Not done on purpose: showing a cached profile at once on a switch (needs writes blocked meanwhile).
- Events (report 05): brightness 0–4, effect = LED mode, 0-based profile are assumed from the codec, not seen.
- Visualiser: the preview draws rainbow bars without background (as the board is expected to);
  whether `07` saves to flash each time is unknown; a lighting change made elsewhere during a
  stream shows only after it.
- Colour mode: 7 = rainbow seen; 8 = one colour and the music modes' 8/4 unchecked (their docs and
  code disagree).
- Effect names 16-19 differ between their docs and code; effect 25 is only in the docs. Side LEDs:
  `88` answers, whether the board has any is unknown.
- `resetLayer` writes our board's read tables as factory (GUESS for Fn: the vendor app had been used).
- An empty Fn entry falls through to Default (their docs, unchecked): a Fn key can't be unbound
  while its Default key is bound, and a factory-empty Fn key follows later Default changes.
- Fn table writes (`10`) have no commit flag: assumed to save.
- Fn codes `0a 02`, `0a 0b`, `0a 0c`, `0a 17` unconfirmed; `` ` `` = `0a 02` shows as a raw config.
- Lighting keys `0d 02/03/05` paired with Magnetar's actions by position in the factory Fn tables.
- DKS: "held to the end" mapping is a GUESS; mode 2 before or after the rows: their order kept;
  `04` DKS travel taken as u16 (docs say 4 bytes).
- Snap Tap shown as SOCD "last input" (GUESS); whether key mode 7 is also needed is unknown.
- Mouse button numbering `01 00 bb 00` assumed 1-5 (GUESS). Calibration: progress units only.
- Echoed GETs: "not handled" and "all fields 0" look the same; what v502 answers to a write is unknown.
- `fb` (top dead zone in their docs) drifts on its own: not used, meaning unknown. `09` page 0
  starts `00 00 0b` where `ff` is expected: unexplained.
- Macros: names live only in Magnetar's state folder (lost with it, unseen by the vendor app, dropped
  when a slot's steps change elsewhere); a slot the vendor app empties may read as an empty macro.
- Macros: a deletion switches to each profile with `04` to rebind (board blinks); writing a
  non-active profile was never tried. 512-byte `GET_MACRO` stride assumed; odd slots untested.
- Keymatrix writes: per-key form only (the docs' paged form isn't implemented).
- Factory reset (`01`): documented only, never sent by Magnetar.

## Repo
- Capture logs and vendor-UI screenshots aren't published, so the evidence behind the protocol
  docs (DKS decoding included) can't be checked from the repo alone.
- The vendor web app's terms of use weren't found. In the EU, observing a program's behaviour
  (2009/24/EC art. 5(3)) can't be waived by contract (art. 8); we only observe USB traffic. Not legal advice.
