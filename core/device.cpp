// SPDX-License-Identifier: GPL-3.0-or-later
#include "device.h"
#include "frame.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

#include <fcntl.h>
#include <linux/hidraw.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace akko {

namespace {

bool readFile(const fs::path &path, std::string &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign(std::istreambuf_iterator<char>(in), {});
    return !in.bad();
}

}  // namespace

namespace {

// The first /dev/hidrawN of the keyboard whose report descriptor contains `signature`.
std::string findNode(const std::string &sysRoot, const std::string &signature)
{
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(sysRoot, ec))
        names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());  // same order as the Python tool: hidraw10 before hidraw2

    char id[24];
    std::snprintf(id, sizeof id, "%08X:%08X", kVendorId, kProductId);
    for (const auto &name : names) {
        const fs::path dev = fs::path(sysRoot) / name / "device";
        std::string uevent, rdesc;
        if (!readFile(dev / "uevent", uevent) || !readFile(dev / "report_descriptor", rdesc))
            continue;
        if (uevent.find(id) != std::string::npos && rdesc.find(signature) != std::string::npos)
            return "/dev/" + name;
    }
    throw Error("keyboard not found (is it plugged in?)");
}

}  // namespace

std::string findHidraw(const std::string &sysRoot)
{
    return findNode(sysRoot, std::string("\x06\x60\xff", 3));  // Usage Page (Vendor 0xFF60)
}

std::string findConsumerHidraw(const std::string &sysRoot)
{
    // Usage Page (Consumer), Usage (Consumer Control), Collection (Application)
    return findNode(sysRoot, std::string("\x05\x0c\x09\x01\xa1\x01", 6));
}

namespace {

// The value of `KEY=` in a uevent file, empty if absent.
std::string ueventValue(const std::string &uevent, std::string_view key)
{
    std::size_t at = 0;
    while (at < uevent.size()) {
        std::size_t end = uevent.find('\n', at);
        if (end == std::string::npos)
            end = uevent.size();
        const std::string_view line(uevent.data() + at, end - at);
        if (line.size() > key.size() && line.substr(0, key.size()) == key && line[key.size()] == '=')
            return std::string(line.substr(key.size() + 1));
        at = end + 1;
    }
    return {};
}

// HID_ID=0003:00003151:0000502D → 3151, 502d. False if it doesn't parse.
bool hidUsbId(const std::string &uevent, std::uint16_t &vendor, std::uint16_t &product)
{
    unsigned bus = 0, v = 0, p = 0;
    const std::string id = ueventValue(uevent, "HID_ID");
    if (std::sscanf(id.c_str(), "%x:%x:%x", &bus, &v, &p) != 3 || v > 0xFFFF || p > 0xFFFF)
        return false;
    vendor = static_cast<std::uint16_t>(v);
    product = static_cast<std::uint16_t>(p);
    return true;
}

// HID_PHYS without its "/inputN" part: the same for every interface of one USB device.
std::string usbIdentity(const std::string &uevent)
{
    std::string phys = ueventValue(uevent, "HID_PHYS");
    if (const auto slash = phys.rfind("/input"); slash != std::string::npos)
        phys.erase(slash);
    return phys;
}

}  // namespace

std::vector<FoundBoard> findBoards(const std::string &sysRoot)
{
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(sysRoot, ec))
        names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());  // as findHidraw: the first matching node wins

    std::vector<FoundBoard> found;
    for (const auto &name : names) {
        const fs::path dev = fs::path(sysRoot) / name / "device";
        std::string uevent, rdesc;
        std::uint16_t vendor = 0, product = 0;
        if (!readFile(dev / "uevent", uevent) || !readFile(dev / "report_descriptor", rdesc)
            || !hidUsbId(uevent, vendor, product))
            continue;
        const Model *model = findModel(vendor, product);
        if (!model)
            continue;
        const bool config = model->configDescriptorAtStart ? rdesc.starts_with(model->configDescriptor)
                                                            : rdesc.find(model->configDescriptor) != std::string::npos;
        const bool consumer = !model->consumerDescriptor.empty()
                              && rdesc.find(model->consumerDescriptor) != std::string::npos;
        if (!config && !consumer)
            continue;
        std::string identity = usbIdentity(uevent);
        if (identity.empty()) {
            if (!config)
                continue;  // a consumer node can't be told apart from another board's
            identity = "/dev/" + name;
        }
        auto it = std::find_if(found.begin(), found.end(),
                               [&](const FoundBoard &b) { return b.model == model && b.identity == identity; });
        if (it == found.end()) {
            found.push_back({model, {}, {}, identity});
            it = found.end() - 1;
        }
        if (config && it->configNode.empty())
            it->configNode = "/dev/" + name;
        if (consumer && it->consumerNode.empty())
            it->consumerNode = "/dev/" + name;
    }
    std::erase_if(found, [](const FoundBoard &b) { return b.configNode.empty(); });
    const auto all = models();
    std::sort(found.begin(), found.end(), [&](const FoundBoard &a, const FoundBoard &b) {
        const auto ia = a.model - all.data(), ib = b.model - all.data();
        return ia != ib ? ia < ib : a.identity < b.identity;
    });
    return found;
}

const FoundBoard *chooseBoard(std::span<const FoundBoard> boards, std::string_view wanted)
{
    if (!wanted.empty())
        for (const FoundBoard &b : boards)
            if (b.model->id == wanted || b.identity == wanted)
                return &b;
    // Automatic: the model that comes first in the registry (the v2 before the v1), whatever
    // order the boards were found in; among boards of one model, the first found.
    const auto all = models();
    const FoundBoard *best = nullptr;
    for (const FoundBoard &b : boards)
        if (!best || b.model - all.data() < best->model - all.data())
            best = &b;
    return best;
}

