// SPDX-License-Identifier: GPL-3.0-or-later
// Finding the keyboard, holding the session lock, and talking to its hidraw node.
#pragma once

#include "board.h"
#include "models.h"
#include "transport.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akko {

// A supported keyboard plugged in now.
struct FoundBoard {
    const Model *model = nullptr;
    std::string configNode;    // /dev/hidrawN of its configuration interface
    std::string consumerNode;  // /dev/hidrawN of its Consumer Control collection, empty if none
    // Where it is plugged, the same for all its interfaces and across replugs into the same
    // port: HID_PHYS without "/inputN" (e.g. "usb-0000:04:00.3-2"), else the config node.
    std::string identity;

    bool operator==(const FoundBoard &) const = default;
};

// Every supported keyboard plugged in, found by scanning sysfs (USB ID from the registry, nodes
// by report descriptor), in a stable order: registry order, then identity. A board whose
// configuration node isn't there is left out. sysRoot is only changed by tests.
std::vector<FoundBoard> findBoards(const std::string &sysRoot = "/sys/class/hidraw");

// The board to talk to: the one `wanted` names (a model id or an identity) if it is plugged
// in, else automatic: the model first in the registry (v2 before v1), then the first found of
// it. nullptr when there is none.
const FoundBoard *chooseBoard(std::span<const FoundBoard> boards, std::string_view wanted = {});

// chooseBoard(findBoards(sysRoot), wanted), or Error("keyboard not found (is it plugged in?)").
FoundBoard findBoard(std::string_view wanted = {}, const std::string &sysRoot = "/sys/class/hidraw");

// TAC75 HE v2 (BY Tech) only, for code not moved to findBoards() yet.
constexpr unsigned kVendorId = 0x38EE;
constexpr unsigned kProductId = 0x0016;

// The /dev/hidrawN node of the v2's vendor interface (usage page 0xFF60), found by scanning
// sysfs. sysRoot is only changed by tests.
std::string findHidraw(const std::string &sysRoot = "/sys/class/hidraw");

// The node of the v2's Consumer Control collection (interface 1: media keys), read read-only
// by the app to see effect keys (keymap.h). Same errors as findHidraw.
std::string findConsumerHidraw(const std::string &sysRoot = "/sys/class/hidraw");
// Its report: ID 04 on the v2 (Model::consumerReportId), then the consumer usage held as a u16
// little-endian, 0 once released (from the board's report descriptor). The usage, or nullopt
// for any other report.
constexpr std::uint8_t kConsumerReportId = 0x04;
std::optional<std::uint16_t> consumerUsage(std::span<const std::uint8_t> report,
                                           std::uint8_t reportId = kConsumerReportId);

// $XDG_RUNTIME_DIR/magctl.lock, shared with the bar widget and the capture workflow.
std::string defaultLockPath();

// Exclusive flock held for the whole session. Two sessions at once make the firmware stop
// sending keystrokes until the next clean command, so every tool must take this first.
class SessionLock {
public:
    explicit SessionLock(const std::string &path = defaultLockPath(), int timeoutMs = 5000);
    ~SessionLock();
    SessionLock(const SessionLock &) = delete;
    SessionLock &operator=(const SessionLock &) = delete;

private:
    int fd_ = -1;
};

class HidrawTransport : public Transport {
public:
    explicit HidrawTransport(const std::string &path);
    ~HidrawTransport() override;
    HidrawTransport(const HidrawTransport &) = delete;
    HidrawTransport &operator=(const HidrawTransport &) = delete;

    void drain() override;
    void write(std::span<const std::uint8_t> report) override;
    std::optional<std::vector<std::uint8_t>> read(int timeoutMs) override;
    void setFeature(std::uint8_t reportId, std::span<const std::uint8_t> data) override;
    std::vector<std::uint8_t> getFeature(std::uint8_t reportId, std::size_t length) override;

private:
    int fd_ = -1;
};

// A ready-to-use connection: lock first, then find the keyboard (findBoard(wanted)), open its
// configuration node and its backend, in that order. Throws Error for a board without one yet.
class Connection {
public:
    explicit Connection(std::string_view wanted = {});
    Board &board() { return *board_; }
    Transport &transport() { return transport_; }
    const FoundBoard &found() const { return found_; }
    const std::string &path() const { return found_.configNode; }

private:
    SessionLock lock_;
    FoundBoard found_;
    HidrawTransport transport_;
    std::unique_ptr<Board> board_;
};

}  // namespace akko
