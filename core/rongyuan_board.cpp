// SPDX-License-Identifier: GPL-3.0-or-later
#include "rongyuan_board.h"

#include "frame.h"
#include "models.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>

namespace akko {

namespace {

using ry::Config;
namespace cmd = ry::cmd;
namespace mag = ry::mag;

constexpr int kFnStore = 4;  // readConfigs() store: 0-3 keymatrix layers, 4 the Windows Fn table
constexpr int kFnSystem = 0;
constexpr std::uint8_t kModeDks = static_cast<std::uint8_t>(ry::KeyMode::Dks);

void pause(int ms)
{
    if (ms > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

std::uint8_t u8(int v)
{
    return static_cast<std::uint8_t>(v);
}

std::vector<std::uint8_t> le16(std::uint16_t v)
{
    return {u8(v & 0xff), u8(v >> 8)};
}

int indexOf(std::uint16_t key)
{
    const auto i = ry::matrixIndex(key);
    if (!i)
        throw Error("no such key: " + std::to_string(key));
    return *i;
}

int storeOf(int layer)
{
    if (layer == 0)
        return 0;
    if (layer == 1)
        return kFnStore;
    throw Error("no such layer: " + std::to_string(layer));
}

bool musicMode(int mode)
{
    return mode == ry::kModeMusicPatterns || mode == ry::kModeMusicBars;
}

// The colour-mode nibble means "rainbow" as 7 on the plain effects (monsgeek-akko-linux's
// DAZZLE_ON; their docs say 8) and as 8 on the music effects, where 4 = bars in the RGB colour.
bool rainbowNibble(int mode, std::uint8_t nibble)
{
    return musicMode(mode) ? nibble != ry::kColourModeSolidMusic : nibble == ry::kColourMode7;
}

std::uint8_t nibbleFor(int mode, bool rainbow)
{
    if (musicMode(mode))
        return rainbow ? ry::kColourMode8 : ry::kColourModeSolidMusic;
    return rainbow ? ry::kColourMode7 : ry::kColourMode8;
}

Lighting toLighting(const ry::Led &l)
{
    Lighting x;
    x[Lighting::Effect] = l.mode;
    x[Lighting::ColorMode] = rainbowNibble(l.mode, l.colourMode) ? 7 : 0;
    x[Lighting::Red] = l.rgb[0];
    x[Lighting::Green] = l.rgb[1];
    x[Lighting::Blue] = l.rgb[2];
    x[Lighting::Brightness] = l.brightness;
    x[Lighting::Speed] = l.speed;
    return x;
}

// Layer 0 and the Windows Fn table of our board (tests/fixtures/rongyuan-reads.txt,
// GET_KEYMATRIX l0 and GET_FN sys0), taken as the factory tables: nothing on them was ever
// changed with Magnetar. Every other position holds 00 00 00 00.
struct Entry {
    int index;
    Config config;
};
constexpr Entry kFactoryLayer0[] = {
    {0, {0x00, 0x00, 0x29, 0x00}}, {1, {0x00, 0x00, 0x35, 0x00}}, {2, {0x00, 0x00, 0x2b, 0x00}},
    {3, {0x00, 0x00, 0x39, 0x00}}, {4, {0x00, 0x00, 0xe1, 0x00}}, {5, {0x00, 0x00, 0xe0, 0x00}},
    {6, {0x00, 0x00, 0x3a, 0x00}}, {7, {0x00, 0x00, 0x1e, 0x00}}, {8, {0x00, 0x00, 0x14, 0x00}},
    {9, {0x00, 0x00, 0x04, 0x00}}, {10, {0x00, 0x00, 0x64, 0x00}}, {12, {0x00, 0x00, 0x3b, 0x00}},
    {13, {0x00, 0x00, 0x1f, 0x00}}, {14, {0x00, 0x00, 0x1a, 0x00}}, {15, {0x00, 0x00, 0x16, 0x00}},
    {16, {0x00, 0x00, 0x1d, 0x00}}, {17, {0x00, 0x00, 0xe3, 0x00}}, {18, {0x00, 0x00, 0x3c, 0x00}},
    {19, {0x00, 0x00, 0x20, 0x00}}, {20, {0x00, 0x00, 0x08, 0x00}}, {21, {0x00, 0x00, 0x07, 0x00}},
    {22, {0x00, 0x00, 0x1b, 0x00}}, {23, {0x00, 0x00, 0xe2, 0x00}}, {24, {0x00, 0x00, 0x3d, 0x00}},
    {25, {0x00, 0x00, 0x21, 0x00}}, {26, {0x00, 0x00, 0x15, 0x00}}, {27, {0x00, 0x00, 0x09, 0x00}},
    {28, {0x00, 0x00, 0x06, 0x00}}, {30, {0x00, 0x00, 0x3e, 0x00}}, {31, {0x00, 0x00, 0x22, 0x00}},
    {32, {0x00, 0x00, 0x17, 0x00}}, {33, {0x00, 0x00, 0x0a, 0x00}}, {34, {0x00, 0x00, 0x19, 0x00}},
    {36, {0x00, 0x00, 0x3f, 0x00}}, {37, {0x00, 0x00, 0x23, 0x00}}, {38, {0x00, 0x00, 0x1c, 0x00}},
    {39, {0x00, 0x00, 0x0b, 0x00}}, {40, {0x00, 0x00, 0x05, 0x00}}, {41, {0x00, 0x00, 0x2c, 0x00}},
    {42, {0x00, 0x00, 0x40, 0x00}}, {43, {0x00, 0x00, 0x24, 0x00}}, {44, {0x00, 0x00, 0x18, 0x00}},
    {45, {0x00, 0x00, 0x0d, 0x00}}, {46, {0x00, 0x00, 0x11, 0x00}}, {48, {0x00, 0x00, 0x41, 0x00}},
    {49, {0x00, 0x00, 0x25, 0x00}}, {50, {0x00, 0x00, 0x0c, 0x00}}, {51, {0x00, 0x00, 0x0e, 0x00}},
    {52, {0x00, 0x00, 0x10, 0x00}}, {54, {0x00, 0x00, 0x42, 0x00}}, {55, {0x00, 0x00, 0x26, 0x00}},
    {56, {0x00, 0x00, 0x12, 0x00}}, {57, {0x00, 0x00, 0x0f, 0x00}}, {58, {0x00, 0x00, 0x36, 0x00}},
    {59, {0x00, 0x00, 0xe6, 0x00}}, {60, {0x00, 0x00, 0x43, 0x00}}, {61, {0x00, 0x00, 0x27, 0x00}},
    {62, {0x00, 0x00, 0x13, 0x00}}, {63, {0x00, 0x00, 0x33, 0x00}}, {64, {0x00, 0x00, 0x37, 0x00}},
    {65, {0x0a, 0x01, 0x00, 0x00}}, {66, {0x00, 0x00, 0x44, 0x00}}, {67, {0x00, 0x00, 0x2d, 0x00}},
    {68, {0x00, 0x00, 0x2f, 0x00}}, {69, {0x00, 0x00, 0x34, 0x00}}, {70, {0x00, 0x00, 0x38, 0x00}},
    {71, {0x00, 0x00, 0xe4, 0x00}}, {72, {0x00, 0x00, 0x45, 0x00}}, {73, {0x00, 0x00, 0x2e, 0x00}},
    {74, {0x00, 0x00, 0x30, 0x00}}, {75, {0x00, 0x00, 0x32, 0x00}}, {76, {0x00, 0x00, 0xe5, 0x00}},
    {77, {0x00, 0x00, 0x50, 0x00}}, {78, {0x00, 0x00, 0x4c, 0x00}}, {79, {0x00, 0x00, 0x2a, 0x00}},
    {80, {0x00, 0x00, 0x31, 0x00}}, {81, {0x00, 0x00, 0x28, 0x00}}, {82, {0x00, 0x00, 0x52, 0x00}},
    {83, {0x00, 0x00, 0x51, 0x00}}, {84, {0x00, 0x00, 0x49, 0x00}}, {85, {0x00, 0x00, 0x4a, 0x00}},
    {86, {0x00, 0x00, 0x4b, 0x00}}, {87, {0x00, 0x00, 0x4e, 0x00}}, {88, {0x00, 0x00, 0x4d, 0x00}},
    {89, {0x00, 0x00, 0x4f, 0x00}},
};
constexpr Entry kFactoryFn[] = {
    {0, {0x00, 0x00, 0x35, 0x00}}, {1, {0x0a, 0x02, 0x00, 0x00}}, {6, {0x03, 0x00, 0x94, 0x01}},
    {12, {0x03, 0x00, 0x8a, 0x01}}, {14, {0x0a, 0x0a, 0x00, 0x00}}, {17, {0x0a, 0x03, 0x00, 0x00}},
    {18, {0x03, 0x00, 0x21, 0x02}}, {24, {0x03, 0x00, 0x23, 0x02}}, {28, {0x03, 0x00, 0x92, 0x01}},
    {30, {0x03, 0x00, 0x83, 0x01}}, {33, {0x08, 0x00, 0x04, 0x00}}, {36, {0x03, 0x00, 0xcd, 0x00}},
    {39, {0x08, 0x00, 0x04, 0x01}}, {42, {0x03, 0x00, 0xb6, 0x00}}, {45, {0x08, 0x00, 0x04, 0x02}},
    {48, {0x03, 0x00, 0xb5, 0x00}}, {50, {0x00, 0x00, 0x49, 0x00}}, {51, {0x08, 0x00, 0x04, 0x03}},
    {52, {0x03, 0x00, 0xe2, 0x00}}, {54, {0x08, 0x00, 0x04, 0x00}}, {57, {0x0a, 0x0c, 0x00, 0x00}},
    {58, {0x03, 0x00, 0xea, 0x00}}, {59, {0x0a, 0x0b, 0x00, 0x00}}, {60, {0x08, 0x00, 0x04, 0x01}},
    {62, {0x00, 0x00, 0x46, 0x00}}, {64, {0x03, 0x00, 0xe9, 0x00}}, {66, {0x00, 0x00, 0x44, 0x00}},
    {67, {0x0d, 0x03, 0x01, 0x00}}, {71, {0x0a, 0x17, 0x00, 0x00}}, {72, {0x00, 0x00, 0x45, 0x00}},
    {73, {0x0d, 0x03, 0x02, 0x00}}, {77, {0x0d, 0x05, 0x00, 0x02}}, {79, {0x00, 0x00, 0x4c, 0x00}},
    {80, {0x0d, 0x05, 0x01, 0x00}}, {82, {0x0d, 0x02, 0x01, 0x00}}, {83, {0x0d, 0x02, 0x02, 0x00}},
    {85, {0x0d, 0x01, 0x04, 0x00}}, {86, {0x0d, 0x01, 0x05, 0x00}}, {87, {0x0d, 0x01, 0x06, 0x00}},
    {88, {0x0d, 0x01, 0x07, 0x00}}, {89, {0x0d, 0x05, 0x00, 0x01}},
};

// The macro's bytes end within what was read (or the slot is erased).
bool macroComplete(std::span<const std::uint8_t> d)
{
    if (d.size() >= 2 && std::all_of(d.begin(), d.end(), [](std::uint8_t v) { return v == 0xff; }))
        return true;
    for (std::size_t pos = 2; pos + 1 < d.size();) {
        if (d[pos] == 0 && d[pos + 1] == 0)
            return true;
        if ((d[pos + 1] & 0x7f) == 0) {
            if (pos + 3 >= d.size())
                return false;
            pos += 4;
        } else {
            pos += 2;
        }
    }
    return false;
}

// A slot holds a macro when it isn't erased and has a repeat count or steps. Magnetar empties a
// slot as repeat 0 and no steps, and writes a macro with no steps with repeat 1 or more, so an
// empty macro keeps its slot.
bool inUse(const std::optional<ry::RyMacro> &m)
{
    return m && (m->repeat || !m->events.empty());
}

// A macro's steps as one word, to tell whether a slot still holds the macro a name was saved for.
std::string fingerprint(const Macro &m)
{
    std::string out = "-";
    char step[16];
    for (const auto &s : m.steps) {
        std::snprintf(step, sizeof step, "%02x%c%u-", unsigned(s.usage), s.press ? 'p' : 'r', unsigned(s.delayMs));
        out += step;
    }
    return out;
}

bool sameSteps(const std::vector<Macro> &a, const std::vector<Macro> &b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].steps != b[i].steps)
            return false;
    return true;
}

bool covers(const AdvancedKey &a, std::uint16_t key)
{
    const auto ids = advancedKeyIds(a);
    return std::find(ids.begin(), ids.end(), key) != ids.end();
}

}  // namespace

RongYuanBoard::RongYuanBoard(Transport &transport, RongYuanTiming timing) : t_(transport), timing_(timing) {}

const Model &RongYuanBoard::model() const
{
    return *findModel(kModelTac75heV1);
}

Action RongYuanBoard::rawAction(const Config &c)
{
    if (c[0] >= 0x1f)
        return Action{0xff, 0xff, 0xff, 0x00};  // no room for it: shown as unknown, never written
    return Action{u8(0xe0 | c[0]), c[1], c[2], c[3]};
}

std::optional<Config> RongYuanBoard::rawConfig(const Action &a)
{
    if (a[0] < 0xe0 || a[0] == 0xff)
        return std::nullopt;
    return Config{u8(a[0] & 0x1f), a[1], a[2], a[3]};
}

// ---- I/O ----

ry::Frame RongYuanBoard::query(const ry::Frame &request, bool echo, const std::string &what)
{
    using Clock = std::chrono::steady_clock;
    const std::vector<std::uint8_t> req(request.begin(), request.end());
    for (int attempt = 0; attempt <= timing_.retries; ++attempt) {
        t_.setFeature(0, request);
        const auto sent = Clock::now();
        std::vector<std::uint8_t> previous;
        int same = 0;
        for (int r = 1;; ++r) {
            const auto a = t_.getFeature(0, ry::kFrameLen);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - sent).count();
            same = a == previous ? same + 1 : 1;
            previous = a;
            const bool answer = a.size() == ry::kFrameLen
                                && (lastWrite_.empty() || a != lastWrite_)  // the write before, still in the buffer
                                && (echo ? ry::echoes(a, request[0]) : a != req)  // else not answered yet
                                && same >= timing_.confirmReads
                                && (a != req || ms >= timing_.sameAsRequestMs);  // maybe not processed yet
            if (answer) {
                lastWrite_.clear();
                ry::Frame f{};
                std::copy(a.begin(), a.end(), f.begin());
                return f;
            }
            if (r >= timing_.reads && ms >= timing_.answerMs)
                break;
        }
    }
    throw Error("no response to command " + what);
}

