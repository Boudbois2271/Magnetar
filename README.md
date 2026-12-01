# Magnetar

Open-source tools to configure the **Akko TAC75 HE** magnetic keyboard on Linux, without the
vendor's configurator: **Magnetar**, a desktop app, and `magctl`, a command-line tool for scripts
and status bars.

> **Unofficial project.** It is not affiliated with, endorsed by or supported by Akko or the
> keyboard's firmware vendor. "Akko" and "TAC75 HE" are used only to name the hardware this works
> with. The protocol was worked out by observing USB traffic between the official web app and a
> keyboard we own, and, for the RongYuan variant (`3151:502d`, in progress), from the public docs of
> [monsgeek-akko-linux](https://github.com/echtzeit-solutions/monsgeek-akko-linux) (GPL-3.0);
> no vendor code or firmware is included. Use at your own risk: writing to the
> keyboard changes its onboard settings.

## Which TAC75 HE do I have?

The TAC75 HE ships with two unrelated controllers that look and type the same:

| | v2 (newer units) | v1 (older units) |
|---|---|---|
| USB ID (`lsusb`) | `38ee:0016` (BY Tech firmware) | `3151:502d` (RongYuan firmware) |
| Serial number, last 5 digits (label under the board) | > 32000 | ≤ 32000 |
| Vendor configurator | web driver (WebHID) | Akko Cloud Driver v4 |
| Magnetar | supported | in progress |

`magctl boards` lists the ones plugged in. What each revision can do, and so what Magnetar can
offer on it, is in the "v1 vs v2" table of `akko-protocol-3151.md`.

## What's here

| Path | What it does |
|---|---|
| `app/` | **Magnetar**, the desktop app (see below). English and French. |
| `cli/` | `magctl`, the command-line tool: switch onboard profile, set lighting colour and brightness, turn lighting on/off, read and remap keys, Base Functions settings. Prints the keyboard state as JSON. |
| `core/` | The C++ library that talks to the keyboard, shared by the CLI and Magnetar. |
| `tests/` | Automated tests (no keyboard needed). |
| `omarchy-widget/boudbois.akko/` | Bar widget for [Omarchy](https://omarchy.org) built on `magctl`. |
| `udev/70-akko-tac75-he.rules` | udev rule giving your user access to the keyboard (both revisions). |
| `akko-protocol.md` | The decoded HID protocol of the v2, with how confident we are in each part. |
| `akko-protocol-3151.md` | The v1 (RongYuan): identification, protocol, what each revision can do. |
| `akko-capture.js` | Browser console logger used to record the official web app's traffic. |
| `limitations.md` | What isn't decoded or supported yet. |
| `docs/` | Longer references, e.g. `docs/capture.md` (how traffic is recorded). |

## Magnetar pages

| Page | What you can do |
|---|---|
| **Keys** | Click keys on the drawing (or drag a box, Ctrl+drag to add) and edit them together in three tabs: **Action** (what the key sends, on all three layers), **Travel** (actuation point, Rapid Trigger, dead zones) and **Advanced** (Mod-Tap, Toggle, Release, Multi-point, Dynamic keystroke, SOCD). Keycaps show what each key types in your desktop keyboard layout (AZERTY, QWERTZ…), and follow a layout switch. Action → Lighting has the keyboard's lighting keys (cycle, +/−, lights on/off) and one key per effect ("Effect: Breathing", Visualiser included) that switches straight to it while Magnetar is running. |
| **Lighting** | Lights on/off, brightness, effect, speed, colour or rainbow, with a preview of the keyboard. Colour picker (saturation/brightness field, hue strip, hex code, classic colours and 20 slots to save your own). Select keys on the preview to give them their own colour (Custom effect), with Undo and Redo (20 steps). Magnetar keeps a copy of each profile's key colours; if the keyboard's ever differ from it (keys reset on the board, or changed with another tool), **Restore saved key colors** writes the copy back, or **Keep the board's** takes theirs. The last effect, **Visualiser**, is Magnetar's own: spectrum bars from what your computer plays (through PipeWire/PulseAudio: the default output, another output, a microphone, or one app's sound alone, picked on the Source row), low notes on the left, in a rainbow or the picked colour, at the brightness set above (dark with the lights off). Under the bars, an optional background lights every key in its own colour (the picker's Background tab) and brightness, and shows on the whole keyboard when nothing plays. While it runs, the preview also draws the real spectrum as a curve over the keys (a switch under the preview hides it). It needs Magnetar open (any page, minimised too) and comes back on at the next launch if you left it on. Nothing is stored on the keyboard: pick another effect and the keyboard goes back to its own lighting within a few seconds. |
| **Macros** | Record key presses and releases with their timing, edit the steps and delays (or use the standard 50 ms), drag steps to reorder them, save them to the keyboard's 4096-byte storage. Macros are per profile; bind one to a key on Keys → Action → Macros, played a number of times, until a key is pressed, or while held. |
| **Settings** | Win Key Lock, Combo Optimization, Adaptive Calibration (v2); WASD swap, anti-mistouch, debounce, Rapid Trigger stability and the wireless sleep times (v1); **Calibrate** opens key calibration (press keys all the way down and watch each one fill in, then Finish to save; the keys don't type during a session); polling rate (125–8000 Hz; the keyboard restarts for about a second when it changes); **Backup**: **Save…** writes everything the active profile stores (keymap, travel, advanced keys, macros, key colours, lighting, name, Win Key Lock), or all profiles with the global settings above, to a JSON file; **Restore…** writes it back (only what differs, after keeping what it replaces in `~/.config/magnetar/backups/`, which **Undo restore** puts back; formats in `docs/profile-file.md`); device info (model, firmware, connection status); About. |

**Without the keyboard.** Magnetar keeps each keyboard's last known state (read whenever it is
plugged in, in `~/.local/state/magnetar/`). Pick a keyboard in Settings → Keyboard to use while it
isn't plugged in, and every page works on the app's own copy of it: edit, switch profiles, save
profiles to files. Settings → Backup → **Replace the app's state with it** puts the copy back to the
last known state. When the keyboard is plugged in again and its state, the app's copy and the last
known state don't agree (changes made in the app offline, or on the keyboard elsewhere), Magnetar asks
which one to keep: each state can be exported to a file first, then load the keyboard's state, or write
the app's state or the last known state to the keyboard. The lighting never asks: it always follows the
keyboard.

The onboard profile (1–3) is picked at the top of the sidebar, or with Ctrl+1/2/3. Everything
works from the keyboard too: Tab moves between controls; on the keyboard drawing the arrows move
between keys and Space selects (Ctrl+Space adds).

Magnetar follows the current Omarchy theme live (light or dark, background, text, accent, window
rounding), the desktop's text size (`omarchy display text size`, i.e. GNOME's text scaling factor)
and the Omarchy language.

Every page planned so far is in; Magnetar grows one page at a time.

## Install

Build requirements: Linux, a C++20 compiler, `make` and Qt 6 (on Arch:
`base-devel qt6-base qt6-declarative libpulse systemd-libs libxkbcommon wayland`). The installed `magctl` itself has no dependencies.

```sh
# Let your user talk to the keyboard
sudo cp udev/70-akko-tac75-he.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger   # or replug the keyboard

# Arch package: Magnetar (in the app launcher), magctl, the udev rule, and on Omarchy the bar
# widget, linked into ~/.config/omarchy/plugins (asks for your password)
bin/package

# Tests (optional, no keyboard needed)
bin/test

# CLI only, without the package: builds, then installs to ~/.local/bin/magctl
bin/install
```

The widget runs `~/.local/bin/magctl` when it exists, else the packaged `/usr/bin/magctl`.

## Usage

```sh
magctl                      # print state as JSON (same as `magctl status`)
magctl profile 2            # switch to onboard profile 2
magctl brightness 10        # 0-20 on v2, 0-4 on v1
magctl color '#ff6a00'      # fixed colour, or: magctl color rainbow
magctl toggle               # also: on, off (off remembers the last brightness)
magctl keymap fn            # a layer of the active profile: default, fn or fn1
magctl keymap default reset # Default or Fn layer back to factory
magctl key default 2a       # one key: ID in hex (2a = Caps Lock), its action and factory action
magctl key default 2a '00 01 00 00'  # Caps Lock becomes Left Ctrl
magctl key default 2a factory        # also: unbound (the key does nothing)
magctl settings             # Base Functions: Win key lock, polling rate, combo optimization, adaptive calibration
magctl settings win-key-lock on      # also: combo-optimization, adaptive-calibration (on/off)
magctl settings polling-rate 1000    # 125-8000 Hz; the keyboard restarts after a change
magctl settings debounce 5           # v1 only: debounce (0-50 ms), rt-stability (0-5, 25 ms each),
                                     # wasd-swap, anti-mistouch (on/off), idle-sleep-bt, idle-sleep-24g,
                                     # deep-sleep-bt, deep-sleep-24g (seconds, 0 = never)
magctl boards               # the supported keyboards plugged in, and which one magctl uses
magctl --keyboard v1 status # with both plugged in: pick one (v1, v2, tac75he-v1, tac75he-v2, or an identity from `boards`)
```

With several keyboards plugged in, `magctl` uses the first one `boards` lists unless
`--keyboard` (or the `MAGCTL_KEYBOARD` environment variable) names another: a model id
(`tac75he-v1`, `tac75he-v2`, or `v1`/`v2` for short, any case) or an identity from `boards`. A named keyboard that
isn't plugged in is an error, never a fallback to the other one. Ranges (brightness, polling rates,
layers, settings) are those of the keyboard in use.

`magctl` was called `akkoctl` before; the old name is gone, with no compatibility shim: the old
lock, state directory (`~/.local/state/akkoctl/`) and `AKKOCTL_KEYBOARD` are not read.

Key IDs and the 4-byte action format are in `akko-protocol.md` (Units, Keymap). `magctl key`
only sends action forms captured from the vendor app (keys and shortcuts, mouse buttons, media,
macros, lighting keys, Fn/Fn1, unbound); `factory` puts back whatever the key shipped with.

Close the vendor web app while using `magctl`: if two programs talk to the keyboard at the same
time, the firmware stops sending keystrokes until the next clean command (`magctl status` or a
replug fixes it). `magctl` locks the device so two copies of itself can't collide.

## Contributing

Protocol gaps are listed in `limitations.md` and under "Still to capture" in `akko-protocol.md`.
To help, record the official web app's traffic with `akko-capture.js` (instructions in
`docs/capture.md`) while changing one setting at a time. Please don't decompile or
copy the vendor's code or firmware: observed traffic and credited open-source docs only.

## License

[GPL-3.0-or-later](LICENSE).

The icons in `app/src/icons/` are from [Lucide](https://lucide.dev) (ISC; some derived from Feather, MIT), see `app/src/icons/LICENSE`.
