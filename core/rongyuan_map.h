// SPDX-License-Identifier: GPL-3.0-or-later
// The older TAC75 HE (RongYuan, 3151:502d) in Magnetar's terms: which matrix position is which
// Magnetar key, and conversions between the board's key configs, macros and travel tables and
// Magnetar's Action, Macro, KeyTravel and AdvancedKey. Pure functions, no I/O. What converts and
// what doesn't, with status labels: akko-protocol-3151.md, "v1 vs v2".
#pragma once

#include "advanced.h"
#include "keymap.h"
#include "macro.h"
#include "rongyuan_protocol.h"
#include "travel.h"

#include <cstdint>
#include <optional>
#include <span>

namespace akko::ry {

// ---- Key positions ----

// A key of the board: its matrix index (column-major, 6 rows), its Magnetar key ID, the HID
// usage its layer 0 sends out of the box (read on our board), and a short English name.
struct KeyPosition {
    std::uint8_t index;
    std::uint16_t id;
    std::uint8_t usage;
    const char *name;
};
std::span<const KeyPosition> keyPositions();  // the 83 keys, by matrix index
std::optional<std::uint16_t> keyIdAt(int index);
std::optional<int> matrixIndex(std::uint16_t id);
// Matrix positions the firmware knows but the ANSI board doesn't have (ISO \ and #).
constexpr int kIsoBackslashIndex = 10, kIsoHashIndex = 75;

// ---- Key configs ↔ Magnetar actions ----

// Config type bytes.
namespace config {
constexpr std::uint8_t kKey = 0x00;       // [00 u1 u2 u3]: up to three usages, modifiers are e0-e7
constexpr std::uint8_t kMouse = 0x01;     // [01 00 bb 00]
constexpr std::uint8_t kConsumer = 0x03;  // [03 00 lo hi]
constexpr std::uint8_t kProfile = 0x08;   // [08 00 aa nn]: aa 1 next, 2 previous, 3 cycle, 4 = profile nn
constexpr std::uint8_t kMacro = 0x09;     // [09 kk nn 00]: kk 0 repeat count, 1 toggle, 2 while held
constexpr std::uint8_t kFunction = 0x0a;  // [0a ff ..]: 01 = Fn, others board functions
constexpr std::uint8_t kLighting = 0x0d;  // [0d tt ..]
constexpr std::uint8_t kConnection = 0x0e;
constexpr std::uint8_t kGamepad = 0x15;
}  // namespace config

// nullopt when Magnetar has no equivalent (a backend keeps such a config as it is). macros, when
// given, supplies the repeat count of a macro bound "repeat count" (kind 0), which the board keeps
// in the macro rather than in the key. An all-zero config is kUnbound: silent on keymatrix layer 0,
// but "falls through" on the alternate layer and the Fn table.
std::optional<Action> toAction(const Config &c, std::span<const RyMacro> macros = {});
// nullopt when the board has no equivalent. A macro bound "Times n" becomes kind 0: n must go in
// the macro's repeat count (RyMacro::repeat), which every key bound to it shares.
std::optional<Config> toConfig(const Action &a);

// ---- Macros ----

// The board keeps no names (Macro::name is left empty) and only key steps.
Macro toMacro(const RyMacro &m);
std::optional<RyMacro> toRyMacro(const Macro &m, std::uint16_t repeat);  // nullopt: a mouse step

// ---- Travel ----

// Travel values in Magnetar's unit (0.005 mm) from the board's, and back; the same on firmware
// 0x0500 and later (unitsPerMm 200).
std::uint16_t toMagnetarUnits(std::uint16_t raw, int unitsPerMm);
std::uint16_t toBoardUnits(std::uint16_t units, int unitsPerMm);

// One key's magnetism values, as read from the per-sub-command tables.
struct KeyMagnetism {
    std::uint16_t press = 0, lift = 0;      // mag::kPress, mag::kLift
    std::uint16_t rtPress = 0, rtLift = 0;  // mag::kRtPress, mag::kRtLift
    std::uint16_t topDead = 0, bottomDead = 0;
    std::uint8_t mode = 0;                  // mag::kKeyMode
    bool operator==(const KeyMagnetism &) const = default;
};
// Values in board units (convert first on older firmware).
KeyTravel toTravel(std::uint16_t id, const KeyMagnetism &m);
// The values to write for t, starting from what the key holds now. The release point follows the
// actuation point when it did before (the factory state); a release point set apart is kept. Dead
// zones turned off are written as 0 (the board has no switch for them).
KeyMagnetism fromTravel(const KeyTravel &t, const KeyMagnetism &current);

// ---- Advanced keys ----

// A DKS key on the board: its trigger point (mag::kDksTravel), its actuation point (mag::kPress,
// which DKS uses for the deep phases), its four row bytes (mag::kDksRowsSet / kDksRowsGet) and the
// four configs of keymatrix layers 0-3.
struct RyDks {
    std::uint16_t trigger = 0, actuation = 0;
    std::array<std::uint8_t, 4> rows{};
    std::array<Config, 4> configs{};
    bool operator==(const RyDks &) const = default;
};
// nullopt when a row or a config has no Magnetar equivalent.
std::optional<AdvancedKey> toAdvanced(std::uint16_t id, const RyDks &d);
// nullopt unless a is a DKS key the board can hold: depths 3 = 0 and 2 = 1 (two depths only),
// every row a pattern of the board's phase actions, every action convertible.
std::optional<RyDks> toRyDks(const AdvancedKey &a);

// A Snap Tap pair (mag::kSnapTap partners) as Magnetar SOCD, "last input wins" (GUESS: the board
// has no SOCD mode setting).
AdvancedKey snapTapAsSocd(std::uint16_t id, std::uint16_t partnerId);

}  // namespace akko::ry