void RongYuanBoard::send(const ry::Frame &frame, bool commit)
{
    sendThenWait(frame, commit ? timing_.commitDelayMs : timing_.writeDelayMs);
}

void RongYuanBoard::sendThenWait(const ry::Frame &frame, int delayMs)
{
    t_.setFeature(0, frame);
    lastWrite_.assign(frame.begin(), frame.end());
    pause(delayMs);
}

std::vector<ry::Frame> RongYuanBoard::readPages(const std::function<ry::Frame(int)> &request, int pages,
                                                const std::string &what)
{
    std::vector<ry::Frame> out;
    for (int p = 0; p < pages; ++p)
        out.push_back(query(request(p), false, what + " page " + std::to_string(p)));
    return out;
}

// ---- Profiles ----

int RongYuanBoard::profile()
{
    const auto p = ry::parseProfile(query(ry::frame(cmd::kGetProfile), true, "84"));
    if (!p)
        throw Error("unreadable answer to command 84");
    return activeProfile_ = *p;
}

int RongYuanBoard::activeProfile()
{
    return activeProfile_ >= 0 ? activeProfile_ : profile();
}

int RongYuanBoard::profileCount()
{
    return ry::kProfileCount;
}

void RongYuanBoard::setProfile(int index)
{
    if (index < 0 || index >= ry::kProfileCount)
        throw Error("no such profile: " + std::to_string(index + 1));
    // The board takes up to ~15 ms to load the new profile's tables (reads before that give the
    // old ones) and is busy up to 43 ms (a write sent then can be overwritten by the next request).
    activeProfile_ = -1;  // unknown until read back
    sendThenWait(ry::setProfile(index), timing_.profileDelayMs);
    if (const int back = profile(); back != index)
        throw Error("the keyboard stayed on profile " + std::to_string(back + 1));
}

