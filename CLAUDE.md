# CLAUDE.md

## Project

**Magnetar**: an open-source, Linux-first configuration tool for the **Akko TAC75 HE** magnetic (Hall effect)
keyboard, v2 (USB `38ee:0016`, firmware by BY Tech; v1 = RongYuan `3151:502d`, being added from
`akko-protocol-3151.md`). For the v2 the vendor only ships a WebHID configurator
(`demo.hubx.pro`). This repo reverse engineers its HID protocol from captured traffic, so we can build
a native app that does what the web driver does: profiles, lighting, keymap, advanced keys,
per-key travel/rapid trigger, macros, settings.

Current phase: protocol reverse engineering is done (a few gaps remain), and the desktop app is
starting. Stack: **C++20 and Qt Quick, built with qmake6**, the way Omarchy's own apps are built.
One protocol library (`core/`) is shared by the CLI and the app.

What exists today: the core library; `magctl`, a CLI on top of it covering profile switching,
global lighting (effect, colour, brightness), the keymap and the Base Functions settings; an Omarchy bar widget that shells out to `magctl`;
and **Magnetar**, the desktop app, which follows the connected board's `akko::Model` (Settings →
Keyboard to use: Automatic or one model; the sidebar names the board; what a model lacks is
hidden) (sidebar of pages: Keys, with Action / Travel / Advanced tabs on one shared selection, Lighting (with per-key colours, and Visualiser, an audio visualiser streamed while the app is open), Macros, and Settings, which also opens Calibration and shows the device info). `MuralPage.qml`, the workbench where app-streamed effects are tried before they join Lighting, is kept but has no sidebar entry: add it back while a new effect is worked on.

Names: the project, repo and desktop app are **Magnetar**. `magctl` is the CLI inside it, and keeps
that name everywhere it appears (command, `magctl.lock`, `~/.local/state/magctl/`, log).

The repo publishes **results** (tools, decoded protocol, docs), not the raw material used to get
there: capture logs stay local and are gitignored.

## Files

