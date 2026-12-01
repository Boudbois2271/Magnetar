// SPDX-License-Identifier: GPL-3.0-or-later
// The configuration protocol of the older TAC75 HE (RongYuan RY5088, USB 3151:502d), as pure
// encoders and decoders: no I/O. Facts come from echtzeit-solutions/monsgeek-akko-linux
// (GPL-3.0, docs/PROTOCOL.md and its Rust code; credited in the README) and from our own
// read-only dump of a white board (firmware 5.02, device ID 2782). Tables and status labels:
// akko-protocol-3151.md. Nothing here has been sent to a board by our code yet.
//
// Transport: one 64-byte feature report on interface 2, report ID 0. A frame here is those
// 64 bytes, starting with the command byte; the transport puts the report ID in front.
// Requests are written with HIDIOCSFEATURE and the answer is read with HIDIOCGFEATURE.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace akko::ry {

constexpr std::uint16_t kVendorId = 0x3151, kProductId = 0x502d;
constexpr std::uint16_t kBootloaderProductId = 0x502a;  // never match it
constexpr std::uint32_t kDeviceIdTac75He = 2782;        // 8f answer of our white board

constexpr std::size_t kFrameLen = 64;
using Frame = std::array<std::uint8_t, kFrameLen>;

// Bit7: frame[7] = 0xff - (sum of frame[0..6] & 0xff). Bit8 (lighting): frame[8] over frame[0..7].
enum class Checksum { Bit7, Bit8, None };

namespace cmd {
constexpr std::uint8_t kReset = 0x01;  // factory reset: documented, never sent by Magnetar
constexpr std::uint8_t kSetPollingRate = 0x03, kGetPollingRate = 0x83;
constexpr std::uint8_t kSetProfile = 0x04, kGetProfile = 0x84;
constexpr std::uint8_t kGetLedOnOff = 0x85;
constexpr std::uint8_t kSetDebounce = 0x06, kGetDebounce = 0x86;
constexpr std::uint8_t kSetLed = 0x07, kGetLed = 0x87;
constexpr std::uint8_t kSetSideLed = 0x08, kGetSideLed = 0x88;
constexpr std::uint8_t kSetKbOptions = 0x09, kGetKbOptions = 0x89;
constexpr std::uint8_t kSetKey = 0x0a, kGetKeymatrix = 0x8a;
constexpr std::uint8_t kSetMacro = 0x0b, kGetMacro = 0x8b;
constexpr std::uint8_t kSetUserpic = 0x0c, kGetUserpic = 0x8c;
constexpr std::uint8_t kMusic = 0x0d;
constexpr std::uint8_t kGetRevision = 0x80;
constexpr std::uint8_t kGetDeviceInfo = 0x8f;
constexpr std::uint8_t kSetFn = 0x10, kGetFn = 0x90;
constexpr std::uint8_t kSetSleep = 0x11, kGetSleep = 0x91;
constexpr std::uint8_t kSetAutoOs = 0x17, kGetAutoOs = 0x97;
constexpr std::uint8_t kDepthReport = 0x1b;
constexpr std::uint8_t kCalibrateMin = 0x1c, kCalibrateMax = 0x1e;
constexpr std::uint8_t kSetMagnetism = 0x65, kGetMagnetism = 0xe5;
constexpr std::uint8_t kGetFeatures = 0xe6;
constexpr std::uint8_t kGetCalibration = 0xfe;
}  // namespace cmd

// ---- Frames and answers ----

std::uint8_t checksum(std::span<const std::uint8_t> frame, Checksum kind);

// A request: cmd, then params from frame[1] on (the checksum slot is overwritten), then the
// checksum. Params longer than the frame are cut.
Frame frame(std::uint8_t command, std::span<const std::uint8_t> params = {}, Checksum kind = Checksum::Bit7);

// A request with a header (frame[1..6]) and data from frame[8] on, the layout of every write
// that carries more than six bytes (keymatrix, macros, magnetism, per-key colours, sleep).
Frame frameWithData(std::uint8_t command, std::span<const std::uint8_t> header,
                    std::span<const std::uint8_t> data);

// The board answers a GET in the buffer it was sent: an answering command keeps frame[0] (the
// echo) and overwrites the fields it fills, a paged read (keymatrix, Fn, macro, per-key colour,
// magnetism) overwrites the whole frame with raw data (no echo). So:
// - echoes(): the answer starts with the command (needed by every echoing decoder below);
// - unchanged(): the answer is byte for byte the request. Either the command isn't handled,
//   or every field it fills is 0; the two can't be told apart (akko-protocol-3151.md).
bool echoes(std::span<const std::uint8_t> answer, std::uint8_t command);
bool unchanged(std::span<const std::uint8_t> request, std::span<const std::uint8_t> answer);