std::optional<std::string> RongYuanBoard::profileName(int)
{
    return std::nullopt;
}

std::optional<std::string> RongYuanBoard::setProfileName(int, std::string_view)
{
    throw Error(model().name + " has no profile names");
}

// ---- Lighting ----

ry::Led RongYuanBoard::readLed()
{
    const auto l = ry::parseLed(query(ry::frame(cmd::kGetLed), true, "87"));
    if (!l)
        throw Error("unreadable answer to command 87");
    return *l;
}

Lighting RongYuanBoard::lighting()
{
    return toLighting(readLed());
}

void RongYuanBoard::setLighting(const Lighting &l)
{
    const int effect = l[Lighting::Effect];
    if (!model().effect(effect))
        throw Error("no effect " + std::to_string(effect) + " on " + model().name);
    if (l[Lighting::Brightness] > ry::kMaxBrightness || l[Lighting::Speed] > ry::kMaxSpeed)
        throw Error("brightness and speed go from 0 to 4 on " + model().name);
    ry::Led w = readLed();
    w.mode = u8(effect);
    w.speed = l[Lighting::Speed];
    w.brightness = l[Lighting::Brightness];
    w.colourMode = nibbleFor(effect, l.rainbow());
    w.rgb = {l[Lighting::Red], l[Lighting::Green], l[Lighting::Blue]};
    if (effect == ry::kModeUserPicture)
        w.direction = kUserpicSlot;
    send(ry::setLed(w), true);
    if (toLighting(readLed()) != toLighting(w))
        throw Error("the keyboard kept other lighting than the one sent");
}

void RongYuanBoard::setEffect(int effect)
{
    if (!model().effect(effect))
        throw Error("no effect " + std::to_string(effect) + " on " + model().name);
    ry::Led w = readLed();
    const bool rainbow = rainbowNibble(w.mode, w.colourMode);
    w.mode = u8(effect);
    w.colourMode = nibbleFor(effect, rainbow);
    if (effect == ry::kModeUserPicture)
        w.direction = kUserpicSlot;
    send(ry::setLed(w), true);
    if (readLed().mode != effect)
        throw Error("the keyboard kept another effect");
}

// ---- Device ----

std::uint16_t RongYuanBoard::firmwareVersion()
{
    const auto d = ry::parseDeviceInfo(query(ry::frame(cmd::kGetDeviceInfo), true, "8f"));
    if (!d)
        throw Error("unreadable answer to command 8f");
    firmware_ = d->firmware;
    return d->firmware;
}

namespace {

std::uint16_t &sleepTime(ry::SleepTimes &t, BaseSetting s)
{
    switch (s) {
    case BaseSetting::IdleSleepBt: return t.idleBt;
    case BaseSetting::IdleSleep24g: return t.idle24g;
    case BaseSetting::DeepSleepBt: return t.deepBt;
    case BaseSetting::DeepSleep24g: return t.deep24g;
    default: throw Error("not a sleep time");
    }
}

bool isSleepTime(BaseSetting s)
{
    return s == BaseSetting::IdleSleepBt || s == BaseSetting::IdleSleep24g || s == BaseSetting::DeepSleepBt
           || s == BaseSetting::DeepSleep24g;
}

bool isKbOption(BaseSetting s)
{
    return s == BaseSetting::WasdSwap || s == BaseSetting::AntiMistouch || s == BaseSetting::RtStability;
}

// The set command, for errors.
std::string baseCommand(BaseSetting s)
{
    if (s == BaseSetting::PollingRate)
        return "03";
    if (s == BaseSetting::Debounce)
        return "06";
    return isKbOption(s) ? "09" : "11";
}

}  // namespace

ry::KbOptions RongYuanBoard::readKbOptions()
{
    const auto o = ry::parseKbOptions(query(ry::frame(cmd::kGetKbOptions), true, "89"));
    if (!o)
        throw Error("unreadable answer to command 89");
    return *o;
}

ry::SleepTimes RongYuanBoard::readSleep()
{
    const auto t = ry::parseSleep(query(ry::frame(cmd::kGetSleep), true, "91"));
    if (!t)
        throw Error("unreadable answer to command 91");
    return *t;
}

int RongYuanBoard::readBaseSetting(BaseSetting setting)
{
    switch (setting) {
    case BaseSetting::PollingRate: {
        const auto hz = ry::parsePollingRate(query(ry::frame(cmd::kGetPollingRate), true, "83"));
        const int code = hz ? model().pollingRateCode(*hz) : -1;
        if (code < 0)
            throw Error("unreadable answer to command 83");
        return code;
    }
    case BaseSetting::Debounce: {
        const auto ms = ry::parseDebounce(query(ry::frame(cmd::kGetDebounce), true, "86"));
        if (!ms)
            throw Error("unreadable answer to command 86");
        return *ms;
    }
    case BaseSetting::WasdSwap: return readKbOptions().wasdSwap;
    case BaseSetting::AntiMistouch: return readKbOptions().antiMistouch;
    case BaseSetting::RtStability: return readKbOptions().rtStability;
    default: {
        auto t = readSleep();
        return sleepTime(t, setting);
    }
    }
}

BaseFunctions RongYuanBoard::baseFunctions()
{
    BaseFunctions b;
    b.pollingRate = u8(readBaseSetting(BaseSetting::PollingRate));
    b.debounce = readBaseSetting(BaseSetting::Debounce);
    const auto o = readKbOptions();
    b.wasdSwap = o.wasdSwap;
    b.antiMistouch = o.antiMistouch;
    b.rtStability = o.rtStability;
    const auto t = readSleep();
    b.idleSleepBt = t.idleBt;
    b.idleSleep24g = t.idle24g;
    b.deepSleepBt = t.deepBt;
    b.deepSleep24g = t.deep24g;
    return b;
}

