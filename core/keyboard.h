// SPDX-License-Identifier: GPL-3.0-or-later
// The whole keyboard: every profile (profile.h) and the global settings, read in one go and
// written back in a fixed order. The base of whole-keyboard backups, of the last known state the
// app keeps, and of offline editing (memory_board.h).
#pragma once

#include "profile.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace akko {

struct Model;

struct KeyboardData {
    std::vector<ProfileData> profiles;  // index = profile (0-based)
    // The Base Functions settings (read once: most likely global). winKeyLock is per profile: it
    // is in each ProfileData, never here.
    BaseFunctions base;
    // Settings `base` doesn't hold (a file written before Magnetar knew them): never compared or
    // written, so they stay as the board has them. A value set (MemoryBoard) leaves this list.
    std::vector<BaseSetting> unknownSettings;
    int active = 0;  // the active profile when it was read; not part of the configuration

    bool operator==(const KeyboardData &) const = default;
};

// The same configuration on both: every profile, and the global settings the model has (one
// unknown on either side counts as the same). The
// active profile doesn't count, advanced keys may come in any order, macros as the board keeps them.
bool sameKeyboard(const KeyboardData &a, const KeyboardData &b, const Model &model);
// The same, leaving the lighting out (effect, colour, brightness, speed, per-key colours): what
// decides whether the app asks on plug-in, since the lighting always follows the board.
bool sameKeyboardExceptLighting(const KeyboardData &a, const KeyboardData &b, const Model &model);
// `want` with `from`'s lighting and per-key colours, profile by profile (a profile `from` lacks
// keeps its own).
KeyboardData withLightingOf(KeyboardData want, const KeyboardData &from);

// Reads every profile: the active one, then each other one made active in turn
// (Board::setProfile), then the profile that was active is made active again.
KeyboardData readKeyboard(Board &kb);

// The writes that turn `now` into `want`: per profile as planRestore() plans them, then the global
// settings that differ (the polling rate last: the keyboard restarts after it), unknown ones left out. Throws Error, before
// anything is sent, if a profile is refused or the profile counts differ.
struct KeyboardPlan {
    std::vector<std::vector<RestoreStep>> profiles;  // index = profile
    std::vector<std::pair<BaseSetting, int>> settings;

    std::size_t size() const;  // writes in all
    bool empty() const { return size() == 0; }
};
KeyboardPlan planKeyboard(const KeyboardData &want, const KeyboardData &now, const Model &model);

// Sends the plan: each profile with changes is made active and restored, then `active` is made
// active again, then the settings are written. True when the polling rate was written: the
// keyboard is restarting, and nothing more may be sent in this session.
bool applyKeyboard(Board &kb, const KeyboardData &want, const KeyboardPlan &plan, int active);

}  // namespace akko