| Path | What it is |
|---|---|
| `README.md` | Public overview: unofficial disclaimer, install, usage. Keep it in sync when tools change. |
| `core/` | Protocol library, plain C++20 + POSIX, **no Qt**: frames and checksum, session lock, hidraw discovery and transport, KNOWN commands. Everything that talks to the keyboard goes through it. `board.h` = `akko::Board`, the interface every keyboard backend implements, and Magnetar's canonical value types; `models.h` = `akko::Model` per supported keyboard (USB IDs, nodes, ranges, effects, feature flags) and the registry (`models()`, `findModel()`, `openBoard()`); `bytech_board.h` = `ByTechBoard`, the TAC75 HE v2 backend; `rongyuan_board.h` = `RongYuanBoard`, the v1 backend, on the `rongyuan_protocol.h` / `rongyuan_map.h` codec; `device.h` = `findBoards()` / `chooseBoard()` / `Connection`; `profile.h` / `keyboard.h` = one profile / all profiles read, planned and written back; `memory_board.h` = `MemoryBoard`, a `Board` in memory (the app's offline copy). A new keyboard = one model entry + one `Board` class. |
| `cli/` | `magctl` CLI on top of `core/`, no Qt. Prints the keyboard state as one JSON line after every command. Ranges and lists come from the connected board's `Model`; `--keyboard`/`MAGCTL_KEYBOARD` picks a board, `boards` lists them (sysfs only, no lock). Packaged as `/usr/bin/magctl`; `bin/install` puts a dev copy in `~/.local/bin`. |
| `tests/` | Qt Test suite, no keyboard needed (fake device, temp sysfs). `fixtures/` holds frames and CLI runs recorded from the original Python tool (removed; it is in git history) and frames from captures: the reference the C++ code must match. |
| `app/` | Magnetar (Qt Quick). `src/backend` = state/actions for QML; `src/device_worker` = keyboard work off the UI thread, lock taken per batch only, Mural streamed between batches in ~1 s sessions; QML: `Main.qml` (sidebar), one `*Page.qml` per page in a `PageLayout` frame, `MacrosPage.qml` records and edits macros; `SettingsPage.qml` pushes `CalibrationPage.qml` (a calibration session) on its own StackView; `KeysPage.qml` hosts `ActionTab`/`TravelTab`/`AdvancedTab` around a shared `KeyboardView`; `LightingPage.qml` has its own `KeyboardView` for per-key colours and a `ColorPicker.qml` (HSV maths and saved colours in `src/color_palette`, `QSettings`); `LightingPage.qml`'s Visualiser effect drives `src/mural_controller` (`mural` in QML: settings in `QSettings`, `src/audio_capture` = libpulse capture of a device or one app's stream, and the lists of both, `src/visualiser` = Qt-free spectrum → key colours); `src/offline_store` = each model's last known state and the app's offline copy (`~/.local/state/magnetar/`), `ReconcileDialog.qml` asks which side to keep when they disagree on plug-in; `src/hotplug_watch` = libudev watch that reconnects when a known keyboard is plugged in; `src/single_instance` = one Magnetar per user (a second launch shows the running window and quits); `src/report_listener` = read-only listener for the board's unsolicited Fn-shortcut reports (v2: `fe 0b` lighting, `fe 09` profile on the config node; v1: report 05 events on the consumer node); `src/effect_key_listener` = read-only listener on the board's consumer node for Magnetar's effect keys; `src/scancodes` = evdev → HID usages for macro recording; `src/keyboard_layout` = what typing keys print in the desktop's XKB layout (`keyLayout` in QML, display only); `src/desktop_size` = the desktop text size, `ui` in QML; `src/theme`, `src/translator` from the Omarchy app templates (MIT notice kept); `src/i18n/fr.json` = French. |
| `pkgbuild/` | Arch package for Magnetar: `PKGBUILD`, `.desktop` entry, icon. |
| `bin/` | `build` (qmake6 + make into `build/`, gitignored), `test`, `install` (CLI to `~/.local/bin`), `package` (Magnetar, `magctl`, udev rule and widget via `makepkg -fsi`, then links the widget into `~/.config/omarchy/plugins`; needs sudo, so Ilan runs it). |
| `omarchy-widget/boudbois.akko/` | Omarchy (Quickshell/QML) bar widget: profile picker, lights toggle, brightness, colour. Shells out to `~/.local/bin/magctl` if present, else `/usr/bin/magctl`, one process at a time. |
| `udev/70-akko-tac75-he.rules` | Grants the logged-in user access to the keyboard's hidraw nodes: `38ee:0016` and `3151:502d` (never `3151:502a`, the v1 bootloader). Goes in `/etc/udev/rules.d/`. |
| `akko-protocol.md` | **Source of truth** for everything decoded. Update it whenever a capture teaches us something. |
| `akko-protocol-3151.md` | Older TAC75 HE units (RongYuan, `3151:502d`): identification, commands, what the backend sends, differences, sources. Backend written, not checked on the board yet. |
| `akko-capture.js` | WebHID logger pasted into the browser DevTools console on the vendor configurator. Read-only: it wraps `sendReport`/`sendFeatureReport`/`receiveFeatureReport` and `inputreport` events, then calls the originals unchanged. |
| `akko-capture*.txt` | Raw capture logs, one per session. **Gitignored, local only.** Immutable once written. |
| `screenshots/` | Screenshots of the vendor app's pages, named `date-NN-page.png`. **Gitignored** (vendor UI). |
| `limitations.md` | Known gaps, unsolved questions, half-finished topics. Read it before starting work, update it before finishing. |
| `LICENSE` | GPL-3.0. Every source file carries `SPDX-License-Identifier: GPL-3.0-or-later`. |
| `CLAUDE.local.md` | Private, gitignored session state and handoff notes (may not exist on your machine). |