int RongYuanBoard::setBaseSetting(BaseSetting setting, int value)
{
    if (!model().has(setting))
        throw Error(model().name + " has no such setting");
    const std::string what = baseCommand(setting);
    if (value < 0 || value > model().baseSettingMax(setting))
        throw Error("value " + std::to_string(value) + " out of range for command " + what);
    // Every one of them commits: the polling rate restarts the board, the others are stored.
    if (setting == BaseSetting::PollingRate) {
        send(ry::setPollingRate(model().pollingRateHz(value)), true);
    } else if (setting == BaseSetting::Debounce) {
        send(ry::setDebounce(value), true);
    } else if (isKbOption(setting)) {
        ry::KbOptions o = readKbOptions();
        if (setting == BaseSetting::WasdSwap)
            o.wasdSwap = value != 0;
        else if (setting == BaseSetting::AntiMistouch)
            o.antiMistouch = value != 0;
        else
            o.rtStability = u8(value);
        send(ry::setKbOptions(o), true);
    } else if (isSleepTime(setting)) {
        ry::SleepTimes t = readSleep();
        sleepTime(t, setting) = std::uint16_t(value);
        send(ry::setSleep(t), true);
    }
    const int back = readBaseSetting(setting);
    if (back != value)
        throw Error("the keyboard kept " + std::to_string(back) + " after command " + what);
    return back;
}

// ---- Keymap ----

std::array<Config, ry::kKeymatrixPages * ry::kKeysPerPage> RongYuanBoard::readConfigs(int store, int profile)
{
    const auto pages = readPages(
        [&](int p) { return store == kFnStore ? ry::getFn(kFnSystem, profile, p) : ry::getKeymatrix(profile, store, p); },
        ry::kKeymatrixPages, store == kFnStore ? "90" : "8a");
    std::array<Config, ry::kKeymatrixPages * ry::kKeysPerPage> out{};
    for (int p = 0; p < ry::kKeymatrixPages; ++p) {
        const auto c = ry::parseConfigs(pages[std::size_t(p)]);
        std::copy(c.begin(), c.end(), out.begin() + p * ry::kKeysPerPage);
    }
    return out;
}

Config RongYuanBoard::readConfig(int store, int profile, int index)
{
    const int page = index / ry::kKeysPerPage;
    const auto f = store == kFnStore ? ry::getFn(kFnSystem, profile, page) : ry::getKeymatrix(profile, store, page);
    return ry::parseConfigs(query(f, false, store == kFnStore ? "90" : "8a"))[std::size_t(index % ry::kKeysPerPage)];
}

void RongYuanBoard::writeConfig(int store, int profile, int index, const Config &c, bool commit)
{
    if (store == kFnStore)
        send(ry::setFnKey(kFnSystem, profile, index, c), true);  // no commit flag: assume it saves
    else
        send(ry::setKey(profile, index, store, c, commit), commit);
}

// A config as an Action; a macro bound "repeat count" (kind 0) takes its count from the slot.
Action RongYuanBoard::toBoardAction(const Config &c, int)
{
    std::vector<ry::RyMacro> macros;
    if (c[0] == ry::config::kMacro && c[1] == 0 && c[2] < ry::kMacroSlots) {
        macros.resize(c[2] + 1u);
        if (auto m = readSlot(c[2]))
            macros[c[2]] = *m;
    }
    const auto a = ry::toAction(c, macros);
    return a ? *a : rawAction(c);
}

std::vector<std::pair<std::uint16_t, Action>> RongYuanBoard::readLayer(int layer)
{
    const int store = storeOf(layer), p = activeProfile();
    auto configs = readConfigs(store, p);
    if (store == kFnStore && std::count(configs.begin(), configs.end(), Config{})) {
        const auto base = readConfigs(0, p);  // transparent Fn entries: what Default does
        for (std::size_t i = 0; i < configs.size(); ++i)
            if (configs[i] == Config{})
                configs[i] = base[i];
    }
    std::map<int, ry::RyMacro> slots;  // read once each
    std::vector<std::pair<std::uint16_t, Action>> out;
    for (auto id : keyReadOrder()) {
        const Config &c = configs[std::size_t(indexOf(id))];
        std::vector<ry::RyMacro> macros;
        if (c[0] == ry::config::kMacro && c[1] == 0 && c[2] < ry::kMacroSlots) {
            if (!slots.count(c[2]))
                slots[c[2]] = readSlot(c[2]).value_or(ry::RyMacro{});
            macros.resize(c[2] + 1u);
            macros[c[2]] = slots[c[2]];
        }
        const auto a = ry::toAction(c, macros);
        out.emplace_back(id, a ? *a : rawAction(c));
    }
    return out;
}

Action RongYuanBoard::readKey(int layer, std::uint16_t key)
{
    const int store = storeOf(layer), index = indexOf(key), p = activeProfile();
    Config c = readConfig(store, p, index);
    if (store == kFnStore && c == Config{})
        c = readConfig(0, p, index);  // transparent: what Default does
    return toBoardAction(c, layer);
}

Action RongYuanBoard::setKey(int layer, std::uint16_t key, const Action &action)
{
    const int store = storeOf(layer), index = indexOf(key);
    auto config = rawConfig(action);
    if (!config)
        config = ry::toConfig(action);
    if (!config)
        throw Error("no such action on " + model().name + ": " + actionHex(action));
    const int p = activeProfile();
    // On Fn: what the key does when its entry is empty (Default's config), and the entry now.
    std::optional<Config> base, now;
    if (store == kFnStore) {
        base = readConfig(0, p, index);
        now = readConfig(store, p, index);
        // Default's action keeps an empty entry empty, and empties one that is empty at the
        // factory; an explicit copy of Default stays explicit (a read-then-write changes nothing).
        if (*config == *base && (*now == Config{} || factoryConfig(1, index) == Config{}))
            config = Config{};
        else if (*config == Config{})
            throw Error(model().name + "'s Fn layer can't leave a key unbound: an empty Fn key does what it does on Default");
    }
    if (const auto b = macroBinding(action); b && b->loop == MacroLoop::Times) {
        ry::RyMacro m = readSlot(b->index).value_or(ry::RyMacro{});
        if (m.repeat != b->count) {
            m.repeat = std::uint16_t(b->count);
            writeSlot(b->index, m);
        }
    }
    if (now && *now == *config)  // nothing to write
        return toBoardAction(*now == Config{} ? *base : *now, layer);
    writeConfig(store, p, index, *config, true);
    const Config back = readConfig(store, p, index);
    const Config does = base && back == Config{} ? *base : back;
    if (back != *config)
        throw Error("the keyboard kept " + actionHex(toBoardAction(does, layer)) + " instead of " + actionHex(action));
    return toBoardAction(does, layer);
}

Config RongYuanBoard::factoryConfig(int layer, int index)
{
    const std::span<const Entry> table = layer == 0 ? std::span<const Entry>(kFactoryLayer0) : std::span<const Entry>(kFactoryFn);
    for (const auto &e : table)
        if (e.index == index)
            return e.config;
    return Config{};
}

Action RongYuanBoard::factoryAction(int layer, std::uint16_t key)
{
    const int index = indexOf(key);
    storeOf(layer);  // throws for a layer the board doesn't have
    Config c = factoryConfig(layer, index);
    if (layer == 1 && c == Config{})
        c = factoryConfig(0, index);  // transparent: Default's factory action
    const auto a = ry::toAction(c);
    return a ? *a : rawAction(c);
}

std::vector<std::pair<std::uint16_t, Action>> RongYuanBoard::resetLayer(int layer)
{
    const int store = storeOf(layer), p = activeProfile();
    const auto current = readConfigs(store, p);
    std::vector<int> differ;
    for (int i = 0; i < ry::kMatrixSize; ++i)
        if (current[std::size_t(i)] != factoryConfig(layer, i))
            differ.push_back(i);
    for (std::size_t n = 0; n < differ.size(); ++n)
        writeConfig(store, p, differ[n], factoryConfig(layer, differ[n]), n + 1 == differ.size());
    return readLayer(layer);
}