// ---- Device info (8f) ----

struct DeviceInfo {
    std::uint32_t deviceId = 0;  // 2782 = TAC75 HE
    std::uint16_t firmware = 0;  // 0x0502 = "v502"
    bool operator==(const DeviceInfo &) const = default;
};
std::optional<DeviceInfo> parseDeviceInfo(std::span<const std::uint8_t> answer);

// Travel and depth values are in units of 1/unitsPerMm(firmware) mm: 200 (0.005 mm, firmware
// 0x0500 and later, so ours), 100 from 0x0300, 10 before.
int unitsPerMm(std::uint16_t firmware);

// ---- Profiles (04 / 84), 0-3 ----

constexpr int kProfileCount = 4;
Frame setProfile(int profile);  // throws Error outside 0-3
std::optional<int> parseProfile(std::span<const std::uint8_t> answer);

// ---- Lighting (07 / 87, side LEDs 08 / 88) ----

// Speed and brightness 0-4. On the wire the main LEDs' speed is inverted (0 = fastest); speed
// here is 0 = slowest. The option byte: high nibble = direction (or the user picture slot, or
// the music style), low nibble = colour mode (raw: see kColourMode*).
struct Led {
    std::uint8_t mode = 1;
    std::uint8_t speed = 2;
    std::uint8_t brightness = 4;
    std::uint8_t direction = 0;
    std::uint8_t colourMode = 7;
    std::array<std::uint8_t, 3> rgb{0xff, 0xff, 0xff};
    bool operator==(const Led &) const = default;
};
constexpr int kMaxSpeed = 4, kMaxBrightness = 4;
// Colour mode: 7 and 8 mean "one colour" and "rainbow", but the docs (8 = rainbow) and the
// project's code (7 = rainbow) disagree; our board reads 07 in Steady white. Unresolved.
constexpr std::uint8_t kColourMode7 = 7, kColourMode8 = 8;
constexpr std::uint8_t kColourModeSolidMusic = 4;  // music modes: bars in the RGB colour

Frame setLed(const Led &led);  // Bit8; values clamped
std::optional<Led> parseLed(std::span<const std::uint8_t> answer);
// Side LEDs: same layout, speed not inverted. Whether this board has any is unknown.
Frame setSideLed(const Led &led);
std::optional<Led> parseSideLed(std::span<const std::uint8_t> answer);

struct Effect {
    std::uint8_t mode;
    const char *name;
};
std::span<const Effect> effects();  // modes 0-25, 0 = Off
constexpr std::uint8_t kModeOff = 0, kModeUserPicture = 13, kModeMusicPatterns = 20,
                       kModeMusicBars = 22;

// The on-board music visualiser: select a music mode with this, then stream musicBands() at
// ~50 Hz. Style 0 vertical bars, 1 bars from the centre, 2 bars from the left; speed is unused.
// colour = nullopt: the board's rainbow.
Frame setMusicMode(std::uint8_t mode, int style, int brightness,
                   std::optional<std::array<std::uint8_t, 3>> colour = std::nullopt);
constexpr std::size_t kMusicBands = 16;
constexpr std::uint8_t kMaxBand = 6;
Frame musicBands(std::span<const std::uint8_t, kMusicBands> bands);  // USB layout, clamped 0-6

// ---- Per-key colours, user pictures (0c / 8c) ----

// Colours are kept per matrix position (column-major, index = column * 6 + row), 3 bytes each.
constexpr int kMatrixSize = 126;
constexpr std::size_t kUserpicBytes = kMatrixSize * 3;  // 378
constexpr int kUserpicSlots = 5;
constexpr std::size_t kUserpicPage = 56;
std::vector<Frame> setUserpic(int slot, std::span<const std::uint8_t> rgb);  // 7 frames
constexpr int kUserpicBlocks = 6;  // 64 bytes each
Frame getUserpic(int slot, int block);
// Concatenated answers to getUserpic(slot, 0..5) → kUserpicBytes.
std::vector<std::uint8_t> joinUserpic(std::span<const Frame> answers);

// ---- Keymatrix (0a / 8a) and Fn table (10 / 90) ----

