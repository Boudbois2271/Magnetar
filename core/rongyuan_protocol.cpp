// SPDX-License-Identifier: GPL-3.0-or-later
#include "rongyuan_protocol.h"

#include "frame.h"

#include <algorithm>
#include <string>

namespace akko::ry {

namespace {

std::uint8_t u8(int v)
{
    return static_cast<std::uint8_t>(v);
}

void requireRange(int v, int lo, int hi, const char *what)
{
    if (v < lo || v > hi)
        throw Error(std::string(what) + " " + std::to_string(v) + " out of range " + std::to_string(lo) +
                    "-" + std::to_string(hi));
}

}  // namespace

// ---- Frames and answers ----

std::uint8_t checksum(std::span<const std::uint8_t> f, Checksum kind)
{
    const std::size_t n = kind == Checksum::Bit7 ? 7 : kind == Checksum::Bit8 ? 8 : 0;
    unsigned sum = 0;
    for (std::size_t i = 0; i < n && i < f.size(); ++i)
        sum += f[i];
    return u8(0xff - (sum & 0xff));
}

Frame frame(std::uint8_t command, std::span<const std::uint8_t> params, Checksum kind)
{
    Frame f{};
    f[0] = command;
    std::copy_n(params.begin(), std::min(params.size(), kFrameLen - 1), f.begin() + 1);
    if (kind == Checksum::Bit7)
        f[7] = checksum(f, kind);
    else if (kind == Checksum::Bit8)
        f[8] = checksum(f, kind);
    return f;
}

Frame frameWithData(std::uint8_t command, std::span<const std::uint8_t> header, std::span<const std::uint8_t> data)
{
    Frame f{};
    f[0] = command;
    std::copy_n(header.begin(), std::min<std::size_t>(header.size(), 6), f.begin() + 1);
    std::copy_n(data.begin(), std::min(data.size(), kFrameLen - 8), f.begin() + 8);
    f[7] = checksum(f, Checksum::Bit7);
    return f;
}

bool echoes(std::span<const std::uint8_t> answer, std::uint8_t command)
{
    return !answer.empty() && answer[0] == command;
}

bool unchanged(std::span<const std::uint8_t> request, std::span<const std::uint8_t> answer)
{
    return request.size() == answer.size() && std::equal(request.begin(), request.end(), answer.begin());
}

// ---- Device info ----

std::optional<DeviceInfo> parseDeviceInfo(std::span<const std::uint8_t> a)
{
    if (a.size() < 9 || !echoes(a, cmd::kGetDeviceInfo))
        return std::nullopt;
    DeviceInfo d;
    d.deviceId = std::uint32_t(a[1]) | std::uint32_t(a[2]) << 8 | std::uint32_t(a[3]) << 16 | std::uint32_t(a[4]) << 24;
    d.firmware = std::uint16_t(a[7] | a[8] << 8);
    return d;
}

int unitsPerMm(std::uint16_t firmware)
{
    return firmware >= 0x0500 ? 200 : firmware >= 0x0300 ? 100 : 10;
}

// ---- Profiles ----

Frame setProfile(int profile)
{
    requireRange(profile, 0, kProfileCount - 1, "profile");
    const std::uint8_t p[] = {u8(profile)};
    return frame(cmd::kSetProfile, p);
}

std::optional<int> parseProfile(std::span<const std::uint8_t> a)
{
    if (a.size() < 2 || !echoes(a, cmd::kGetProfile) || a[1] >= kProfileCount)
        return std::nullopt;
    return a[1];
}

// ---- Lighting ----

namespace {

Frame ledFrame(std::uint8_t command, const Led &l, bool invertSpeed)
{
    const int speed = std::min<int>(l.speed, kMaxSpeed);
    const std::uint8_t p[] = {l.mode,
                              u8(invertSpeed ? kMaxSpeed - speed : speed),
                              u8(std::min<int>(l.brightness, kMaxBrightness)),
                              u8((l.direction & 0x0f) << 4 | (l.colourMode & 0x0f)),
                              l.rgb[0],
                              l.rgb[1],
                              l.rgb[2]};
    return frame(command, p, Checksum::Bit8);
}

std::optional<Led> parseLedAnswer(std::span<const std::uint8_t> a, std::uint8_t command, bool invertSpeed)
{
    if (a.size() < 8 || !echoes(a, command))
        return std::nullopt;
    Led l;
    l.mode = a[1];
    const int speed = std::min<int>(a[2], kMaxSpeed);
    l.speed = u8(invertSpeed ? kMaxSpeed - speed : speed);
    l.brightness = a[3];
    l.direction = a[4] >> 4;
    l.colourMode = a[4] & 0x0f;
    l.rgb = {a[5], a[6], a[7]};
    return l;
}

// Names as the vendor configurator shows them, per monsgeek-akko-linux (command.rs LedMode).
// Their docs name 16-19 Rainbow, Rain Down, Meteor, Reactive Off instead; 25 is only in the docs.
constexpr Effect kEffects[] = {
    {0, "Off"},         {1, "Constant"},     {2, "Breathing"},     {3, "Neon"},
    {4, "Wave"},        {5, "Ripple"},       {6, "Raindrop"},      {7, "Snake"},
    {8, "Reactive"},    {9, "Converge"},     {10, "Sine Wave"},    {11, "Kaleidoscope"},
    {12, "Line Wave"},  {13, "User Picture"}, {14, "Laser"},       {15, "Circle Wave"},
    {16, "Starry"},     {17, "Aurora"},      {18, "Flash Away"},   {19, "Layered"},
    {20, "Music Patterns"}, {21, "Screen Sync"}, {22, "Music Bars"}, {23, "Train"},
    {24, "Fireworks"},  {25, "Per-Key Animation"},
};

}  // namespace

Frame setLed(const Led &l)
{
    return ledFrame(cmd::kSetLed, l, true);
}

std::optional<Led> parseLed(std::span<const std::uint8_t> a)
{
    return parseLedAnswer(a, cmd::kGetLed, true);
}

Frame setSideLed(const Led &l)
{
    return ledFrame(cmd::kSetSideLed, l, false);
}

std::optional<Led> parseSideLed(std::span<const std::uint8_t> a)
{
    return parseLedAnswer(a, cmd::kGetSideLed, false);
}

std::span<const Effect> effects()
{
    return kEffects;
}

Frame setMusicMode(std::uint8_t mode, int style, int brightness, std::optional<std::array<std::uint8_t, 3>> colour)
{
    if (mode != kModeMusicPatterns && mode != kModeMusicBars)
        throw Error("not a music mode: " + std::to_string(mode));
    requireRange(style, 0, 2, "music style");
    const auto rgb = colour.value_or(std::array<std::uint8_t, 3>{});
    const std::uint8_t p[] = {mode,
                              0,  // speed: unused by these modes
                              u8(std::clamp(brightness, 0, kMaxBrightness)),
                              u8(style << 4 | (colour ? kColourModeSolidMusic : kColourMode8)),
                              rgb[0],
                              rgb[1],
                              rgb[2]};
    return frame(cmd::kSetLed, p, Checksum::Bit8);
}

Frame musicBands(std::span<const std::uint8_t, kMusicBands> bands)
{
    std::array<std::uint8_t, kMusicBands> b{};
    for (std::size_t i = 0; i < kMusicBands; ++i)
        b[i] = std::min(bands[i], kMaxBand);
    return frameWithData(cmd::kMusic, {}, b);
}

// ---- Per-key colours ----

std::vector<Frame> setUserpic(int slot, std::span<const std::uint8_t> rgb)
{
    requireRange(slot, 0, kUserpicSlots - 1, "user picture slot");
    if (rgb.size() > kUserpicBytes)
        throw Error("a user picture holds " + std::to_string(kUserpicBytes) + " bytes");
    std::array<std::uint8_t, kUserpicBytes> all{};
    std::copy(rgb.begin(), rgb.end(), all.begin());
    std::vector<Frame> out;
    const std::size_t pages = (kUserpicBytes + kUserpicPage - 1) / kUserpicPage;
    for (std::size_t page = 0; page < pages; ++page) {
        const std::size_t start = page * kUserpicPage;
        const std::size_t len = std::min(kUserpicPage, kUserpicBytes - start);
        const std::uint8_t h[] = {u8(slot), 0xff, u8(page), u8(len), u8(page + 1 == pages), 0};
        out.push_back(frameWithData(cmd::kSetUserpic, h, std::span(all).subspan(start, len)));
    }
    return out;
}

Frame getUserpic(int slot, int block)
{
    requireRange(slot, 0, kUserpicSlots - 1, "user picture slot");
    requireRange(block, 0, kUserpicBlocks - 1, "user picture block");
    const std::uint8_t p[] = {u8(slot), 0xff, u8(block)};
    return frame(cmd::kGetUserpic, p);
}

std::vector<std::uint8_t> joinUserpic(std::span<const Frame> answers)
{
    std::vector<std::uint8_t> out;
    for (const auto &a : answers)
        out.insert(out.end(), a.begin(), a.end());
    out.resize(kUserpicBytes);
    return out;
}

// ---- Keymatrix and Fn table ----

Frame setKey(int profile, int index, int layer, const Config &config, bool commit)
{
    requireRange(profile, 0, kProfileCount - 1, "profile");
    requireRange(index, 0, kMatrixSize - 1, "key index");
    requireRange(layer, 0, kKeymatrixLayers - 1, "layer");
    const std::uint8_t h[] = {u8(profile), u8(index), 0, 0, u8(commit), u8(layer)};
    return frameWithData(cmd::kSetKey, h, config);
}

Frame getKeymatrix(int profile, int layer, int page)
{
    requireRange(profile, 0, kProfileCount - 1, "profile");
    requireRange(layer, 0, kKeymatrixLayers - 1, "layer");
    requireRange(page, 0, kKeymatrixPages - 1, "page");
    const std::uint8_t p[] = {u8(profile), 0xff, u8(page), u8(layer)};
    return frame(cmd::kGetKeymatrix, p);
}

Frame setFnKey(int system, int profile, int index, const Config &config)
{
    requireRange(system, 0, kFnSystems - 1, "Fn system");
    requireRange(profile, 0, kProfileCount - 1, "profile");
    requireRange(index, 0, kMatrixSize - 1, "key index");
    const std::uint8_t h[] = {u8(system), u8(profile), u8(index), 0, 0, 0};
    return frameWithData(cmd::kSetFn, h, config);
}

Frame getFn(int system, int profile, int page)
{
    requireRange(system, 0, kFnSystems - 1, "Fn system");
    requireRange(profile, 0, kProfileCount - 1, "profile");
    requireRange(page, 0, kKeymatrixPages - 1, "page");
    const std::uint8_t p[] = {u8(system), u8(profile), 0xff, u8(page)};
    return frame(cmd::kGetFn, p);
}

std::array<Config, kKeysPerPage> parseConfigs(std::span<const std::uint8_t> a)
{
    std::array<Config, kKeysPerPage> out{};
    for (std::size_t k = 0; k < out.size() && 4 * k + 3 < a.size(); ++k)
        out[k] = {a[4 * k], a[4 * k + 1], a[4 * k + 2], a[4 * k + 3]};
    return out;
}

// ---- Macros ----

std::vector<std::uint8_t> encodeMacro(const RyMacro &m)
{
    std::vector<std::uint8_t> b{u8(m.repeat & 0xff), u8(m.repeat >> 8)};
    for (const auto &e : m.events) {
        if (e.usage == 0)
            throw Error("a macro step needs a key");
        const std::uint8_t dir = e.press ? 0x80 : 0x00;
        if (e.delayMs >= 1 && e.delayMs <= 127) {
            b.push_back(e.usage);
            b.push_back(u8(dir | e.delayMs));
        } else {
            // 0 ms goes long too: a short form with 0 in the low bits reads back as long.
            b.insert(b.end(), {e.usage, dir, u8(e.delayMs & 0xff), u8(e.delayMs >> 8)});
        }
    }
    b.insert(b.end(), {0, 0});  // end marker
    if (b.size() > kMacroBytes)
        throw Error("macro too long: " + std::to_string(b.size()) + " of " + std::to_string(kMacroBytes) + " bytes");
    return b;
}

RyMacro decodeMacro(std::span<const std::uint8_t> d)
{
    RyMacro m;
    m.repeat = 0;
    if (d.size() < 2 || std::all_of(d.begin(), d.end(), [](std::uint8_t v) { return v == 0xff; }))
        return m;
    m.repeat = std::uint16_t(d[0] | d[1] << 8);
    for (std::size_t pos = 2; pos + 1 < d.size();) {
        const std::uint8_t usage = d[pos], flags = d[pos + 1];
        if (usage == 0 && flags == 0)
            break;
        MacroEvent e{usage, (flags & 0x80) != 0, std::uint16_t(flags & 0x7f)};
        if (e.delayMs == 0 && pos + 3 < d.size()) {
            e.delayMs = std::uint16_t(d[pos + 2] | d[pos + 3] << 8);
            pos += 4;
        } else {
            pos += 2;
        }
        m.events.push_back(e);
    }
    return m;
}

std::vector<Frame> setMacro(int slot, const RyMacro &m)
{
    requireRange(slot, 0, kMacroSlots - 1, "macro slot");
    std::vector<std::uint8_t> bytes = encodeMacro(m);
    if (bytes.size() < kMacroPage)
        bytes.resize(kMacroPage, 0);  // the first page is always full, as the vendor sends it
    std::vector<Frame> out;
    const std::size_t pages = (bytes.size() + kMacroPage - 1) / kMacroPage;
    for (std::size_t page = 0; page < pages; ++page) {
        const std::size_t start = page * kMacroPage;
        const std::size_t len = std::min(kMacroPage, bytes.size() - start);
        const std::uint8_t h[] = {u8(slot), u8(page), u8(len), u8(page + 1 == pages), 0, 0};
        out.push_back(frameWithData(cmd::kSetMacro, h, std::span(bytes).subspan(start, len)));
    }
    return out;
}

std::array<Frame, 4> getMacro(int slot)
{
    requireRange(slot, 0, kMacroSlots - 1, "macro slot");
    std::array<Frame, 4> out;
    for (int i = 0; i < 4; ++i) {
        const std::uint8_t p[] = {u8(slot / 2), u8((slot % 2) * 4 + i)};
        out[i] = frame(cmd::kGetMacro, p);
    }
    return out;
}

// ---- Magnetism ----

int magnetismValueSize(std::uint8_t sub)
{
    switch (sub) {
    case mag::kModTapTime:
    case mag::kKeyMode:
    case mag::kSnapTap:
    case mag::kDksRowsGet:
        return 1;
    case mag::kDksRowsSet:
        return 4;
    default:
        return 2;
    }
}

int magnetismPages(std::uint8_t sub)
{
    if (sub == mag::kDksRowsGet)
        return 8;
    return (kMatrixSize * magnetismValueSize(sub) + 63) / 64;
}

Frame getMagnetism(std::uint8_t sub, int page)
{
    requireRange(page, 0, 7, "page");
    const std::uint8_t p[] = {sub, 1, u8(page)};
    return frame(cmd::kGetMagnetism, p);
}

Frame setMagnetismKey(std::uint8_t sub, int index, std::span<const std::uint8_t> value, bool commit)
{
    requireRange(index, 0, kMatrixSize - 1, "key index");
    const std::uint8_t h[] = {sub, 0, u8(index), u8(commit), 0, 0};
    return frameWithData(cmd::kSetMagnetism, h, value);
}

std::vector<Frame> setMagnetismTable(std::uint8_t sub, std::span<const std::uint8_t> table)
{
    constexpr std::size_t page = 56;
    const std::size_t pages = (table.size() + page - 1) / page;
    if (pages == 0 || pages > 10)
        throw Error("magnetism table of " + std::to_string(table.size()) + " bytes");
    std::vector<Frame> out;
    for (std::size_t i = 0; i < pages; ++i) {
        const std::size_t start = i * page;
        const std::size_t len = std::min(page, table.size() - start);
        const std::uint8_t h[] = {sub, 1, u8(i), u8(i + 1 == pages), 0, 0};
        out.push_back(frameWithData(cmd::kSetMagnetism, h, table.subspan(start, len)));
    }
    return out;
}

std::vector<std::uint16_t> parseU16Table(std::span<const Frame> answers)
{
    std::vector<std::uint16_t> out;
    for (const auto &a : answers)
        for (std::size_t i = 0; i + 1 < a.size(); i += 2)
            out.push_back(std::uint16_t(a[i] | a[i + 1] << 8));
    if (out.size() > std::size_t(kMatrixSize))
        out.resize(kMatrixSize);
    return out;
}

std::vector<std::uint8_t> parseU8Table(std::span<const Frame> answers)
{
    std::vector<std::uint8_t> out;
    for (const auto &a : answers)
        out.insert(out.end(), a.begin(), a.end());
    if (out.size() > std::size_t(kMatrixSize))
        out.resize(kMatrixSize);
    return out;
}

std::array<std::uint8_t, 4> dksRows(std::span<const Frame> answers, int index)
{
    std::array<std::uint8_t, 4> out{};
    for (int row = 0; row < 4; ++row) {
        const std::size_t at = std::size_t(row) * 128 + std::size_t(index);
        if (index >= 0 && index < 128 && at / kFrameLen < answers.size())
            out[row] = answers[at / kFrameLen][at % kFrameLen];
    }
    return out;
}

std::uint8_t dksRowByte(const std::array<DksAction, 4> &p)
{
    return u8(int(p[3]) << 6 | int(p[2]) << 4 | int(p[1]) << 2 | int(p[0]));
}

std::array<DksAction, 4> dksPhases(std::uint8_t row)
{
    std::array<DksAction, 4> out{};
    for (int i = 0; i < 4; ++i)
        out[i] = static_cast<DksAction>((row >> (2 * i)) & 3);
    return out;
}

// ---- Calibration ----

Frame calibrateRest(bool start)
{
    const std::uint8_t p[] = {u8(start)};
    return frame(cmd::kCalibrateMin, p);
}

Frame calibrateBottom(bool start)
{
    const std::uint8_t p[] = {u8(start)};
    return frame(cmd::kCalibrateMax, p);
}

// ---- Keyboard options ----

Frame setKbOptions(const KbOptions &o)
{
    const std::uint8_t p[] = {u8(o.os & 3), u8(o.fnLayer & 1), u8(o.antiMistouch),
                              u8(std::min<int>(o.rtStability, kMaxRtStability)), u8(o.wasdSwap)};
    return frame(cmd::kSetKbOptions, p);
}

std::optional<KbOptions> parseKbOptions(std::span<const std::uint8_t> a)
{
    if (a.size() < 6 || !echoes(a, cmd::kGetKbOptions))
        return std::nullopt;
    KbOptions o;
    o.os = a[1] & 3;
    o.fnLayer = a[2] & 1;
    o.antiMistouch = a[3] != 0;
    o.rtStability = a[4] > kMaxRtStability ? 0 : a[4];  // the board treats a stored level above 5 as off
    o.wasdSwap = a[5] != 0;
    return o;
}

// ---- Polling, debounce, sleep ----

namespace {
constexpr int kRates[] = {8000, 4000, 2000, 1000, 500, 250, 125};
}

std::span<const int> pollingRates()
{
    return kRates;
}

Frame setPollingRate(int hz)
{
    const auto it = std::find(std::begin(kRates), std::end(kRates), hz);
    if (it == std::end(kRates))
        throw Error("no polling rate " + std::to_string(hz) + " Hz");
    const std::uint8_t p[] = {0, u8(it - std::begin(kRates))};
    return frame(cmd::kSetPollingRate, p);
}

std::optional<int> parsePollingRate(std::span<const std::uint8_t> a)
{
    if (a.size() < 3 || !echoes(a, cmd::kGetPollingRate) || a[2] >= std::size(kRates))
        return std::nullopt;
    return kRates[a[2]];
}

Frame setDebounce(int ms)
{
    requireRange(ms, 0, kMaxDebounceMs, "debounce");
    const std::uint8_t p[] = {u8(ms)};
    return frame(cmd::kSetDebounce, p);
}

std::optional<int> parseDebounce(std::span<const std::uint8_t> a)
{
    if (a.size() < 2 || !echoes(a, cmd::kGetDebounce))
        return std::nullopt;
    return a[1];
}

Frame setSleep(const SleepTimes &s)
{
    const std::uint8_t d[] = {u8(s.idleBt & 0xff), u8(s.idleBt >> 8), u8(s.idle24g & 0xff), u8(s.idle24g >> 8),
                              u8(s.deepBt & 0xff), u8(s.deepBt >> 8), u8(s.deep24g & 0xff), u8(s.deep24g >> 8)};
    return frameWithData(cmd::kSetSleep, {}, d);
}

std::optional<SleepTimes> parseSleep(std::span<const std::uint8_t> a)
{
    if (a.size() < 16 || !echoes(a, cmd::kGetSleep))
        return std::nullopt;
    auto at = [&](int i) { return std::uint16_t(a[i] | a[i + 1] << 8); };
    return SleepTimes{at(8), at(10), at(12), at(14)};
}

// ---- Unsolicited reports ----

std::optional<Event> parseEvent(std::span<const std::uint8_t> r)
{
    if (r.size() < 2 || r[0] != kEventReportId)
        return std::nullopt;
    auto at = [&](std::size_t i) -> std::uint8_t { return i < r.size() ? r[i] : 0; };
    using K = Event::Kind;
    Event e;
    e.value = at(2);
    switch (r[1]) {
    case 0x00:
        if (at(2) == 0x01 || at(2) == 0x02)
            e.kind = K::Sleep;  // 1 idle, 2 deep
        else
            e.kind = std::all_of(r.begin() + 1, r.end(), [](std::uint8_t v) { return v == 0; }) ? K::Wake : K::Other;
        break;
    case 0x01: e.kind = K::Profile; break;
    case 0x03:
        switch (at(3)) {
        case 0x01: e.kind = K::WinLock; e.value = at(2) != 0; break;
        case 0x03: e.kind = K::WasdSwap; e.value = at(2) == 0x08; break;
        case 0x08: e.kind = K::FnLayer; break;
        case 0x09: e.kind = K::LightsToggle; break;
        default: e.kind = K::Other; break;
        }
        break;
    case 0x04: e.kind = K::Effect; break;
    case 0x05: e.kind = K::Speed; break;
    case 0x06: e.kind = K::Brightness; break;
    case 0x07: e.kind = K::Colour; break;
    case 0x08: e.kind = K::SideEffect; break;
    case 0x09: e.kind = K::SideSpeed; break;
    case 0x0a: e.kind = K::SideBrightness; break;
    case 0x0b: e.kind = K::SideColour; break;
    case 0x0d: e.kind = K::Reset; break;
    case 0x0f: e.kind = K::Saving; break;
    case 0x13: e.kind = K::Sleep; break;
    case 0x1b:
        e.kind = K::Depth;
        e.depth = std::uint16_t(at(2) | at(3) << 8);
        e.value = at(4);
        break;
    default: e.kind = K::Other; break;
    }
    return e;
}

std::optional<std::uint16_t> parseConsumer(std::span<const std::uint8_t> r)
{
    if (r.size() < 3 || r[0] != kConsumerReportId)
        return std::nullopt;
    return std::uint16_t(r[1] | r[2] << 8);
}

}  // namespace akko::ry