// ---- Travel ----

std::vector<std::uint16_t> RongYuanBoard::readU16(std::uint8_t sub)
{
    const auto pages = readPages([&](int p) { return ry::getMagnetism(sub, p); }, ry::magnetismPages(sub), "e5");
    auto v = ry::parseU16Table(pages);
    v.resize(ry::kMatrixSize, 0);
    return v;
}

std::vector<std::uint8_t> RongYuanBoard::readU8(std::uint8_t sub)
{
    const auto pages = readPages([&](int p) { return ry::getMagnetism(sub, p); }, ry::magnetismPages(sub), "e5");
    auto v = ry::parseU8Table(pages);
    v.resize(ry::kMatrixSize, 0);
    return v;
}

RongYuanBoard::Magnetism RongYuanBoard::readMagnetism()
{
    Magnetism m;
    m.press = readU16(mag::kPress);
    m.lift = readU16(mag::kLift);
    m.rtPress = readU16(mag::kRtPress);
    m.rtLift = readU16(mag::kRtLift);
    m.bottomDead = readU16(mag::kBottomDead);
    m.topDead.assign(std::size_t(ry::kMatrixSize), 0);  // `fb` isn't a setting on ours: never read
    m.mode = readU8(mag::kKeyMode);
    return m;
}

std::uint16_t RongYuanBoard::unitsFromBoard(std::uint16_t raw)
{
    if (!firmware_)
        firmwareVersion();
    return ry::toMagnetarUnits(raw, ry::unitsPerMm(*firmware_));
}

std::uint16_t RongYuanBoard::unitsToBoard(std::uint16_t units)
{
    if (!firmware_)
        firmwareVersion();
    return ry::toBoardUnits(units, ry::unitsPerMm(*firmware_));
}

void RongYuanBoard::writeMagnetism(
    const std::vector<std::pair<std::uint8_t, std::pair<int, std::vector<std::uint8_t>>>> &writes)
{
    for (std::size_t n = 0; n < writes.size(); ++n) {
        const bool last = n + 1 == writes.size();
        send(ry::setMagnetismKey(writes[n].first, writes[n].second.first, writes[n].second.second, last), last);
    }
}

std::vector<KeyTravel> RongYuanBoard::readTravel(std::span<const std::uint16_t> keys)
{
    std::vector<int> index;
    for (auto id : keys)
        index.push_back(indexOf(id));
    const Magnetism m = readMagnetism();
    std::vector<KeyTravel> out;
    for (std::size_t k = 0; k < keys.size(); ++k) {
        const auto i = std::size_t(index[k]);
        ry::KeyMagnetism km;
        km.press = unitsFromBoard(m.press[i]);
        km.lift = unitsFromBoard(m.lift[i]);
        km.rtPress = unitsFromBoard(m.rtPress[i]);
        km.rtLift = unitsFromBoard(m.rtLift[i]);
        km.topDead = unitsFromBoard(m.topDead[i]);
        km.bottomDead = unitsFromBoard(m.bottomDead[i]);
        km.mode = m.mode[i];
        out.push_back(ry::toTravel(keys[k], km));
    }
    return out;
}

std::vector<KeyTravel> RongYuanBoard::setTravel(TravelPart part, std::span<const KeyTravel> keys)
{
    std::vector<std::uint16_t> ids;
    for (const auto &t : keys) {
        if (const auto problem = travelProblem(t, part); !problem.empty())
            throw Error(problem);
        if (part == TravelPart::DeadZones && t.deadZones && t.deadTop != 0)
            throw Error("this keyboard has no top dead zone");
        indexOf(t.key);
        ids.push_back(t.key);
    }
    const Magnetism m = readMagnetism();
    std::vector<std::pair<std::uint8_t, std::pair<int, std::vector<std::uint8_t>>>> writes;
    std::vector<KeyTravel> expected;
    auto put16 = [&](std::uint8_t sub, int i, std::uint16_t now, std::uint16_t want) {
        if (unitsToBoard(want) != now)
            writes.push_back({sub, {i, le16(unitsToBoard(want))}});
    };
    for (const auto &t : keys) {
        const int i = indexOf(t.key);
        const auto at = std::size_t(i);
        ry::KeyMagnetism cur;
        cur.press = unitsFromBoard(m.press[at]);
        cur.lift = unitsFromBoard(m.lift[at]);
        cur.rtPress = unitsFromBoard(m.rtPress[at]);
        cur.rtLift = unitsFromBoard(m.rtLift[at]);
        cur.topDead = unitsFromBoard(m.topDead[at]);
        cur.bottomDead = unitsFromBoard(m.bottomDead[at]);
        cur.mode = m.mode[at];
        const ry::KeyMagnetism next = ry::fromTravel(t, cur);
        ry::KeyMagnetism want = cur;  // only this part's fields change
        switch (part) {
        case TravelPart::Actuation:
            want.press = next.press;
            want.lift = next.lift;
            put16(mag::kPress, i, m.press[at], want.press);
            put16(mag::kLift, i, m.lift[at], want.lift);
            break;
        case TravelPart::RapidTrigger:
            want.mode = next.mode;
            want.rtPress = next.rtPress;
            want.rtLift = next.rtLift;
            put16(mag::kRtPress, i, m.rtPress[at], want.rtPress);
            put16(mag::kRtLift, i, m.rtLift[at], want.rtLift);
            if (want.mode != cur.mode)
                writes.push_back({mag::kKeyMode, {i, {want.mode}}});
            break;
        case TravelPart::DeadZones:
            want.topDead = next.topDead;
            want.bottomDead = next.bottomDead;
            put16(mag::kBottomDead, i, m.bottomDead[at], want.bottomDead);
            break;
        }
        expected.push_back(ry::toTravel(t.key, want));
    }
    writeMagnetism(writes);
    auto back = readTravel(ids);
    for (std::size_t k = 0; k < back.size(); ++k)
        if (!samePart(back[k], expected[k], part))
            throw Error("the keyboard kept other travel values on key " + std::to_string(back[k].key));
    return back;
}

// ---- Per-key colours ----

std::vector<std::uint8_t> RongYuanBoard::readUserpic()
{
    const auto pages = readPages([](int b) { return ry::getUserpic(kUserpicSlot, b); }, ry::kUserpicBlocks, "8c");
    return ry::joinUserpic(pages);
}

std::vector<KeyColor> RongYuanBoard::readColors(std::span<const std::uint16_t> keys)
{
    std::vector<int> index;
    for (auto id : keys)
        index.push_back(indexOf(id));
    const auto pic = readUserpic();
    std::vector<KeyColor> out;
    for (std::size_t k = 0; k < keys.size(); ++k) {
        const auto at = std::size_t(index[k]) * 3;
        out.push_back({keys[k], {pic[at], pic[at + 1], pic[at + 2]}});
    }
    return out;
}

std::vector<KeyColor> RongYuanBoard::setColors(std::span<const KeyColor> keys)
{
    std::vector<std::uint16_t> ids;
    for (const auto &c : keys) {
        indexOf(c.key);
        ids.push_back(c.key);
    }
    auto pic = readUserpic();
    for (const auto &c : keys)
        std::copy(c.rgb.begin(), c.rgb.end(), pic.begin() + std::ptrdiff_t(indexOf(c.key)) * 3);
    const auto frames = ry::setUserpic(kUserpicSlot, pic);
    for (std::size_t n = 0; n < frames.size(); ++n)
        send(frames[n], n + 1 == frames.size());
    auto back = readColors(ids);
    for (std::size_t k = 0; k < back.size(); ++k)
        if (back[k] != keys[k])
            throw Error("the keyboard kept another colour on key " + std::to_string(back[k].key));
    return back;
}

