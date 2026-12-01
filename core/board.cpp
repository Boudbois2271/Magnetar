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
