# Akko TAC75 HE, RongYuan variant (3151:502d): what we know

The TAC75 HE (model K0028) ships with two different controllers. They look identical and type the
same, but speak unrelated configuration protocols:

| Variant | USB ID | Firmware / chip | Vendor configurator | Magnetar |
|---|---|---|---|---|
| Newer units | `38ee:0016` | BY Tech | "TAC75 HE Driver (Web)", `demo.hubx.pro`, WebHID | supported (`akko-protocol.md`) |
| Older units | `3151:502d` | RongYuan (RY5088 family, as used by MonsGeek/Akko "Akko Cloud" boards) | Akko Cloud Driver v4 (Windows/macOS), `web.akkogear.com` | **not supported** |

Akko's download centre (akkogear.eu, "TAC75 HE Driver(Web)" entry) gives the rule: serial number's
last five digits ≤ 32000 → V4 (Akko Cloud) driver; > 32000 → the web driver. The serial is on the
label under the board; the USB descriptor carries none (`iSerial 0`).

Status labels as in `akko-protocol.md`. Nothing below has been sent to the board.

## Identification (DECODED, read from sysfs on a white unit, 2026-11-30)

- USB `3151:502d`, product string "Akko Keyboard", manufacturer string empty, no serial,
  `bcdDevice 0502` (firmware 5.02), USB 2.0 high speed (480 Mb/s).
- `3151:502d` is **shared by several other brands' boards** using the same RongYuan platform
  (Attack Shark X68HE, MechLands M75, AJAZZ AK680MAX, MonsGeek X65HE, per their public projects).
  The USB ID alone doesn't prove it's a TAC75 HE: a device-ID read (once captured) must confirm.
- `3151:502a` is reported as the RongYuan bootloader (firmware update mode). Never match it.

| Interface | hidraw (this laptop) | Report descriptor | Reports |
|---|---|---|---|
| 0 | `hidraw0` | boot keyboard (`05 01 09 06 …`) | 8-byte boot report, 5 LED output bits |
| 1 | `hidraw1` | consumer (ID 03, u16), system control (ID 02, u16), NKRO bitmap (ID 01, 120 bits), mouse (ID 06), vendor `0xFFFF` usage 1 (ID 05, 31 bytes input) | input only |
| 2 | `hidraw2` | `06 ff ff 09 02 a1 01 09 02 15 80 25 7f 95 40 75 08 b1 02 c0` | **one 64-byte feature report, no report ID**, no input or output report |

Consequences for our code (independent of the command set):
- Configuration goes through `HIDIOCSFEATURE` / `HIDIOCGFEATURE` ioctls on interface 2, not
  `write()`/`read()` like the BY Tech board. Our `Transport` needs a feature-report mode.
- Interface 1's vendor report ID 05 is the likely channel for unsolicited board events (the
  equivalent of our `report_listener`). GUESS until captured.
- Consumer reports use ID **03** here, not 04 (`kConsumerReportId`).

## Command set: unknown to us

We have not captured this board talking to its vendor software, so no command, frame layout or
checksum is known **to this project**.

Public third-party work exists:
- `echtzeit-solutions/monsgeek-akko-linux` (GPL-3.0, Rust): Linux driver for the RY5088 family; one
  of its issues shows a TAC75 HE at `3151:502D`, firmware v502, device ID 2782, working with it.
- `YaBulochka/akko-tac75-he-openrgb`: OpenRGB plugin for the same board (needs a patched firmware).

Both state their protocol was reverse engineered from the vendor's Windows driver and firmware.
**monsgeek-akko-linux's `docs/PROTOCOL.md` is our reference for this board** (credited in the
README, `CLAUDE.md` "Sources rules"). We write our own code from it. Facts taken from it are labelled
**DOCUMENTED** until our code has used them on the board (then KNOWN). Their docs often describe
firmware v407 or other boards; ours is v502, so read first and test every write against a fake
device before its first real send (Ilan says yes first).

### How far it is from the BY Tech protocol (from their public docs, unverified)

Read 2026-11-30 to judge the size of the job. All DOCUMENTED.

| | BY Tech `38ee:0016` (ours, KNOWN) | RongYuan `3151:502d` (their docs) |
|---|---|---|
| Transport | output + input reports, report ID 9 | feature reports, report ID 0 |
| Frame header | `cmd, sub, arg, pkt_count, pkt_index, len` | command byte + a few parameter bytes, no sub-command byte for most commands |
| Checksum | byte 62, over report ID + frame | early in the frame, over the header only (two variants) |
| Read | `cmd \| 0x80` | `cmd \| 0x80` too (the only shared trait) |
| Command numbers, key IDs, value units | ours | all different |

Verdict: not a small difference. It is a second protocol backend, about the size of `core/`
again; only the concepts (profiles, lighting effects, keymap, per-key travel) carry over.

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
