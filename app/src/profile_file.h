// SPDX-License-Identifier: GPL-3.0-or-later
// Profile backup files: one profile (akko::ProfileData) as JSON. Format in docs/profile-file.md.
#pragma once

#include "models.h"
#include "profile.h"

#include <QByteArray>
#include <QString>

#include <optional>

constexpr int kProfileFileVersion = 1;
inline constexpr char kProfileFileFormat[] = "magnetar-profile";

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