// ---- Advanced keys ----

std::vector<AdvancedKey> RongYuanBoard::advancedFrom(const std::vector<std::uint8_t> &modes,
                                                     const std::vector<std::uint8_t> &partners,
                                                     std::span<const std::uint16_t> only)
{
    auto wanted = [&](std::uint16_t id) { return only.empty() || std::find(only.begin(), only.end(), id) != only.end(); };
    auto isDks = [&](int i) { return (modes[std::size_t(i)] & 0x07) == kModeDks; };
    std::vector<AdvancedKey> out;
    std::vector<std::uint16_t> trigger, press;
    std::map<std::pair<int, int>, ry::Frame> configPages;  // (layer, page)
    std::vector<ry::Frame> rows;
    int p = -1;
    for (auto id : keyReadOrder()) {
        if (std::any_of(out.begin(), out.end(), [&](const AdvancedKey &a) { return covers(a, id); }))
            continue;
        const int i = indexOf(id);
        if (isDks(i)) {
            if (!wanted(id))
                continue;
            if (trigger.empty()) {
                trigger = readU16(mag::kDksTravel);
                press = readU16(mag::kPress);
                rows = readPages([](int pg) { return ry::getMagnetism(mag::kDksRowsGet, pg); },
                                 ry::magnetismPages(mag::kDksRowsGet), "e5");
                p = activeProfile();
            }
            ry::RyDks d;
            d.trigger = unitsFromBoard(trigger[std::size_t(i)]);
            d.actuation = unitsFromBoard(press[std::size_t(i)]);
            d.rows = ry::dksRows(rows, i);
            for (int l = 0; l < ry::kKeymatrixLayers; ++l) {
                const int page = i / ry::kKeysPerPage;
                if (!configPages.count({l, page}))
                    configPages[{l, page}] = query(ry::getKeymatrix(p, l, page), false, "8a");
                d.configs[std::size_t(l)] = ry::parseConfigs(configPages[{l, page}])[std::size_t(i % ry::kKeysPerPage)];
            }
            const auto a = ry::toAdvanced(id, d);
            if (!a)
                throw Error("unreadable advanced key on key " + std::to_string(id));
            out.push_back(*a);
            continue;
        }
        const int partner = partners[std::size_t(i)];
        if (partner == ry::kSnapTapNone || partner == i || partner >= ry::kMatrixSize ||
            partners[std::size_t(partner)] != i || isDks(partner))
            continue;
        const auto partnerId = ry::keyIdAt(partner);
        if (!partnerId || (!wanted(id) && !wanted(*partnerId)))
            continue;
        out.push_back(ry::snapTapAsSocd(id, *partnerId));
    }
    return out;
}

std::vector<std::uint16_t> RongYuanBoard::advancedKeyList()
{
    const auto modes = readU8(mag::kKeyMode), partners = readU8(mag::kSnapTap);
    std::vector<std::uint16_t> ids;
    for (auto id : keyReadOrder()) {
        const int i = indexOf(id);
        const int partner = partners[std::size_t(i)];
        const bool dks = (modes[std::size_t(i)] & 0x07) == kModeDks;
        const bool pair = partner != ry::kSnapTapNone && partner != i && partner < ry::kMatrixSize &&
                          partners[std::size_t(partner)] == i && ry::keyIdAt(partner) &&
                          (modes[std::size_t(partner)] & 0x07) != kModeDks;
        if (dks || pair)
            ids.push_back(id);
    }
    return ids;
}

AdvancedKey RongYuanBoard::readAdvanced(std::uint16_t key)
{
    indexOf(key);
    const std::uint16_t only[] = {key};
    const auto found = advancedFrom(readU8(mag::kKeyMode), readU8(mag::kSnapTap), only);
    for (const auto &a : found)
        if (covers(a, key))
            return a;
    return makeAdvanced(AdvancedType::None, key);
}

std::vector<AdvancedKey> RongYuanBoard::readAdvancedKeys()
{
    return advancedFrom(readU8(mag::kKeyMode), readU8(mag::kSnapTap), {});
}

void RongYuanBoard::clearKeys(std::span<const std::uint16_t> keys, const std::vector<AdvancedKey> &current)
{
    std::vector<const AdvancedKey *> held;
    for (auto key : keys)
        for (const auto &a : current)
            if (covers(a, key) && std::find(held.begin(), held.end(), &a) == held.end())
                held.push_back(&a);
    if (held.empty())
        return;
    const auto modes = readU8(mag::kKeyMode);
    std::vector<std::pair<std::uint8_t, std::pair<int, std::vector<std::uint8_t>>>> writes;
    std::vector<int> dksKeys;
    for (const auto *a : held) {
        if (a->type == AdvancedType::Dks) {
            const int i = indexOf(a->key);
            writes.push_back({mag::kKeyMode, {i, {u8(modes[std::size_t(i)] & ry::kRapidTrigger)}}});
            dksKeys.push_back(i);
        } else {
            for (auto id : advancedKeyIds(*a))
                writes.push_back({mag::kSnapTap, {indexOf(id), {ry::kSnapTapNone}}});
        }
    }
    writeMagnetism(writes);
    if (dksKeys.empty())
        return;
    const int p = activeProfile();
    for (std::size_t n = 0; n < dksKeys.size(); ++n)
        writeConfig(1, p, dksKeys[n], Config{}, n + 1 == dksKeys.size());
}

std::vector<AdvancedKey> RongYuanBoard::setAdvanced(const AdvancedKey &a)
{
    return setAdvanced(std::span<const AdvancedKey>(&a, 1));
}