// A key's action: [type, b1, b2, b3] (rongyuan_map.h converts to Magnetar's Action).
using Config = std::array<std::uint8_t, 4>;
// Keymatrix layers: 0 = the key's normal output (all-zero = silent), 1 = the alternate layer
// (all-zero = falls through to layer 0), 2-3 are only read by DKS keys. The Fn table is a
// separate store, one per OS (0 Windows, 1 Mac); all-zero = falls through.
constexpr int kKeymatrixLayers = 4;
constexpr int kFnSystems = 2;
constexpr int kKeysPerPage = 16;
constexpr int kKeymatrixPages = 8;

// One key, one layer. commit = save to flash: set it on the last write of a batch only.
Frame setKey(int profile, int index, int layer, const Config &config, bool commit);
Frame getKeymatrix(int profile, int layer, int page);
Frame setFnKey(int system, int profile, int index, const Config &config);
Frame getFn(int system, int profile, int page);
// The 16 configs of one page answer.
std::array<Config, kKeysPerPage> parseConfigs(std::span<const std::uint8_t> answer);

// ---- Macros (0b / 8b) ----

// A macro: how often it plays (used by keys bound with kind 0) and its key events. Only key
// events are documented: no mouse steps.
struct MacroEvent {
    std::uint8_t usage = 0;
    bool press = true;
    std::uint16_t delayMs = 0;  // after the event
    bool operator==(const MacroEvent &) const = default;
};
struct RyMacro {
    std::uint16_t repeat = 1;
    std::vector<MacroEvent> events;
    bool operator==(const RyMacro &) const = default;
};
constexpr int kMacroSlots = 16;            // 0-15: the firmware's flash path breaks above
constexpr std::size_t kMacroBytes = 256;   // one flash slot per macro
constexpr std::size_t kMacroPage = 56;
// [repeat lo, hi] then per event [usage, 80|delay] for 1-127 ms or [usage, 80, lo, hi], then an
// end marker; throws Error past kMacroBytes or for usage 0.
std::vector<std::uint8_t> encodeMacro(const RyMacro &m);
// Stops at the end marker; an erased slot (all ff) or an empty one decodes to no events.
RyMacro decodeMacro(std::span<const std::uint8_t> bytes);
std::vector<Frame> setMacro(int slot, const RyMacro &m);  // throws Error for a slot outside 0-15
// The four reads that return slot's 256 bytes. The firmware's GET_MACRO steps 512 bytes per
// index (documented bug), so slot n is index n/2, pages (n%2)*4 .. +3.
std::array<Frame, 4> getMacro(int slot);

// ---- Magnetism: per-key travel and advanced modes (65 / e5) ----

namespace mag {
constexpr std::uint8_t kPress = 0x00;         // actuation point, u16
constexpr std::uint8_t kLift = 0x01;          // release point, u16
constexpr std::uint8_t kRtPress = 0x02;       // Rapid Trigger press distance, u16
constexpr std::uint8_t kRtLift = 0x03;        // Rapid Trigger release distance, u16
constexpr std::uint8_t kDksTravel = 0x04;     // DKS trigger point, u16
constexpr std::uint8_t kModTapTime = 0x05;    // u8, 10 ms steps
constexpr std::uint8_t kBottomDead = 0x06;    // u16
constexpr std::uint8_t kKeyMode = 0x07;       // u8: KeyMode | kRapidTrigger
constexpr std::uint8_t kDksRowsSet = 0x08;    // write: 4 row bytes for one key
constexpr std::uint8_t kSnapTap = 0x09;       // u8: partner index, kSnapTapNone
constexpr std::uint8_t kDksRowsGet = 0x0a;    // read: 8 pages, row r of key k at r*128 + k
constexpr std::uint8_t kTopDead = 0xfb;       // u16
constexpr std::uint8_t kSwitchType = 0xfc;    // u16
constexpr std::uint8_t kCalibration = 0xfe;   // u16, read during calibration
}  // namespace mag

enum class KeyMode : std::uint8_t { Normal = 0, Dks = 2, ModTap = 3, ToggleHold = 4, ToggleDots = 5, SnapTap = 7 };
constexpr std::uint8_t kRapidTrigger = 0x80;  // ORed onto any mode
constexpr std::uint8_t kSnapTapNone = 0xff;
constexpr int kModTapStepMs = 10;