FoundBoard findBoard(std::string_view wanted, const std::string &sysRoot)
{
    const auto boards = findBoards(sysRoot);
    const FoundBoard *b = chooseBoard(boards, wanted);
    if (!b)
        throw Error("keyboard not found (is it plugged in?)");
    return *b;
}

std::optional<std::uint16_t> consumerUsage(std::span<const std::uint8_t> report, std::uint8_t reportId)
{
    if (report.size() < 3 || report[0] != reportId)
        return std::nullopt;
    return static_cast<std::uint16_t>(report[1] | report[2] << 8);
}

std::string defaultLockPath()
{
    const char *dir = std::getenv("XDG_RUNTIME_DIR");
    return std::string(dir ? dir : "/tmp") + "/magctl.lock";
}

SessionLock::SessionLock(const std::string &path, int timeoutMs)
{
    fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ < 0)
        throw Error("cannot open lock " + path + ": " + std::strerror(errno));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
        if (errno != EWOULDBLOCK && errno != EINTR) {
            const int err = errno;
            ::close(fd_);
            throw Error("cannot lock " + path + ": " + std::strerror(err));
        }
        if (std::chrono::steady_clock::now() > deadline) {
            ::close(fd_);
            throw Error("keyboard busy (another magctl is running)");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

SessionLock::~SessionLock()
{
    ::close(fd_);  // closing the descriptor releases the flock
}

HidrawTransport::HidrawTransport(const std::string &path)
{
    fd_ = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
        if (errno == EACCES || errno == EPERM)
            throw Error("no permission for " + path + " (udev rule missing?)");
        throw Error("cannot open " + path + ": " + std::strerror(errno));
    }
}

HidrawTransport::~HidrawTransport()
{
    ::close(fd_);
}

void HidrawTransport::drain()
{
    std::uint8_t buf[kReportLen];
    pollfd p{fd_, POLLIN, 0};
    while (::poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
        if (::read(fd_, buf, sizeof buf) < 0)
            break;
    }
}

void HidrawTransport::write(std::span<const std::uint8_t> report)
{
    const ssize_t n = ::write(fd_, report.data(), report.size());
    if (n < 0)
        throw Error(std::string("write to keyboard failed: ") + std::strerror(errno));
    if (static_cast<std::size_t>(n) != report.size())
        throw Error("short write to keyboard");
}

std::optional<std::vector<std::uint8_t>> HidrawTransport::read(int timeoutMs)
{
    pollfd p{fd_, POLLIN, 0};
    const int r = ::poll(&p, 1, std::max(0, timeoutMs));
    if (r < 0 && errno == EINTR)
        return std::vector<std::uint8_t>{};  // not a timeout: let the caller check its deadline
    if (r <= 0)
        return std::nullopt;
    if (p.revents & (POLLERR | POLLHUP | POLLNVAL))
        throw Error("keyboard disconnected");
    std::vector<std::uint8_t> buf(kReportLen);
    const ssize_t n = ::read(fd_, buf.data(), buf.size());
    if (n < 0) {
        if (errno == EAGAIN || errno == EINTR)
            return std::vector<std::uint8_t>{};
        throw Error(std::string("read from keyboard failed: ") + std::strerror(errno));
    }
    buf.resize(static_cast<std::size_t>(n));
    return buf;
}

void HidrawTransport::setFeature(std::uint8_t reportId, std::span<const std::uint8_t> data)
{
    std::vector<std::uint8_t> buf{reportId};
    buf.insert(buf.end(), data.begin(), data.end());
    if (::ioctl(fd_, HIDIOCSFEATURE(buf.size()), buf.data()) < 0) {
        if (errno == ENODEV)
            throw Error("keyboard disconnected");
        throw Error(std::string("feature report to keyboard failed: ") + std::strerror(errno));
    }
}

std::vector<std::uint8_t> HidrawTransport::getFeature(std::uint8_t reportId, std::size_t length)
{
    std::vector<std::uint8_t> buf(length + 1, 0);
    buf[0] = reportId;
    const int n = ::ioctl(fd_, HIDIOCGFEATURE(buf.size()), buf.data());
    if (n < 0) {
        if (errno == ENODEV)
            throw Error("keyboard disconnected");
        throw Error(std::string("feature report from keyboard failed: ") + std::strerror(errno));
    }
    // n counts the report ID byte too.
    std::vector<std::uint8_t> data(buf.begin() + 1, buf.begin() + std::clamp<std::ptrdiff_t>(n, 1, std::ptrdiff_t(buf.size())));
    data.resize(length, 0);
    return data;
}

std::vector<std::uint8_t> featureTransact(Transport &t, std::uint8_t reportId, std::span<const std::uint8_t> request,
                                          std::size_t length,
                                          const std::function<bool(std::span<const std::uint8_t>)> &isAnswer,
                                          const std::string &what, int delayMs, int reads, int retries)
{
    if (request.size() > length)
        throw Error("request too long for " + what);
    std::vector<std::uint8_t> padded(request.begin(), request.end());
    padded.resize(length, 0);
    for (int attempt = 0; attempt <= retries; ++attempt) {
        t.setFeature(reportId, padded);
        for (int r = 0; r < reads; ++r) {
            if (delayMs > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            auto answer = t.getFeature(reportId, length);
            if (isAnswer(answer))
                return answer;
        }
    }
    throw Error("no response to " + what);
}

Connection::Connection(std::string_view wanted)
    : lock_(), found_(findBoard(wanted)), transport_(found_.configNode),
      board_(openBoard(*found_.model, transport_))
{
}

}  // namespace akko