The repo copies are the source of truth; the installed copies don't update themselves. After
editing code, run `bin/test`, then `bin/install` for the CLI; `bin/package` updates everything.
Docs-only changes (`*.md`, `docs/`) need no test run. The full run takes ~12 s (the app suite in parallel, ~2 min in one process):
while iterating, run only the suite or function you touched, the full run once before the commit,
and never again on code already green since its last change.

## Commands

| Command | What it does |
|---|---|
| `bin/test` | Build, then every suite. AppTests runs one process per function or data row, `MAGNETAR_TEST_JOBS` (default: CPU count) at a time; its tests must share no files, sockets or settings (temp dirs only). Arguments or `MAGNETAR_TEST_JOBS=1` = one process. Prints all but the PASS lines (full log in `build/last-test.log`, `MAGNETAR_TEST_VERBOSE=1` for all). A process killed after 600 s gives a "HUNG" message naming the hung function, exit 124 (`MAGNETAR_TEST_TIMEOUT=<s>` to change). One build per checkout at a time: a second run waits. Builds go through ccache when installed, so a fresh worktree builds in seconds. |
| `MAGNETAR_SUITES=app bin/test <function>` | Only those suites (`core, cli, app, rongyuan, rongyuan-board`), so a function name reaches its suite. |
| `MAGNETAR_SUITES=app MAGNETAR_SCREENSHOTS=<dir> MAGNETAR_SHOT_PAGES=settings bin/test screenshots` | Offscreen screenshots, both models, EN/FR, dark/light. `MAGNETAR_SHOT_PAGES` (comma-separated: `keys, lighting, macros, settings, reconcile`) shoots only the page a UI change touched; unset = all. |
| `build/cli/magctl --keyboard v1 status` | Dev CLI on one board (`boards` lists them). |

## Sources rules (legal)

Protocol knowledge comes from our own traffic captures (vendor software ↔ a keyboard we own) or
from public open-source projects, credited by name in the protocol doc and the README. Protocol
facts are interface information, not the vendor's code. Third-party open-source projects are
allowed sources, credited, even when their authors got the protocol by decompiling
(monsgeek-akko-linux); what we never do is read, decompile or deobfuscate vendor binaries, JS or
firmware ourselves, and "decompiled source" in a conversation means such a project. To stay on safe ground:

- Never decompile or deobfuscate vendor software ourselves, and never paste vendor code, firmware
  or assets into this repo.
- Write our own code from a project's docs; copy its code only if its licence allows, credited.
- Don't publish firmware images or anything downloaded from the vendor.
- "Akko" and the product name are only used to say what hardware this works with. No logos, and
  never present the project as official or affiliated.

## Protocol in one paragraph

Vendor interface = HID interface 2, usage page `0xFF60`, report ID `9`. Write `[0x09] + 63 bytes`,
read 64 back. Frame: `cmd, sub, arg, pkt_count, pkt_index, len, payload[len]…`, checksum at byte 62
such that `(0x09 + sum(frame[0:62]) + checksum) & 0xFF == 0xFF`. `cmd | 0x80` = read; writes are
echoed back (except the Mural `08 04` stream). Multi-byte values are big-endian. Details, key IDs,
action encoding and the command tables are in `akko-protocol.md`.

## Capture workflow

New knowledge comes from capturing what the vendor web app sends, one `akko.mark()` per UI action.
Full procedure, how to ask for a capture (ready-to-paste commands), log format and one-liners:
**`docs/capture.md`**, read it before asking for or decoding a capture. Never edit an old capture;
cite captures by filename and mark in `akko-protocol.md`.

## Status labels (used in `akko-protocol.md`)

- **KNOWN**: sent by our own code and verified on the board.
- **SEEN**: write captured with a clear before/after, never sent by us.
- **DECODED**: read-only structure, understood.
- **GUESS**: plausible, needs a capture.
- **DOCUMENTED**: taken from a credited third-party project, not yet checked on our board.