// Bytes per key of a sub-command's table: 2 (u16 LE) or 1.
int magnetismValueSize(std::uint8_t sub);
// Pages a full read of the table takes (64 bytes each, kMatrixSize keys).
int magnetismPages(std::uint8_t sub);
Frame getMagnetism(std::uint8_t sub, int page);
// One key's value (the vendor's per-key write). commit on the last write of a batch.
Frame setMagnetismKey(std::uint8_t sub, int index, std::span<const std::uint8_t> value, bool commit);
// A whole table (value bytes for every key), in 56-byte pages; the last page commits.
std::vector<Frame> setMagnetismTable(std::uint8_t sub, std::span<const std::uint8_t> table);
// Answers to getMagnetism(sub, 0..) concatenated, cut to kMatrixSize values.
std::vector<std::uint16_t> parseU16Table(std::span<const Frame> answers);
std::vector<std::uint8_t> parseU8Table(std::span<const Frame> answers);
// The four DKS row bytes of a key from the 8 kDksRowsGet pages.
std::array<std::uint8_t, 4> dksRows(std::span<const Frame> answers, int index);

// One DKS row byte: an action at each of the 4 phases (press to the trigger point, press to the
// actuation point, lift from the actuation point, lift past the trigger point), 2 bits each.
enum class DksAction : std::uint8_t { None = 0, Once = 1, UntilNext = 2, Across = 3 };
std::uint8_t dksRowByte(const std::array<DksAction, 4> &phases);
std::array<DksAction, 4> dksPhases(std::uint8_t row);

// ---- Calibration (1c / 1e, progress through e5 fe) ----

// Rest position (keys up): start, wait ~2 s, stop. Bottom: start, the user presses every key
// fully, stop. While the bottom phase runs, getMagnetism(mag::kCalibration, page) reads a u16 per
// key; kCalibrated or more = that key has been pressed to the bottom.
Frame calibrateRest(bool start);
Frame calibrateBottom(bool start);
constexpr std::uint16_t kCalibrated = 300;

// ---- Keyboard options (09 / 89), whole set: read, change, write back ----

constexpr int kMaxRtStability = 5;
constexpr int kRtStabilityStepMs = 25;

struct KbOptions {
    std::uint8_t os = 0;  // 0 Windows, 1 macOS, 2 iOS, 3 Android (over USB the board re-derives it)
    std::uint8_t fnLayer = 0;      // 0 or 1: which keymatrix layer types (the "alternate layer")
    bool antiMistouch = false;
    std::uint8_t rtStability = 0;  // 0-kMaxRtStability, kRtStabilityStepMs per step
    bool wasdSwap = false;
    bool operator==(const KbOptions &) const = default;
};
Frame setKbOptions(const KbOptions &o);
std::optional<KbOptions> parseKbOptions(std::span<const std::uint8_t> answer);

// ---- Polling rate (03 / 83), debounce (06 / 86), sleep (11 / 91) ----

std::span<const int> pollingRates();       // Hz, codes 0-6: 8000 4000 2000 1000 500 250 125
Frame setPollingRate(int hz);              // throws Error for another value
std::optional<int> parsePollingRate(std::span<const std::uint8_t> answer);  // Hz

constexpr int kMaxDebounceMs = 50;
Frame setDebounce(int ms);  // throws Error outside 0-50
std::optional<int> parseDebounce(std::span<const std::uint8_t> answer);

// Seconds, 0 = never. Wireless modes only: a wired board keeps them but doesn't use them.
struct SleepTimes {
    std::uint16_t idleBt = 0, idle24g = 0, deepBt = 0, deep24g = 0;
    bool operator==(const SleepTimes &) const = default;
};
Frame setSleep(const SleepTimes &s);
std::optional<SleepTimes> parseSleep(std::span<const std::uint8_t> answer);

// ---- Unsolicited reports on interface 1 ----

// Report ID 05 (31 bytes): changes made on the board.
struct Event {
    enum class Kind {
        Wake, Profile, WinLock, WasdSwap, FnLayer, LightsToggle, Effect, Speed, Brightness, Colour,
        SideEffect, SideSpeed, SideBrightness, SideColour, Reset, Saving, Sleep, Depth, Other
    };
    Kind kind = Kind::Other;
    std::uint8_t value = 0;   // the new value; Saving: 1 started, 0 done
    std::uint16_t depth = 0;  // Depth: raw travel, value = matrix index
    bool operator==(const Event &) const = default;
};
constexpr std::uint8_t kEventReportId = 0x05;
std::optional<Event> parseEvent(std::span<const std::uint8_t> report);  // report ID first
// Report ID 03: a consumer usage (u16 LE), 0 = released.
constexpr std::uint8_t kConsumerReportId = 0x03;
std::optional<std::uint16_t> parseConsumer(std::span<const std::uint8_t> report);

}  // namespace akko::ry
