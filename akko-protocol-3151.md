# Akko TAC75 HE, RongYuan variant (3151:502d): what we know

The TAC75 HE (model K0028) ships with two different controllers. They look identical and type the
same, but speak unrelated configuration protocols:

| Variant | USB ID | Firmware / chip | Vendor configurator | Magnetar |
|---|---|---|---|---|
| Newer units | `38ee:0016` | BY Tech | "TAC75 HE Driver (Web)", `demo.hubx.pro`, WebHID | supported (`akko-protocol.md`) |
| Older units | `3151:502d` | RongYuan (RY5088 family, as used by MonsGeek/Akko "Akko Cloud" boards) | Akko Cloud Driver v4 (Windows/macOS), `web.akkogear.com` | supported (`RongYuanBoard`, this file) |

Akko's download centre (akkogear.eu, "TAC75 HE Driver(Web)" entry) gives the rule: serial number's
last five digits ≤ 32000 → V4 (Akko Cloud) driver; > 32000 → the web driver. The serial is on the
label under the board; the USB descriptor carries none (`iSerial 0`).

Status labels as in `akko-protocol.md`. Writes sent to our board so far are marked KNOWN or "on our
board" in "What the backend sends"; every other write is unsent.

## Identification (DECODED, read from sysfs on a white unit, 2026-11-30)

- USB `3151:502d`, product string "Akko Keyboard", manufacturer string empty, no serial,
  `bcdDevice 0502` (firmware 5.02), USB 2.0 high speed (480 Mb/s).
- `3151:502d` is **shared by several other brands' boards** using the same RongYuan platform
  (Attack Shark X68HE, MechLands M75, AJAZZ AK680MAX, MonsGeek X65HE, per their public projects).
  The USB ID alone doesn't prove it's a TAC75 HE: the device ID does (`8f` → 2782, DECODED below).
- `3151:502a` is reported as the RongYuan bootloader (firmware update mode). Never match it.

| Interface | hidraw (this laptop) | Report descriptor | Reports |
|---|---|---|---|
| 0 | `hidraw0` | boot keyboard (`05 01 09 06 …`) | 8-byte boot report, 5 LED output bits |
| 1 | `hidraw1` | consumer (ID 03, u16), system control (ID 02, u16), NKRO bitmap (ID 01, 120 bits), mouse (ID 06), vendor `0xFFFF` usage 1 (ID 05, 31 bytes input) | input only |
| 2 | `hidraw2` | `06 ff ff 09 02 a1 01 09 02 15 80 25 7f 95 40 75 08 b1 02 c0` | **one 64-byte feature report, no report ID**, no input or output report |

Consequences for our code (independent of the command set):
- Configuration goes through `HIDIOCSFEATURE` / `HIDIOCGFEATURE` ioctls on interface 2, not
  `write()`/`read()` like the BY Tech board. Our `Transport` needs a feature-report mode.
- Interface 1's vendor report ID 05 carries unsolicited board events (the equivalent of our
  `report_listener`). DOCUMENTED, table below.
- Consumer reports use ID **03** here, not 04 (`kConsumerReportId`).

## Command set

Sources, by label:
- **DOCUMENTED**: monsgeek-akko-linux's `docs/PROTOCOL.md` and Rust code (GPL-3.0, credited in the
  README), read 2026-11-30. Their docs mostly describe firmware v407; ours is v502.
- **DECODED**: our own read-only dump of the white board, `akko-capture-3151-reads1.txt`
  (2026-11-30, GET commands only, nothing written). Labels such as "GET 8f" or "GET_KEYMATRIX l0 p0"
  name its exchanges; `tests/fixtures/rongyuan-reads.txt` holds them in our format.

Third-party work: `echtzeit-solutions/monsgeek-akko-linux` (above; one of its issues shows a TAC75
HE at `3151:502D`, firmware v502, device ID 2782, working with it) and
`YaBulochka/akko-tac75-he-openrgb` (OpenRGB plugin, needs a patched firmware; not used). Both say
their protocol came from the vendor's Windows driver and firmware; we never read those ourselves.
Interface facts aren't protected by copyright in the EU (CJEU C-406/10, SAS Institute) and
decompiling for interoperability is allowed (2009/24/EC, art. 6); we write our own code and credit
them (not legal advice). Facts we
take stay DOCUMENTED until our code has used them on the board (then KNOWN), and every write gets a
fake-device test and my yes before its first send.

