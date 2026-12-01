// SPDX-License-Identifier: GPL-3.0-or-later
#include "board.h"

#include "frame.h"
#include "models.h"

#include <cstdio>

namespace akko {

std::string profileNameProblem(std::string_view name, std::size_t maxLength)
{
    if (name.empty())
        return "a profile name can't be empty";
    if (name.size() > maxLength)
        return "a profile name holds at most " + std::to_string(maxLength) + " characters";
    for (unsigned char c : name)
        if (c < 0x20 || c > 0x7E)
            return "a profile name holds plain ASCII characters only";
    return {};
}

std::string formatFirmware(std::uint16_t version)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "v%x.%02x", version >> 8, version & 0xFF);
    return buf;
}

int baseValue(const BaseFunctions &b, BaseSetting s)
{
    switch (s) {
    case BaseSetting::WinKeyLock: return b.winKeyLock;
    case BaseSetting::PollingRate: return b.pollingRate;
    case BaseSetting::ComboOptimization: return b.comboOptimization;
    case BaseSetting::AdaptiveCalibration: return b.adaptiveCalibration;
    case BaseSetting::Debounce: return b.debounce;
    case BaseSetting::WasdSwap: return b.wasdSwap;
    case BaseSetting::AntiMistouch: return b.antiMistouch;
    case BaseSetting::RtStability: return b.rtStability;
    case BaseSetting::IdleSleepBt: return b.idleSleepBt;
    case BaseSetting::IdleSleep24g: return b.idleSleep24g;
    case BaseSetting::DeepSleepBt: return b.deepSleepBt;
    case BaseSetting::DeepSleep24g: return b.deepSleep24g;
    }
    throw Error("unknown base setting");
}

void setBaseValue(BaseFunctions &b, BaseSetting s, int value)
{
    switch (s) {
    case BaseSetting::WinKeyLock: b.winKeyLock = value != 0; return;
    case BaseSetting::PollingRate: b.pollingRate = static_cast<std::uint8_t>(value); return;
    case BaseSetting::ComboOptimization: b.comboOptimization = value != 0; return;
    case BaseSetting::AdaptiveCalibration: b.adaptiveCalibration = value != 0; return;
    case BaseSetting::Debounce: b.debounce = value; return;
    case BaseSetting::WasdSwap: b.wasdSwap = value != 0; return;
    case BaseSetting::AntiMistouch: b.antiMistouch = value != 0; return;
    case BaseSetting::RtStability: b.rtStability = value; return;
    case BaseSetting::IdleSleepBt: b.idleSleepBt = value; return;
    case BaseSetting::IdleSleep24g: b.idleSleep24g = value; return;
    case BaseSetting::DeepSleepBt: b.deepSleepBt = value; return;
    case BaseSetting::DeepSleep24g: b.deepSleep24g = value; return;
    }
    throw Error("unknown base setting");
}

void Board::streamBands(const std::function<bool()> &, const std::function<bool(std::array<std::uint8_t, 16> &)> &,
                        BandsHold *)
{
    throw Error(model().name + " has no music visualiser");
}

void Board::endBands(BandsHold &hold)
{
    hold = {};
}

}  // namespace akko