std::vector<AdvancedKey> RongYuanBoard::setAdvanced(std::span<const AdvancedKey> records)
{
    std::vector<std::uint16_t> ids;
    for (const auto &a : records) {
        if (!model().has(a.type))
            throw Error("key " + std::to_string(a.key) + ": " + model().name + " has no such advanced key");
        if (const auto problem = advancedProblem(a); !problem.empty())
            throw Error(problem);
        if (a.type == AdvancedType::Dks && !ry::toRyDks(a))
            throw Error("key " + std::to_string(a.key) + ": " + model().name +
                        "'s DKS has two points (depths 1 and 4, 2 and 3 equal) and its own row patterns");
        if (a.type == AdvancedType::Socd && a.mode != SocdMode::LastInput)
            throw Error("key " + std::to_string(a.key) + ": " + model().name + "'s SOCD (Snap Tap) only lets the last input win");
        for (auto id : advancedKeyIds(a)) {
            indexOf(id);
            if (std::find(ids.begin(), ids.end(), id) != ids.end())
                throw Error("two advanced keys on key " + std::to_string(id));
            ids.push_back(id);
        }
    }
    if (records.empty())
        return readAdvancedKeys();
    clearKeys(ids, readAdvancedKeys());

    std::vector<AdvancedKey> expected;
    for (const auto &a : records) {
        if (a.type == AdvancedType::Socd) {
            writeMagnetism({{mag::kSnapTap, {indexOf(a.key), {u8(indexOf(a.key2))}}},
                            {mag::kSnapTap, {indexOf(a.key2), {u8(indexOf(a.key))}}}});
            expected.push_back(a);
            continue;
        }
        // DKS, in the order monsgeek-akko-linux's set_dks_config sends it.
        ry::RyDks d = *ry::toRyDks(a);
        const int i = indexOf(a.key);
        const auto at = std::size_t(i);
        const auto press = readU16(mag::kPress), lift = readU16(mag::kLift);
        const auto modes = readU8(mag::kKeyMode);
        std::vector<std::pair<std::uint8_t, std::pair<int, std::vector<std::uint8_t>>>> writes;
        const std::uint16_t actuation = unitsToBoard(d.actuation);
        if (actuation != press[at]) {
            writes.push_back({mag::kPress, {i, le16(actuation)}});
            if (lift[at] == press[at])
                writes.push_back({mag::kLift, {i, le16(actuation)}});
        }
        writes.push_back({mag::kKeyMode, {i, {u8((modes[at] & ry::kRapidTrigger) | kModeDks)}}});
        writeMagnetism(writes);
        writeMagnetism({{mag::kDksTravel, {i, le16(unitsToBoard(d.trigger))}}, {mag::kDksRowsSet, {i, std::vector<std::uint8_t>(d.rows.begin(), d.rows.end())}}});
        const int p = activeProfile();
        if (a.rows[0].action == kNoAction)
            d.configs[0] = readConfig(0, p, i);  // a DKS key's layer 0 is also its normal output
        for (int l = 0; l < ry::kKeymatrixLayers; ++l)
            writeConfig(l, p, i, d.configs[std::size_t(l)], l + 1 == ry::kKeymatrixLayers);
        const auto e = ry::toAdvanced(a.key, d);
        if (!e)
            throw Error("key " + std::to_string(a.key) + ": its own action can't be shown in a DKS row");
        expected.push_back(*e);
    }

    auto after = readAdvancedKeys();
    for (const auto &e : expected) {
        const auto back = std::find_if(after.begin(), after.end(), [&](const AdvancedKey &b) { return covers(b, e.key); });
        bool same = back != after.end() && back->type == e.type;
        if (same && e.type == AdvancedType::Socd) {
            const std::set<std::uint16_t> want{e.key, e.key2}, got{back->key, back->key2};
            same = want == got;
        } else if (same) {
            same = *back == e;
        }
        if (!same)
            throw Error("the keyboard kept another advanced key on key " + std::to_string(e.key));
    }
    return after;
}

std::vector<AdvancedKey> RongYuanBoard::clearAdvanced(std::uint16_t key)
{
    return clearAdvanced(std::span<const std::uint16_t>(&key, 1));
}

std::vector<AdvancedKey> RongYuanBoard::clearAdvanced(std::span<const std::uint16_t> keys)
{
    for (auto key : keys)
        indexOf(key);
    clearKeys(keys, readAdvancedKeys());
    auto after = readAdvancedKeys();
    for (auto key : keys)
        if (std::any_of(after.begin(), after.end(), [&](const AdvancedKey &b) { return covers(b, key); }))
            throw Error("the keyboard kept the advanced key on key " + std::to_string(key));
    return after;
}

// ---- Macros ----

std::optional<ry::RyMacro> RongYuanBoard::readSlot(int slot)
{
    const auto requests = ry::getMacro(slot);
    std::vector<std::uint8_t> bytes;
    for (const auto &r : requests) {
        const auto page = query(r, false, "8b");
        bytes.insert(bytes.end(), page.begin(), page.end());
        if (macroComplete(bytes))
            break;
    }
    if (std::all_of(bytes.begin(), bytes.end(), [](std::uint8_t v) { return v == 0xff; }))
        return std::nullopt;
    return ry::decodeMacro(bytes);
}

std::vector<std::optional<ry::RyMacro>> RongYuanBoard::readSlots()
{
    std::vector<std::optional<ry::RyMacro>> out;
    for (int s = 0; s < ry::kMacroSlots; ++s)
        out.push_back(readSlot(s));
    return out;
}

void RongYuanBoard::writeSlot(int slot, const ry::RyMacro &m)
{
    // The firmware checks none of these (monsgeek-akko-linux, docs/PROTOCOL.md, Firmware
    // Limits): slot 0-15, chunk index 0-9, 514 bytes at most.
    const auto frames = ry::setMacro(slot, m);
    const std::size_t bytes = std::max(ry::encodeMacro(m).size(), ry::kMacroPage);
    if (slot < 0 || slot >= ry::kMacroSlots || frames.size() > 10 || bytes > 514)
        throw Error("macro " + std::to_string(slot + 1) + " is past what the board can take");
    for (std::size_t n = 0; n < frames.size(); ++n)
        send(frames[n], n + 1 == frames.size());
}

void RongYuanBoard::applyNames(std::vector<Macro> &macros) const
{
    if (namesFile_.empty())
        return;
    std::ifstream in(namesFile_);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::size_t slot = 0;
        std::string steps, name;
        if (!(words >> slot >> steps) || words.get() != ' ' || !std::getline(words, name))
            continue;
        if (slot < macros.size() && fingerprint(macros[slot]) == steps)
            macros[slot].name = name;
    }
}

void RongYuanBoard::storeNames(const std::vector<Macro> &macros) const
{
    if (namesFile_.empty())
        return;
    const std::filesystem::path file(namesFile_);
    const auto temp = std::filesystem::path(namesFile_ + ".tmp");
    std::error_code ec;
    if (file.has_parent_path())
        std::filesystem::create_directories(file.parent_path(), ec);
    {
        std::ofstream out(temp, std::ios::trunc);
        for (std::size_t i = 0; i < macros.size(); ++i)
            if (!macros[i].name.empty())
                out << i << ' ' << fingerprint(macros[i]) << ' ' << macros[i].name << '\n';
        out.flush();
        if (!out)
            throw Error("couldn't write the macro names to " + temp.string());
    }
    std::filesystem::rename(temp, file, ec);
    if (ec)
        throw Error("couldn't write the macro names to " + namesFile_ + ": " + ec.message());
}

std::vector<Macro> RongYuanBoard::readMacros()
{
    const auto slots = readSlots();
    std::size_t used = 0;
    for (std::size_t s = 0; s < slots.size(); ++s)
        if (inUse(slots[s]))
            used = s + 1;
    std::vector<Macro> out;
    for (std::size_t s = 0; s < used; ++s)
        out.push_back(slots[s] ? ry::toMacro(*slots[s]) : Macro{});
    applyNames(out);
    return out;
}

std::vector<Macro> RongYuanBoard::writeMacros(std::span<const Macro> macros)
{
    if (macros.size() > std::size_t(ry::kMacroSlots))
        throw Error(model().name + " holds " + std::to_string(ry::kMacroSlots) + " macros");
    std::vector<ry::RyMacro> want;
    for (std::size_t i = 0; i < macros.size(); ++i) {
        const auto m = ry::toRyMacro(macros[i], 1);
        if (!m)
            throw Error("macro " + std::to_string(i + 1) + ": " + model().name + "'s macros hold key steps only");
        ry::encodeMacro(*m);  // throws for a step without a key or past 256 bytes
        want.push_back(*m);
    }
    const auto current = readSlots();
    std::vector<Macro> expected;
    for (int s = 0; s < ry::kMacroSlots; ++s) {
        const auto &cur = current[std::size_t(s)];
        ry::RyMacro next;
        if (std::size_t(s) < want.size()) {
            next = want[std::size_t(s)];
            next.repeat = cur && cur->repeat ? cur->repeat : 1;  // keys bound "Times n" keep n
            expected.push_back(ry::toMacro(next));
        } else if (!inUse(cur)) {
            continue;
        } else {
            next = ry::RyMacro{0, {}};
        }
        if (!cur || ry::encodeMacro(*cur) != ry::encodeMacro(next))
            writeSlot(s, next);
    }
    auto back = readMacros();
    if (!sameSteps(back, expected))
        throw Error("the keyboard kept other macros than the ones sent");
    for (std::size_t i = 0; i < back.size(); ++i)
        back[i].name = macros[i].name;
    storeNames(back);
    return back;
}