Code: `core/rongyuan_protocol.*` (frames, `akko::ry`), `core/rongyuan_map.*` (to Magnetar's types),
`core/rongyuan_board.*` (`RongYuanBoard`, the backend: what it sends below), tests in
`tests/tst_rongyuan.cpp` and `tests/tst_rongyuan_board.cpp`.

### What the backend sends (all DOCUMENTED until checked on our board)

| Board call | Requests | Notes |
|---|---|---|
| reads | `84`, `87`, `8f`, `83`, `86`, `89`, `91`; `8a`/`90` pages; `8b` pages (until the macro's end marker); `8c` × 6; `e5` tables `00 01 02 03 04 06 07 09 0a fb fe` | read-only; `84 87 83 8a 90` sent by `magctl` on our board 2026-12-01, answers right: KNOWN |
| `setProfile` | `04 p` | 50 ms, then `84`; sent by the app and `magctl` on our board, timing measured: KNOWN |
| `setLighting`, `setEffect` | `07` (current `87` modified: direction kept, effect 13 gets slot 0) | then `87` |
| `setBaseSetting` (polling rate) | `03 00 code` | then `83` |
| `setBaseSetting` (debounce) | `06 ms`, 0-50 | then `86`; never sent to our board yet |
| `setBaseSetting` (WASD swap, anti-mistouch, RT stability) | `89` read, then `09` with that one field changed, os and fnLayer as read | then `89`; never sent to our board yet |
| `setBaseSetting` (a sleep time) | `91` read, then `11` with that one time changed, the other three as read | then `91`; never sent to our board yet |
| `setKey`, `resetLayer` | `0a` per key (commit on the last), `10` per key (Fn, Windows); `0b` first when a "Times n" binding changes the macro's repeat | then `8a`/`90` |
| `setTravel` | `65` per key, subs `00 01` / `02 03 07` / `fb 06`, only values that change, last commits | then the `e5` tables |
| `setColors` | `0c` × 7, user picture slot 0 | then `8c` |
| DKS | `65 00`, `65 01` (only if the actuation point moves), `65 07` mode 2, `65 04`, `65 08`, then `0a` layers 0-3 | order of monsgeek-akko-linux's `set_dks_config` |
| Snap Tap (SOCD) | `65 09` both keys; clearing writes `ff` | |
| clear DKS | `65 07` back to mode 0 (Rapid Trigger bit kept), `0a` layer 1 emptied | layer 0 left as it is |
| macros | `0b` pages per slot that changes; slot 0-15, ≤ 256 bytes (the firmware's 9 chunks / 514 bytes never reached) | then `8b`; one page KNOWN (`0b` row below); the app saved, named and deleted macros on our board 2026-12-01 |
| `calibrate` | `1c 01`, ~2 s, `1c 00`; `1e 01`, `e5 fe` polled, `1e 00` (also on errors) | |
| `streamBands` | `07` Music bars (unless 20/22 is on), `0d` every 20 ms, `07` back as it was | the app keeps Music bars on between its ~1 s sessions: `07` back only when the stream ends; used by the app on our board (no flash between sessions) |

Never sent: `01` (factory reset), `17`, `08` (side LEDs). `06`, `09`, `11`: in the backend and the
app, not sent to our board yet (the first send needs my OK).

Transport timing: see "Timing" below.

### Timing (KNOWN for reads and `04`, measured 2026-12-01, firmware 5.02, wired)

Measured with a throwaway tool through `core/` (lock held, `HidrawTransport`), 50+ tries each.

| What | Measured |
|---|---|
| `SET_FEATURE` ioctl | ~0.3-0.5 ms |
| `GET_FEATURE` ioctl | ~0.5 ms |
| Idle board, `84 87 8f 83`, `8a` and `e5` pages | answer ready at the first GET: SET → answer ~1 ms (0.9-1.0, max 1.04); 0 early reads in 320 requests |
| A GET before the board got to the request | reads the request itself back (the board answers in the same buffer); a GET after a write, with no request since, reads the write. Never the previous answer |
| `04` | `84` read at once shows the new profile (~1.4-1.9 ms after the `04`) |
| After `04` | busy: a request sent 0-5 ms after it is answered at once; at 6-8 ms waits until ~9 ms; at 10-38 ms waits until ~39 ms (max 43.3); from 40 ms answered at once. A request sent while busy waits in the buffer, and a second SET then replaces it: a write sent while busy and followed by a request is lost (`04` then `04` then `84` at once: 4 of 60 second switches lost) |
| Tables after `04` | the first `e5` pages (travel tables) read within ~10-15 ms of the `04` return the old profile's values (5-9 of 39 reads when read at once, 2-3 after a 10 ms wait, 0 in 30 runs after 20 ms or more); `87` read at once was right |
| Answers equal to the request | `84` on profile 1 and `83` at 8000 Hz come back byte for byte as sent: such an answer can't be told from a request not processed yet |

What the backend does (`RongYuanTiming`): GETs back to back after the request, an answer must
differ from the request (paged) or echo the command, not be the last write, and read the same
twice in a row; an echoed answer equal to the request is taken after 50 ms (above the busiest
window); 100 ms without an answer = the request again, 3 times. 50 ms after `04` before
anything else. Writes other than `04` are not measured: 30 ms after a write, 250 ms after one
that commits (margin over monsgeek-akko-linux's wired timings).

Before / after on our board (`RongYuanBoard` with each timing, wall time):

| Operation | Requests | Before (20 ms reads, 250 ms after `04`) | After |
|---|---|---|---|
| `setProfile` (to profile 2) | 2 | 271 ms | 52 ms |
| `setProfile` (to profile 1: `84` answer equals the request) | 2 | 271 ms | 101 ms |
| `readProfile` (one profile, everything) | 76 | 2.40 s | 0.11 s (0.10 s, 74 requests, with `84` asked once) |
| `readKeyboard` (connect: 4 profiles, 3 switches and back) | 310 | 11.99 s | 0.89 s (0.78 s, 302 requests, with `84` asked once) |
| `magctl --keyboard v1 status` (whole process) | | 0.10 s | 0.11 s |

Of the 0.89 s, ~0.3 s were the 50 ms waits on answers equal to their request (`84` read on
profile 1 by each layer read, `83`). `RongYuanBoard` now asks `84` once per Board object (one
session, lock held) and after each `04`, and addresses the tables with that profile: 0.78 s.
What's left is ~300 requests at ~1 ms each and the four `04` switches (50 ms, plus a 50 ms `84`
read back on profile 1).

Read-only re-check after that change (2026-12-01, 5 runs each, both boards plugged): lock + open
51 ms; `profile()` + `baseFunctions()` + `readProfile` of the active profile 1 at 8000 Hz 0.21-0.22 s
(the `84` and `83` answers equal their requests: two 50 ms waits); `magctl --keyboard v1 status`
0.11 s. A connect read (four of these and the `04` switches) holds the lock ~1 s, well under the
5 s other tools wait for it.

### Frames

| Item | Layout | Status |
|---|---|---|
| Report | one 64-byte feature report on interface 2, report ID 0: `HIDIOCSFEATURE`, then `HIDIOCGFEATURE` for the answer | DECODED (descriptor), DOCUMENTED (use) |
| Request | `cmd, p1..p6, chk, data…`: `frame[0]` is the command, `frame[7]` the checksum, data from `frame[8]` | DECODED |
| Bit7 checksum | `frame[7] = 0xff - (sum(frame[0..6]) & 0xff)` | DECODED: every request in the dump |
| Bit8 checksum | `frame[8] = 0xff - (sum(frame[0..7]) & 0xff)`: LED writes `07` and `08` only | DOCUMENTED |
| Read | `cmd \| 0x80` | DOCUMENTED, DECODED |
| Answer | the board answers in the buffer it was sent, overwriting what it fills | DECODED |

What answers look like (DECODED):
- Echoing GETs keep `frame[0] = cmd` (`8f`, `87`, `88`, `91`). `91` even keeps the request's
  checksum `6e` at `frame[7]`, data from `frame[8]`: proof the answer is written in place.
- Paged reads (`8a`, `90`, `8b`, `8c`, `e5`) overwrite the whole frame with raw data, no echo.
- `80`, `83`, `84`, `85`, `86`, `89`, `97` and `e6` came back byte for byte as sent. That means
  either "not handled" or "every field it fills is 0"; a dump can't tell the two apart. To settle
  it: change the value on the board (Fn shortcut), then read again.
- Writes: their tools read the report back after a write; what v502 answers to a write is
  unverified (we sent none).

### Commands

| Cmd | What | Layout | Status |
|---|---|---|---|
| `01` | factory reset | `[01]`: Magnetar never sends it | DOCUMENTED (doc only) |
| `03` / `83` | polling rate | set `[03, 00, code]`; answer `[2]` = code. Codes 0-6 = 8000, 4000, 2000, 1000, 500, 250, 125 Hz | DOCUMENTED; `83` echoed (= code 0, 8000 Hz, plausible: high speed USB) |
| `04` / `84` | profile | `[04, p]`, p 0-3; answer `[1]` | KNOWN: Magnetar's connect read cycles profiles 0-3 and back on our board, 2026-12-01 |
| `85` | LED on/off | read only; off = effect 0 | DOCUMENTED; echoed |
| `06` / `86` | debounce | `[06, ms]`, 0-50 | DOCUMENTED; `86` echoed |
| `07` / `87` | LED | `[07, mode, speed, brightness, option, r, g, b, chk8]` (below) | DECODED read: `01 02 04 07 ff ff ff` = Constant, speed 2, brightness 4, white |
| `08` / `88` | side LEDs | as `07`, speed not inverted | DECODED read: `01 03 04 08 ff ff ff`. Whether this board has side LEDs: unknown |
| `09` / `89` | keyboard options | `[09, os, fnLayer, antiMistouch, rtStability, wasdSwap]`: os 0 Win 1 macOS 2 iOS 3 Android; rtStability 0-5 (25 ms steps); write the whole set back | DOCUMENTED; `89` echoed |
| `0a` / `8a` | keymatrix | set `[0a, profile, key, 0, 0, commit, layer, chk, config(4)]`; get `[8a, profile, ff, page, layer]` → 16 configs, 8 pages | DECODED read (layers 0 and 1); set DOCUMENTED |
| `0b` / `8b` | macros | set `[0b, slot, page, len, last, 0, 0, chk, data ≤ 56]`; get `[8b, index, page]` → 64 bytes | DECODED read (macro 0); set KNOWN for one page (2026-12-01: slot 0 written `01 00 00 00` and back to `00 00 00 00`, read back right) |
| `0c` / `8c` | user picture (per-key colours) | set `[0c, slot, ff, page, len, last, 0, chk, 56 bytes]` × 7; get `[8c, slot, ff, block]` × 6 | DOCUMENTED |
| `0d` | music bands | `[0d, 0 × 6, chk, 16 bands 0-6]`, ~50 Hz while effect 20 or 22 runs | DOCUMENTED |
| `80` | revision | echoed | DECODED (meaning unknown) |
| `8f` | device info | answer `[1..4]` device ID u32 LE, `[7..8]` firmware u16 LE | DECODED: 2782 (TAC75 HE), `0x0502` |
| `10` / `90` | Fn table | set `[10, sys, profile, key, 0, 0, 0, chk, config(4)]`; get `[90, sys, profile, ff, page]`. sys 0 Windows, 1 Mac | DECODED read (sys 0); set DOCUMENTED |
| `11` / `91` | sleep | u16 LE × 4 at `frame[8..15]`: idle BT, idle 2.4 GHz, deep BT, deep 2.4 GHz, seconds, 0 = never; wireless only | DECODED read: 120, 120, 900, 600 |
| `17` / `97` | auto OS detection | | DOCUMENTED; `97` echoed |
| `1c` | calibrate rest | `[1c, 1]` start, wait ~2 s, `[1c, 0]` stop | DOCUMENTED |
| `1e` | calibrate bottom | `[1e, 1]` start, press every key fully, `[1e, 0]` stop; progress through `e5 fe` | DOCUMENTED |
| `65` / `e5` | magnetism | set `[65, sub, flag, key \| page, commit, 0, 0, chk, data]` (flag 0 = one key, 1 = 56-byte page of the table, last page commits); get `[e5, sub, 1, page]` → raw | DECODED reads (subs `00 01 06 07 09`); set DOCUMENTED |
| `e6` | feature list | echoed | DOCUMENTED |

Multi-byte values are **little-endian** here (big-endian on the BY Tech board).

### Lighting (`07`)

- Speed and brightness 0-4. On `07` the speed is inverted on the wire (0 = fastest); on `08` it isn't.
- Option byte: high nibble = direction, or the user-picture slot (effect 13), or the music style
  (effects 20, 22); low nibble = colour mode.
- Colour mode: 7 = rainbow (DECODED: their code's `DAZZLE_ON = 7`; their docs say 8). Our board reads
  `07` and shows a rainbow; with rainbow turned off it shows plain white (the RGB `ff ff ff`).
- Music modes: option = `style << 4 | 4` (bars in the RGB colour) or `| 8` (rainbow); style 0
  vertical bars, 1 from the centre, 2 from the left.
- Effects 0-25 (names from their code): 0 Off, 1 Constant, 2 Breathing, 3 Neon, 4 Wave, 5 Ripple,
  6 Raindrop, 7 Snake, 8 Reactive, 9 Converge, 10 Sine Wave, 11 Kaleidoscope, 12 Line Wave, 13 User
  Picture, 14 Laser, 15 Circle Wave, 16 Starry, 17 Aurora, 18 Flash Away, 19 Layered, 20 Music
  Patterns, 21 Screen Sync, 22 Music Bars, 23 Train, 24 Fireworks, 25 Per-Key Animation. Their docs
  name 16-19 differently, and only the docs list 25.
- User pictures: 5 slots of 378 bytes (126 positions × RGB, by matrix index).

### Key positions (DECODED, `GET_KEYMATRIX l0 p0-p7`)

Matrix index = column × 6 + row (column-major), 126 positions. Layer 0 of our board holds plain
usages, which matched each key to its Magnetar key ID; the full table is `kPositions` in
`core/rongyuan_map.cpp` (83 keys). Positions 10 and 75 hold ISO `\` (`64`) and non-US `#` (`32`):
the ANSI board has no such keys, but the firmware has travel values for them. Positions 11, 29, 35,
47, 53 and 90 onwards are empty. Fn sits at 65 as `[0a 01 00 00]`.

### Key configs (4 bytes, keymatrix and Fn table)

| Type | Bytes | Meaning | Magnetar |
|---|---|---|---|
| `00` | `00 u1 u2 u3` | up to 3 usages; modifiers are `e0`-`e7`; a lone usage sits in `u2` | key / combo |
| `01` | `01 00 bb 00` | mouse button | mouse (numbering 1-5 GUESS) |
| `03` | `03 00 lo hi` | consumer usage | consumer |
| `08` | `08 00 aa nn` | profile: aa 1 next, 2 previous, 3 cycle, 4 = profile nn | profile nn only |
| `09` | `09 kk nn 00` | macro nn: kk 0 = play the macro's repeat count, 1 = toggle, 2 = while held | Times n / Until key pressed / While held |
| `0a` | `0a ff 00 00` | board function: `01` Fn, `02` Game mode (their name, from their v407 firmware: a held-state bit; no Magnetar action, kept raw), `03` Win lock, `0a` WASD swap, `0b` NKRO?, `0c` Fn lock? (their names), `17`? | Fn only |
| `0d` | `0d tt …` | lighting: `01 04..07 00` effects, `02 01/02` brightness ±, `03 02/01` speed ±, `05 00 01/02` direction ±, `05 01 00` colour | ± and colour, by factory-Fn analogy |
| `0e`, `15` | | connection, gamepad | none |
| `00 00 00 00` | | layer 0: silent; alternate layer and Fn table: falls through | Unbound on Default; on Fn, read as the Default key's action |

Layers: keymatrix 0 = normal, 1 = the alternate layer chosen by `09` fnLayer, 2-3 = DKS actions.
The Fn table is a separate store per OS. Magnetar's Default ↔ keymatrix 0, Fn ↔ Fn table sys 0,
Fn1 ↔ nothing (the alternate layer is the closest, but it replaces the base layer).

Our board's Fn table, sys 0 (DECODED, `GET_FN sys0 p0-p7`): Esc → `` ` ``, `` ` `` → `[0a 02]`, F1
→ `194`, F2 → `18a`, F3 → `221`, F4 → `223`, F5 → `183`, C → `192`, F6 → `cd`, F7 → `b6`, F8 →
`b5`, M → `e2`, `,` → `ea`, `.` → `e9`, LWin → Win lock, W → WASD swap, L → `[0a 0c]`, RAlt →
`[0a 0b]`, RCtrl → `[0a 17]`, G/F9 H/F10 J K → profiles 0-3 (G and F9 both 0, H and F10 both 1), I →
Insert, P → PrintScreen, Backspace → Delete, F11 and F12 → themselves, `-` `=` speed, ↑ ↓
brightness, ← → direction, `\` colour, Home PgUp PgDn End → effects (`0d 01 04..07`).

### Macros (`0b` / `8b`)

- 16 slots of 256 bytes. Data: repeat count u16 LE, then per event `[usage, 80 | delay]` for 1-127
  ms (bit 7 = press) or `[usage, dir, lo, hi]` for longer delays, then `00 00`. Key events only.
- `GET_MACRO` steps 512 bytes per index (documented firmware bug, v407): slot n is index n/2, pages
  `(n % 2) × 4` to `+3`. DECODED in part: index 0 page 0 = our macro 0, index 2 page 0 = erased.
- Our macro 0 (DECODED): repeat 5, a b c Space typed with 30 ms delays.
- One set of 16 macros for every profile (`8b`/`0b` carry no profile; DECODED from the frames,
  unlike the v2's per-profile macros). Keys on every profile play the same slots, so a deletion
  that moves slots down must renumber every profile's bindings: Magnetar switches to each profile
  (`04`), rebinds, and switches back. On our board (2026-12-01, nothing bound): saving an empty
  macro 0.30 s, deleting it with the three other profiles checked 0.76 s.
- What Magnetar writes (its own convention, the firmware has no "in use" flag): a macro with no
  steps = repeat 1 (or the slot's count) and the end marker; a removed macro = repeat 0 and the end
  marker. Read back, a slot is in use when not erased and its repeat or steps are not 0.

### Magnetism (`65` / `e5`)

| Sub | Value | Meaning | Status |
|---|---|---|---|
| `00` | u16 | actuation point | DECODED: 360 (1.8 mm), 400 on 10 and 75 |
| `01` | u16 | release point | DECODED: 360, 560 on 10 and 75 |
| `02` / `03` | u16 | Rapid Trigger press / release distance | DOCUMENTED |
| `04` | u16? | DKS trigger point (docs: 4 bytes per key, code: u16) | DOCUMENTED |
| `05` | u8 | mod-tap time, 10 ms steps | DOCUMENTED |
| `06` | u16 | bottom dead zone | DECODED: 60 (0.3 mm) |
| `07` | u8 | key mode: 0 Normal, 2 DKS, 3 Mod-Tap, 4 Toggle hold, 5 Toggle dots, 7 Snap Tap, `\| 80` = Rapid Trigger | DECODED: all 0 |
| `08` | 4 × u8 | DKS rows, write (one key) | DOCUMENTED |
| `09` | u8 | Snap Tap partner index, `ff` none | DECODED: `ff`, except page 0 starts `00 00 0b` (unexplained) |
| `0a` | u8 | DKS rows, read: 8 pages, row r of key k at `r × 128 + k` | DOCUMENTED |
| `fb` | u16 | top dead zone in their docs | Not on ours (5.02): values drift on their own (one key 680, then 640, minutes apart; others 0, 1, 256, 257). Never read or written |
| `fc` | u16 | switch type | DOCUMENTED |
| `fe` | u16 | calibration progress; 300 or more = key calibrated | DOCUMENTED |

- Units: 1/200 mm on firmware 0x0500 and later (ours), 1/100 from 0x0300, 1/10 before. DECODED for
  ours: at 0.01 mm the ISO keys' release point 560 would be 5.6 mm, deeper than the switch. 0.005
  mm is Magnetar's unit too.
- DKS row byte: 2 bits per phase (press to trigger, press to actuation, lift from actuation, lift
  past trigger), 0 none, 1 once, 2 held until the next phase, 3 held to the end. Actions come from
  keymatrix layers 0-3; points from `04` (trigger) and `00` (actuation).

### Unsolicited reports (interface 1, DOCUMENTED)

Report ID `05`, 31 bytes: `[05, kind, …]`.

| Kind | Meaning |
|---|---|
| `00` | all zero = wake; `01` / `02` at `[2]` = idle / deep sleep |
| `01` | profile `[2]` |
| `03` | board function: `[2]` state, `[3]` what: `01` Win lock, `03` WASD swap (`[2]` = 8 swapped), `08` Fn layer, `09` backlight, `11` dial |
| `04` `05` `06` `07` | effect, speed, brightness, colour |
| `08`-`0b` | the same for side LEDs |
| `0d` | factory reset |
| `0f` | saving: 1 started, 0 done |
| `13` | sleep |
| `1b` | key depth `[2..3]` u16 LE, key `[4]` (while depth monitoring is on) |

Consumer keys: report ID `03`, u16 LE usage, 0 = released.

## v1 vs v2: what each can do

v1 = this RongYuan board (`3151:502d`), v2 = the BY Tech board (`38ee:0016`) Magnetar supports.
"Codec" = what `core/rongyuan_*` converts to Magnetar's types today.

| Feature | v2 (BY Tech) | v1 (RongYuan) | Codec |
|---|---|---|---|
| Profiles | yes, named | 4, no names | profile switch |
| Global lighting effect, speed, brightness, colour | yes | yes (26 effects, own list) | `Led`; effect numbers don't match v2's; colour mode 7 = rainbow (seen on our board) |
| Lighting on/off | yes | effect 0 | |
| Per-key colours | yes | 5 user pictures | `setUserpic`; backend uses slot 0 under effect 13 |
| Live per-key stream (Mural, Visualiser) | yes, stock firmware | no documented stream | — (`streamMural` throws) |
| On-board music visualiser | no | effects 20, 22 + bands | `streamBands` |
| Side LEDs | no | read answers; presence unknown | `Led` |
| Keymap Default / Fn | yes | keymatrix 0 / Fn table | yes; reset = our board's read tables; other configs kept raw |
| Fn1 layer | yes | no | — |
| Alternate layer (swaps the base layer) | no | keymatrix 1 | configs only |
| Mac Fn table | no | yes | configs only |
| Key, combo, consumer, mouse, profile, macro actions | yes | yes | yes (3-usage combos and next/previous profile: no) |
| Lighting actions | yes | ±, colour, effects | ± and colour |
| Win lock, WASD swap, NKRO and other board functions as keys | no | yes | — |
| Macros | names, mouse steps, per-key repeat | no names, keys only, repeat kept in the macro | `toMacro`, `toRyMacro`; names in the app's state folder (`<model>-macro-names.txt`, per slot and steps) |
| Actuation, Rapid Trigger, dead zones | yes | bottom dead zone only (`fb` unusable) | `toTravel`, `fromTravel` |
| Separate release point | no | yes | kept as read |
| DKS | 4 depths | 2 points (trigger, actuation) | `toAdvanced`, `toRyDks` |
| Mod-Tap | yes | key mode 3 | — (where its actions live: unknown; not offered) |
| Toggle | yes | key modes 4, 5 | — (same; not offered) |
| SOCD | 4 modes | Snap Tap pairs | `snapTapAsSocd` (last input, GUESS) |
| Multi-Point, Release | yes | no | — |
| Calibration | yes | yes, progress only (no stored values) | rest then bottom; progress as samples |
| Polling rate | yes | yes (to 8000 Hz) | yes |
| Debounce, sleep times, anti-mistouch, RT stability, WASD swap | no | yes | `BaseSetting` (`magctl settings`) |
| OS mode, alternate layer (`09` os, fnLayer) | no | yes | kept as read |
| Factory reset | | `01` | documented only |
| Board events | `fe 0b`, `fe 09` | report `05` | `parseEvent` |

## Captures (optional now)

Only needed where their docs turn out wrong on v502.

`akko-capture.js` won't work as is: per the projects above, the Akko Cloud web app talks to a
local driver service (gRPC-Web on `localhost:3814`), not to the board over WebHID. Clean options:

1. **Windows machine or VM + Linux `usbmon`** (preferred): run Akko Cloud v4 on Windows, pass the
   board through to the VM, record USB traffic on the Linux host with `usbmon` / Wireshark,
   one marker (timestamp + note) per UI action. Pure observation of vendor software ↔ our board.
2. First check whether `web.akkogear.com` in Chromium on Linux offers a direct WebHID path for
   wired boards. If it does, `akko-capture.js` (feature-report wrapping already in it) works
   unchanged. Observe only the page's behaviour; never read its JavaScript.

Captures stay local and gitignored (`akko-capture-3151-*.txt` / `.pcapng`), as for the BY Tech board.
