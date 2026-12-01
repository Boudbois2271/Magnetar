# Profile backup file (format version 1)

Magnetar's Settings → Backup saves the active profile, or all profiles, to one JSON file and restores it.
Code: `core/profile.{h,cpp}` and `core/keyboard.{h,cpp}` (read, plan, write), `app/src/profile_file.{h,cpp}` (JSON).

## What is in it

Everything akko-protocol.md lists as per profile:

| Field | Board | Notes |
|---|---|---|
| `name` | `9a PP` / `1a PP` | `null` = the stock name (all `ff`): never written back, a write for it was never captured |
| `lighting` | `84 01` / `04 02` + `04 01` | the active effect and its colour mode, colour, brightness (0–20), speed (0–4). Other effects' own colour and speed are not read |
| `winKeyLock` | `84 15` / `04 15` | the one Base Function known to be per profile |
| `keymap.default` / `fn` / `fn1` | `83 LL` / `03 LL` | key ID (2 hex digits) → action (4 hex bytes, as `magctl`) |
| `travel` | `93`/`99`/`96 00` / `13`/`19`/`16 00` | key ID → raw board units (0.005 mm): `actuation`, `actuationTail` (byte kept as read), `rapidTrigger`, `press`, `release`, `rapidTail`, `deadZones`, `deadTop`, `deadBottom` |
| `colors` | `86 00` / `06 00` | key ID → `#rrggbb` (Custom effect) |
| `advanced` | `92 00` / `12 00` | `{type, data}`: `toggle`, `modTap`, `dks`, `socd`, `multiPoint`, `release`; `data` = the `12 00` payload in hex. A SOCD pair is one record |
| `macros` | `85 00` / `05 00` | macros are per profile (akko-protocol.md, Macros), so they are in: keys bound to a macro point at it by index, and a keymap without its macros would run the wrong ones. `{name, steps: [{press, delayMs, usage, kind}]}`, `kind` as in `core/macro.h` |

Left out: polling rate (most likely global, and a write restarts the board), Combo Optimization and
Adaptive Calibration (whether they are per profile is unknown), switch model (`15 00`, SEEN only),
calibration (no write back exists).

Header fields: `format` = `"magnetar-profile"`, `version` = 1, `device` = `"38ee:0016"`, and for the
reader only `firmware`, `profile` (1-based, where it was saved from) and `saved` (local time).

## Restore

1. The file is refused, before anything is sent, if `format` or `device` differ, `version` is newer
   than the app's, or a field is missing or of the wrong kind.
2. The active profile is read whole. Only what differs is written; each value that would be written is
   checked first (`akko::planRestore`): the editors' ranges, keymap actions in a form captured from
   the vendor app (or the key's factory action), `advancedProblem()`, `macrosProblem()`, profile
   name rules. Any refusal sends nothing.
3. The profile as read is saved to `~/.config/magnetar/backups/profile-N-<time>.json` (the newest 20
   are kept). Settings' Undo restore restores it.
4. Writes, in this order: name, macros (before the keymap, so bound keys find their macro), keymap
   keys (Default, Fn, Fn1), advanced keys the file doesn't have cleared, the file's advanced keys
   (their keys cleared first with type `00`, both keys of a SOCD pair), travel (actuation, Rapid
   Trigger, dead zones), key colours, Win Key Lock, effect (`04 02`, when it differs), lighting block
   (`04 01`). Every write is read back by the call that makes it.
5. Everything is read again; the app shows the read-back and says if it differs from the file.

A file restores into whichever profile is active, not the one it was saved from.

## All profiles (`magnetar-keyboard`)

`format` = `"magnetar-keyboard"`, same header otherwise (no `profile`), plus:

| Field | Notes |
|---|---|
| `active` | 1-based, the profile active when saved; for the reader only (a restore leaves the active profile as it is) |
| `settings` | what the model has of `pollingRate` (Hz), `comboOptimization`, `adaptiveCalibration`, and (v1) `debounce` (ms), `wasdSwap`, `antiMistouch` (true/false), `rtStability` (0-5, 25 ms each), `idleSleepBt`, `idleSleep24g`, `deepSleepBt`, `deepSleep24g` (seconds, 0 = never). The v1 ones may be missing (files from before them): they are then left as the board has them, never compared or written |
| `profiles` | one object per profile, in order, each with the fields of a profile file above (`name` … `macros`) |

A restore reads every profile (each made active in turn, then the active one again), plans each one
as above (any refusal sends nothing, a profile count other than the board's is refused), keeps the
whole keyboard as it was in `~/.config/magnetar/backups/keyboard-<time>.json`, then writes each
profile that differs (made active first), switches back, and writes the settings, the polling rate
last (the keyboard restarts after it).

The same format holds what Magnetar keeps of each model in `~/.local/state/magnetar/`:
`<model>-last-known.json` (the board as last read) and `<model>-app.json` (the app's own copy, edited
while that keyboard isn't plugged in).