Promote a label only with evidence, and say which capture/mark it came from.

## Talking to the hardware

The keyboard under test is a daily-use keyboard. Rules:

- **One session at a time.** Overlapping sessions make the firmware stop sending keystrokes until
  the next clean command. Any tool must hold an exclusive lock (magctl uses `flock`), and the web
  configurator must be closed while our code runs.
- Only send writes that are **SEEN**, **KNOWN** or **DOCUMENTED** (the last only after a
  fake-device test and Ilan's yes for its first send). Never probe unknown `cmd`/`sub` writes;
  reads (`cmd | 0x80`) are generally safe.
- Read the current value first, and be able to restore it. For advanced keys the web app always sends
  a type `00` clear before saving: do the same.
- Ask before running anything that writes to the device, and say exactly what it will change.
- Linux access needs a udev rule granting the seat user the hidraw node, e.g.
  `SUBSYSTEM=="hidraw", ATTRS{idVendor}=="38ee", ATTRS{idProduct}=="0016", TAG+="uaccess"`.
  Find the right node by matching `38EE:0016` in `uevent` and `06 60 ff` in `report_descriptor`.

## Conventions

- Hex lowercase, space-separated bytes; name commands as `cmd sub` (e.g. `04 01`, `92 00`).
- "payload[n]" offsets count from the first payload byte (frame byte 6); "frame[n]" from `cmd`.
- Keep docs in English, terse, tables over prose.
- New source files start with an `SPDX-License-Identifier: GPL-3.0-or-later` comment.
- `core/` and `cli/` stay Qt-free (the CLI has no runtime dependencies); Qt is for tests and the app.
- `magctl` keeps its commands and JSON output stable, byte for byte: the widget parses it. The
  `tests/fixtures/python-cli.jsonl` replay guards this.
- Protocol changes come with a test against a fake device before anything is sent to the board.
- App: every visible string is `qsTr()` with a French entry in `app/src/i18n/fr.json` (a test fails
  otherwise); the app shows only values read back from the board; pages appear when they work,
  never as placeholders. Check layout with offscreen screenshots in English and French, in a
  dark and a light Omarchy theme.
- App: the user knows what they're doing. Never grey out, warn about or ask to confirm a choice
  that merely looks odd; block only what can't work on the board.
- App colours come from `theme` (Omarchy `colors.toml`, light and dark); hard-code only real LED
  colours and text drawn on them.
- App sizes come from `ui` (the desktop's text size): lengths are `n * ui.unit`, font sizes
  `Math.round(n * ui.unit)`, n being the size at 14 px body text. No bare pixel sizes in QML.
- App pages don't scroll: lay out in columns; only a list that grows scrolls, in its own box.
  `pagesFitTheDefaultWindow` (tests) checks every page fits, with no overlapping controls and
  no buttons closer than the rules' gap.
- App UI rules: `docs/ui-rules.md`; every UI correction from Ilan becomes a rule there.
- A board or desktop result Ilan reports is recorded in the same turn, so no later session asks
  him to test it again: a protocol fact goes in `akko-protocol.md` / `akko-protocol-3151.md`
  (with its label), and its `limitations.md` item is removed or narrowed to what is still open.
  `limitations.md` holds open gaps only, never "checked on the board" lines.
- Nothing personal in tracked files: no home paths, usernames, machine names. That goes in
  `CLAUDE.local.md`.

## End of session

1. Update `akko-protocol.md` with anything newly decoded (and its status).
2. Move unfinished or doubtful items to `limitations.md`.
3. Write the handoff (where we are, what's next) in `CLAUDE.local.md`.
4. If Ilan validated an app change on the board this session, the installed Magnetar is stale:
   have `bin/package` run (it needs sudo, so give Ilan the command) after committing.
