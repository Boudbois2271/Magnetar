// SPDX-License-Identifier: GPL-3.0-or-later
// Profile backup files: one profile (akko::ProfileData) as JSON. Format in docs/profile-file.md.
#pragma once

#include "profile.h"

#include <QByteArray>
#include <QString>

#include <optional>

constexpr int kProfileFileVersion = 1;
inline constexpr char kProfileFileFormat[] = "magnetar-profile";
inline constexpr char kProfileFileDevice[] = "38ee:0016";

// `profile` (0-based) and `firmware` are recorded for the reader only; a file restores to any
// profile.
QByteArray profileFileJson(const akko::ProfileData &data, int profile, std::uint16_t firmware);

struct ProfileFileRead {
    std::optional<akko::ProfileData> data;
    // Why the file is refused when data is empty: "notProfile" (not JSON, or not a Magnetar
    // profile file), "otherDevice", "newerVersion" or "badValue" (detail says which, in English).
    QString refusal;
    QString detail;
};
ProfileFileRead parseProfileFile(const QByteArray &bytes);
