// SPDX-License-Identifier: GPL-3.0-or-later
// A whole profile as the board stores it, read in one go and written back in a fixed order:
// the base of profile backup and restore. What is per profile is in akko-protocol.md (Profile &
// device, "Per profile or global"); the polling rate (likely global) and the two Base Functions
// whose scope is unknown are left out.
#pragma once

#include "board.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akko {

struct Model;

struct ProfileData {
    std::optional<std::string> name;  // nullopt = the stock name (all ff): never written
    Lighting lighting;                // 84 01: the active effect, its colour, brightness, speed
    bool winKeyLock = false;          // 84 15, per profile
    std::array<std::vector<std::pair<std::uint16_t, Action>>, kLayerCount> keymap;  // 83 LL, 83 keys each
    std::vector<KeyTravel> travel;      // 93/96/99, 83 keys
    std::vector<KeyColor> colors;       // 86 00, 83 keys
    std::vector<AdvancedKey> advanced;  // 92 00, one record per advanced key (a SOCD pair once)
    std::vector<Macro> macros;          // 85 00, in blob order

    bool operator==(const ProfileData &) const = default;
};

// Reads everything above that the board's model has from the active profile; `profile`
// (0-based) only picks the name to read. Parts the model lacks stay empty.
ProfileData readProfile(Board &kb, int profile);

// One write of a restore, in the order applyRestore() sends them.
struct RestoreStep {
    enum class Kind {
        Name,          // 1a PP
        Macros,        // 05 00, the whole blob (before the keymap, so bound keys find their macro)
        Key,           // 03 LL, one key
        ClearAdvanced, // 12 00 type 00 on keys whose advanced key the file doesn't have
        Advanced,      // 12 00 (type 00 clear of their keys first, as the vendor app does)
        Travel,        // 13 / 19 / 16 00, the keys that differ, one part
        Colors,        // 06 00, the keys that differ
        WinKeyLock,    // 04 15
        Effect,        // 04 02, when the effect differs (it loads that effect's own colour and speed)
        Lighting,      // 04 01, the whole block, once the effect is right; read back
    };
    Kind kind = Kind::Name;
    int layer = 0;                         // Key
    std::uint16_t key = 0;                 // Key
    Action action{};                       // Key
    TravelPart part = TravelPart::Actuation;  // Travel
    std::vector<KeyTravel> travel{};       // Travel
    std::vector<KeyColor> colors{};        // Colors
    std::vector<AdvancedKey> advanced{};   // Advanced
    std::vector<std::uint16_t> keys{};     // ClearAdvanced
};

// The writes that turn `now` (read from the board) into `want`, only where they differ. Throws
// Error, before anything is sent, if `want` doesn't describe this keyboard (a key missing or
// unknown, a key twice) or holds a value the board can't take or Magnetar doesn't send: ranges
// as the editors use them, keymap actions in a form captured from the vendor app (or the key's
// factory action), advanced keys and macros as advancedProblem() / macrosProblem() check them.
// Values equal to what the board holds are not checked: they aren't written.
// Ranges, layers and parts come from `model` (the board's); without one, the TAC75 HE v2's.
std::vector<RestoreStep> planRestore(const ProfileData &want, const ProfileData &now, const Model &model);
std::vector<RestoreStep> planRestore(const ProfileData &want, const ProfileData &now);

// Sends the steps planned for `want` in order to the active profile; `profile` (0-based) is where
// the name goes. Each write is read back by the Board call that makes it and throws Error if the board
// didn't keep it, so a failure leaves the profile partly restored.
void applyRestore(Board &kb, int profile, const ProfileData &want, const std::vector<RestoreStep> &steps);

// True when the keymap action is a form seen written by the vendor app (akko-protocol.md,
// Units): not system (07), profile (09), select-effect (08 09) or unknown forms.
bool capturedActionForm(const Action &a);

}  // namespace akko