RongYuanBoard::MacroDeletion RongYuanBoard::deleteMacro(int index)
{
    auto slots = readSlots();
    const auto macros = readMacros();
    if (index < 0 || index >= int(macros.size()))
        throw Error("no such macro: " + std::to_string(index + 1));
    using Layers = std::array<std::vector<std::pair<std::uint16_t, Action>>, 2>;
    const Layers layers{readLayer(0), readLayer(1)};
    // Transparent Fn keys follow their Default key: rebinding that one is enough.
    const int active = activeProfile();
    const auto fn = readConfigs(kFnStore, active);

    MacroDeletion out;
    // Keys bound to the removed macro are unbound, keys bound to a later one follow it down.
    auto rebind = [&](int profile, const Layers &on, const decltype(fn) &fnOn, bool removed, bool lowered) {
        for (int l = 0; l < 2; ++l)
            for (const auto &[key, action] : on[std::size_t(l)]) {
                const auto b = macroBinding(action);
                if (!b || b->index < index || (b->index == index ? !removed : !lowered))
                    continue;
                if (l == 1 && fnOn[std::size_t(indexOf(key))] == Config{})
                    continue;
                Action next = kUnbound;
                if (b->index != index) {
                    auto down = *b;
                    --down.index;
                    next = macroAction(down);
                }
                out.keys.push_back({l, key, setKey(l, key, next), profile});
            }
    };
    rebind(-1, layers, fn, true, false);
    // Slots index.. move down one with their repeat counts; the last one used is emptied.
    const int used = int(macros.size());
    for (int s = index; s < used; ++s) {
        const ry::RyMacro next = s + 1 < used ? slots[std::size_t(s + 1)].value_or(ry::RyMacro{}) : ry::RyMacro{0, {}};
        const auto &cur = slots[std::size_t(s)];
        if (!cur || ry::encodeMacro(*cur) != ry::encodeMacro(next))
            writeSlot(s, next);
    }
    out.macros = readMacros();
    std::vector<Macro> expected(macros);
    expected.erase(expected.begin() + index);
    if (!sameSteps(out.macros, expected))
        throw Error("the keyboard kept other macros than the ones sent");
    for (std::size_t i = 0; i < out.macros.size(); ++i)
        out.macros[i].name = expected[i].name;
    storeNames(out.macros);
    rebind(-1, layers, fn, false, true);
    // The macros are the same on every profile: so are the slots the other profiles' keys play.
    // Their tables are reached by switching to them (04), as the connect read does, then back.
    try {
        for (int q = 0; q < ry::kProfileCount; ++q) {
            if (q == active)
                continue;
            setProfile(q);
            const Layers on{readLayer(0), readLayer(1)};
            rebind(q, on, readConfigs(kFnStore, q), true, true);
        }
    } catch (...) {
        try {
            setProfile(active);
        } catch (const std::exception &) {
        }
        throw;
    }
    if (activeProfile() != active)
        setProfile(active);
    return out;
}

// ---- Calibration ----

std::vector<KeyCalibration> RongYuanBoard::readCalibration(std::span<const std::uint16_t> keys)
{
    std::vector<KeyCalibration> out;
    for (auto id : keys) {
        indexOf(id);
        const bool done = std::find(calibrated_.begin(), calibrated_.end(), id) != calibrated_.end();
        out.push_back({id, ry::kCalibrated, std::uint16_t(done ? 1 : 0)});
    }
    return out;
}

void RongYuanBoard::calibrate(const std::function<bool()> &keepGoing,
                              const std::function<void(std::span<const CalibrationSample>)> &onSamples)
{
    constexpr int kSlice = 50;
    auto wait = [&](int ms) {
        for (int left = ms; left > 0 && keepGoing(); left -= kSlice)
            pause(std::min(left, kSlice));
    };
    try {
        send(ry::calibrateRest(true), false);
        wait(timing_.restCalibrationMs);
    } catch (...) {
        try {
            send(ry::calibrateRest(false), true);
        } catch (...) {
        }
        throw;
    }
    send(ry::calibrateRest(false), true);
    if (!keepGoing())
        return;

    std::vector<std::uint16_t> reached;
    try {
        send(ry::calibrateBottom(true), false);
        std::vector<std::uint16_t> last(ry::kMatrixSize, 0);
        while (keepGoing()) {
            const auto progress = readU16(mag::kCalibration);
            std::vector<CalibrationSample> samples;
            for (const auto &k : ry::keyPositions()) {
                const std::uint16_t v = std::min(progress[k.index], ry::kCalibrated);
                if (v >= ry::kCalibrated && std::find(reached.begin(), reached.end(), k.id) == reached.end())
                    reached.push_back(k.id);
                if (v == last[k.index])
                    continue;
                last[k.index] = v;
                const auto lowest = std::uint16_t(ry::kCalibrated - v);
                samples.push_back({k.id, lowest, lowest, false});
            }
            if (!samples.empty())
                onSamples(samples);
            wait(timing_.calibrationPollMs);
        }
    } catch (...) {
        try {
            send(ry::calibrateBottom(false), true);
        } catch (...) {
        }
        throw;
    }
    send(ry::calibrateBottom(false), true);
    calibrated_ = reached;
}

// ---- Live lighting ----

void RongYuanBoard::streamMural(const std::function<bool()> &, const std::function<bool(std::vector<KeyColor> &)> &)
{
    throw Error(model().name + " has no live per-key colours");
}

void RongYuanBoard::streamBands(const std::function<bool()> &keepGoing,
                                const std::function<bool(std::array<std::uint8_t, 16> &)> &nextBands,
                                BandsHold *hold)
{
    using clock = std::chrono::steady_clock;
    BandsHold once;  // without a hold, this call starts and ends the stream
    BandsHold &h = hold ? *hold : once;
    const ry::Led before = readLed();
    if (!musicMode(before.mode)) {
        const ry::Frame back = ry::setLed(before);
        h.restore.assign(back.begin(), back.end());
        send(ry::setMusicMode(ry::kModeMusicBars, 0, before.brightness), true);
    } else if (!h.held) {
        h.restore.clear();  // a music effect already on: kept, nothing to put back
    }
    h.held = true;
    auto restore = [&] {
        if (!hold)
            endBands(h);
    };
    try {
        std::array<std::uint8_t, ry::kMusicBands> bands{};
        auto next = clock::now();
        while (keepGoing()) {
            nextBands(bands);  // unchanged or not, the bands go out every tick
            const auto f = ry::musicBands(bands);
            t_.setFeature(0, f);
            lastWrite_.assign(f.begin(), f.end());
            next += std::chrono::milliseconds(timing_.bandsGapMs);
            const auto now = clock::now();
            if (next > now)
                std::this_thread::sleep_until(next);
            else
                next = now;
        }
    } catch (...) {
        try {
            endBands(h);
        } catch (...) {
        }
        throw;
    }
    restore();
}

void RongYuanBoard::endBands(BandsHold &hold)
{
    const BandsHold h = std::exchange(hold, {});
    if (h.restore.size() != ry::kFrameLen)
        return;
    ry::Frame back{};
    std::copy(h.restore.begin(), h.restore.end(), back.begin());
    send(back, true);
}

}  // namespace akko
