// SPDX-License-Identifier: GPL-3.0-or-later
// Backup files as JSON: one profile (akko::ProfileData), or the whole keyboard
// (akko::KeyboardData: every profile and the global settings). Formats in docs/profile-file.md.
#pragma once

#include "keyboard.h"
#include "models.h"
#include "profile.h"

#include <QByteArray>
#include <QString>

#include <optional>

constexpr int kProfileFileVersion = 1;
inline constexpr char kProfileFileFormat[] = "magnetar-profile";
inline constexpr char kKeyboardFileFormat[] = "magnetar-keyboard";

// The file's "device": the model's USB ID ("38ee:0016"), what a restore checks. Its "model" (the
// model id) is for the reader; files from before it are the TAC75 HE v2's.
QString profileFileDevice(const akko::Model &model);

// `profile` (0-based) and `firmware` are recorded for the reader only; a file restores to any
// profile. The keymap holds the model's layers.
QByteArray profileFileJson(const akko::ProfileData &data, int profile, std::uint16_t firmware,
                           const akko::Model &model);

struct ProfileFileRead {
    std::optional<akko::ProfileData> data;
    // Why the file is refused when data is empty: "notProfile" (not JSON, or not a Magnetar
    // profile file), "otherDevice", "newerVersion" or "badValue" (detail says which, in English).
    QString refusal;
    QString detail;
};
// Reads a file for `model`'s keyboard: a file from another one is refused ("otherDevice").
ProfileFileRead parseProfileFile(const QByteArray &bytes, const akko::Model &model);

// The whole keyboard: `active` and `firmware` are recorded for the reader; the global settings as
// the model has them (the polling rate in Hz).
QByteArray keyboardFileJson(const akko::KeyboardData &data, std::uint16_t firmware, const akko::Model &model);

struct KeyboardFileRead {
    std::optional<akko::KeyboardData> data;
    QString refusal;  // as ProfileFileRead's
    QString detail;
};
KeyboardFileRead parseKeyboardFile(const QByteArray &bytes, const akko::Model &model);
