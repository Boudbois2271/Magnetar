// SPDX-License-Identifier: GPL-3.0-or-later
// The older TAC75 HE codec (core/rongyuan_*): every write builder byte for byte, the decoders
// against our board's read-only answers (fixtures/rongyuan-reads.txt), and round trips.
#include "frame.h"
#include "rongyuan_map.h"
#include "rongyuan_protocol.h"

#include <QtTest>

#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

// Inside akko::ry, so Frame and KeyPosition are the RongYuan ones, not akko::Frame and
// akko::KeyPosition.
namespace akko::ry {

namespace {

struct Exchange {
    Frame request{}, answer{};
};

Frame hexFrame(const std::string &text)
{
    Frame f{};
    std::istringstream in(text);
    std::string byte;
    std::size_t i = 0;
    while (in >> byte && i < f.size())
        f[i++] = static_cast<std::uint8_t>(std::stoul(byte, nullptr, 16));
    return f;
}

// "## label", then "> request" and "< answer", 64 bytes each.
const std::map<std::string, Exchange> &reads()
{
    static const std::map<std::string, Exchange> all = [] {
        std::map<std::string, Exchange> out;
        std::ifstream in(FIXTURES_DIR "/rongyuan-reads.txt");
        std::string line, label;
        while (std::getline(in, line)) {
            if (line.rfind("## ", 0) == 0)
                label = line.substr(3);
            else if (line.rfind("> ", 0) == 0)
                out[label].request = hexFrame(line.substr(2));
            else if (line.rfind("< ", 0) == 0)
                out[label].answer = hexFrame(line.substr(2));
        }
        return out;
    }();
    return all;
}

const Exchange &read(const std::string &label)
{
    const auto it = reads().find(label);
    if (it == reads().end())
        throw std::runtime_error("no fixture " + label);
    return it->second;
}

// The answers to a paged read, pages 0..n-1, labelled "<prefix> p<n>".
std::vector<Frame> pages(const std::string &prefix, int n)
{
    std::vector<Frame> out;
    for (int p = 0; p < n; ++p)
        out.push_back(read(prefix + " p" + std::to_string(p)).answer);
    return out;
}

// Every config of a keymatrix layer or Fn table, by matrix index.
std::vector<Config> allConfigs(const std::string &prefix)
{
    std::vector<Config> out;
    for (const auto &page : pages(prefix, kKeymatrixPages))
        for (const auto &c : parseConfigs(page))
            out.push_back(c);
    return out;
}

Frame bytes(std::initializer_list<int> head)
{
    Frame f{};
    std::size_t i = 0;
    for (int v : head)
        f[i++] = static_cast<std::uint8_t>(v);
    return f;
}

bool bit7Ok(const Frame &f)
{
    unsigned sum = 0;
    for (int i = 0; i < 8; ++i)
        sum += f[i];
    return (sum & 0xff) == 0xff;
}

std::string hex(std::span<const std::uint8_t> b)
{
    std::string s;
    char buf[4];
    for (auto v : b) {
        std::snprintf(buf, sizeof buf, "%02x ", v);
        s += buf;
    }
    return s;
}

#define COMPARE_FRAME(actual, expected) QCOMPARE(QString::fromStdString(hex(actual)), QString::fromStdString(hex(expected)))

}  // namespace

class RongyuanTests : public QObject {
    Q_OBJECT

private slots:
    void fixturesLoad()
    {
        QCOMPARE(int(reads().size()), 44);
    }

    // ---- Frames ----

    void everyRequestHasItsChecksum()
    {
        for (const auto &[label, x] : reads()) {
            QVERIFY2(bit7Ok(x.request), label.c_str());
            const Frame rebuilt = frame(x.request[0], std::span(x.request).subspan(1, 6));
            COMPARE_FRAME(rebuilt, x.request);
        }
    }

    void bit8Checksum()
    {
        const Frame f = frame(0x07, std::array<std::uint8_t, 7>{1, 2, 4, 7, 0xff, 0xff, 0xff}, Checksum::Bit8);
        unsigned sum = 0;
        for (int i = 0; i < 9; ++i)
            sum += f[i];
        QCOMPARE(sum & 0xff, 0xffu);
        QCOMPARE(f[7], 0xff);
        QCOMPARE(checksum(f, Checksum::None), 0xff);
    }

    void frameWithDataLayout()
    {
        const std::uint8_t h[] = {1, 2, 3, 4, 5, 6};
        const std::uint8_t d[] = {0xaa, 0xbb};
        const Frame f = frameWithData(0x0a, h, d);
        COMPARE_FRAME(f, bytes({0x0a, 1, 2, 3, 4, 5, 6, 0xff - ((0x0a + 21) & 0xff), 0xaa, 0xbb}));
    }

    void echoAndUnchanged()
    {
        for (const char *label : {"GET 80", "GET 84", "GET 83", "GET 86", "GET 89"}) {
            const auto &x = read(label);
            QVERIFY2(unchanged(x.request, x.answer), label);
        }
        const auto &info = read("GET 8f");
        QVERIFY(echoes(info.answer, cmd::kGetDeviceInfo));
        QVERIFY(!unchanged(info.request, info.answer));
        // A paged read overwrites the whole frame: no echo.
        QVERIFY(!echoes(read("GET_FN sys0 p0").answer, cmd::kGetFn));
        // The sleep answer keeps the request's checksum at byte 7: the board answers in place.
        QCOMPARE(read("GET 91").answer[7], read("GET 91").request[7]);
    }

    // ---- Device info, profile, settings on our board ----

    void deviceInfo()
    {
        const auto d = parseDeviceInfo(read("GET 8f").answer);
        QVERIFY(d);
        QCOMPARE(d->deviceId, kDeviceIdTac75He);
        QCOMPARE(d->firmware, std::uint16_t(0x0502));
        QCOMPARE(unitsPerMm(d->firmware), 200);
        QCOMPARE(unitsPerMm(0x0407), 100);
        QCOMPARE(unitsPerMm(0x0207), 10);
        QVERIFY(!parseDeviceInfo(read("GET 80").answer));
        COMPARE_FRAME(frame(cmd::kGetDeviceInfo), read("GET 8f").request);
    }

    void echoedSettingsReadAsZero()
    {
        QCOMPARE(parseProfile(read("GET 84").answer), std::optional<int>(0));
        QCOMPARE(parsePollingRate(read("GET 83").answer), std::optional<int>(8000));
        QCOMPARE(parseDebounce(read("GET 86").answer), std::optional<int>(0));
        QCOMPARE(parseKbOptions(read("GET 89").answer), std::optional<KbOptions>(KbOptions{}));
        QVERIFY(!parseProfile(read("GET 83").answer));
    }

    void profile()
    {
        COMPARE_FRAME(setProfile(2), bytes({0x04, 0x02, 0, 0, 0, 0, 0, 0xf9}));
        QVERIFY_THROWS_EXCEPTION(Error, setProfile(4));
        QVERIFY_THROWS_EXCEPTION(Error, setProfile(-1));
        QVERIFY(!parseProfile(bytes({0x84, 0x04})));
        QCOMPARE(parseProfile(bytes({0x84, 0x03})), std::optional<int>(3));
    }

    void sleep()
    {
        const auto s = parseSleep(read("GET 91").answer);
        QVERIFY(s);
        QCOMPARE(*s, (SleepTimes{120, 120, 900, 600}));
        const Frame f = setSleep(*s);
        COMPARE_FRAME(f, bytes({0x11, 0, 0, 0, 0, 0, 0, 0xee, 0x78, 0x00, 0x78, 0x00, 0x84, 0x03, 0x58, 0x02}));
        Frame answer = f;
        answer[0] = cmd::kGetSleep;
        QCOMPARE(parseSleep(answer), s);
    }

    void kbOptions()
    {
        const KbOptions o{1, 1, true, 3, true};
        COMPARE_FRAME(setKbOptions(o), bytes({0x09, 1, 1, 1, 3, 1, 0, 0xef}));
        Frame answer = setKbOptions(o);
        answer[0] = cmd::kGetKbOptions;
        QCOMPARE(parseKbOptions(answer), std::optional<KbOptions>(o));
        // Clamped on the way out, an unknown stored level reads as off.
        QCOMPARE(setKbOptions({0, 0, false, 9, false})[4], 5);
        QCOMPARE(parseKbOptions(bytes({0x89, 0, 0, 0, 7, 0}))->rtStability, 0);
    }

    void pollingAndDebounce()
    {
        QCOMPARE(int(pollingRates().size()), 7);
        COMPARE_FRAME(setPollingRate(1000), bytes({0x03, 0, 3, 0, 0, 0, 0, 0xf9}));
        COMPARE_FRAME(setPollingRate(8000), bytes({0x03, 0, 0, 0, 0, 0, 0, 0xfc}));
        QVERIFY_THROWS_EXCEPTION(Error, setPollingRate(600));
        QCOMPARE(parsePollingRate(bytes({0x83, 0, 6})), std::optional<int>(125));
        QVERIFY(!parsePollingRate(bytes({0x83, 0, 7})));
        COMPARE_FRAME(setDebounce(5), bytes({0x06, 5, 0, 0, 0, 0, 0, 0xf4}));
        QVERIFY_THROWS_EXCEPTION(Error, setDebounce(51));
        QCOMPARE(parseDebounce(bytes({0x86, 12})), std::optional<int>(12));
    }

    void calibration()
    {
        COMPARE_FRAME(calibrateRest(true), bytes({0x1c, 1, 0, 0, 0, 0, 0, 0xe2}));
        COMPARE_FRAME(calibrateRest(false), bytes({0x1c, 0, 0, 0, 0, 0, 0, 0xe3}));
        COMPARE_FRAME(calibrateBottom(true), bytes({0x1e, 1, 0, 0, 0, 0, 0, 0xe0}));
        COMPARE_FRAME(calibrateBottom(false), bytes({0x1e, 0, 0, 0, 0, 0, 0, 0xe1}));
        COMPARE_FRAME(getMagnetism(mag::kCalibration, 1), bytes({0xe5, 0xfe, 1, 1, 0, 0, 0, 0x1a}));
    }

    // ---- Lighting ----

    void led()
    {
        const auto l = parseLed(read("GET 87").answer);
        QVERIFY(l);
        QCOMPARE(*l, (Led{1, 2, 4, 0, 7, {0xff, 0xff, 0xff}}));
        COMPARE_FRAME(frame(cmd::kGetLed), read("GET 87").request);

        // Speed inverted on the wire, Bit8 checksum, option = direction << 4 | colour mode.
        const Led wave{4, 4, 3, 2, 8, {0x10, 0x20, 0x30}};
        const Frame f = setLed(wave);
        const unsigned sum = 0x07 + 4 + 0 + 3 + 0x28 + 0x10 + 0x20 + 0x30;
        COMPARE_FRAME(f, bytes({0x07, 4, 0, 3, 0x28, 0x10, 0x20, 0x30, int(0xff - (sum & 0xff))}));
        Frame answer = f;
        answer[0] = cmd::kGetLed;
        QCOMPARE(parseLed(answer), std::optional<Led>(wave));
        QCOMPARE(setLed({1, 9, 9, 0, 7, {}})[3], 4);  // clamped
    }

    void sideLed()
    {
        const auto l = parseSideLed(read("GET 88").answer);
        QVERIFY(l);
        QCOMPARE(*l, (Led{1, 3, 4, 0, 8, {0xff, 0xff, 0xff}}));  // speed not inverted
        const Frame f = setSideLed(*l);
        QCOMPARE(f[0], 0x08);
        QCOMPARE(f[2], 3);
        QVERIFY(!parseSideLed(read("GET 87").answer));
    }

    void effectTable()
    {
        QCOMPARE(int(effects().size()), 26);
        for (std::size_t i = 0; i < effects().size(); ++i)
            QCOMPARE(int(effects()[i].mode), int(i));
        QCOMPARE(QString(effects()[kModeUserPicture].name), QString("User Picture"));
        QCOMPARE(QString(effects()[kModeMusicBars].name), QString("Music Bars"));
    }

    void musicMode()
    {
        const Frame rainbow = setMusicMode(kModeMusicBars, 1, 3);
        QCOMPARE(rainbow[0], 0x07);
        QCOMPARE(rainbow[1], kModeMusicBars);
        QCOMPARE(rainbow[3], 3);
        QCOMPARE(rainbow[4], 0x18);
        const Frame solid = setMusicMode(kModeMusicPatterns, 2, 9, std::array<std::uint8_t, 3>{0xff, 0, 0x80});
        COMPARE_FRAME(std::span(solid).first(8), std::span<const std::uint8_t>(bytes({0x07, 20, 0, 4, 0x24, 0xff, 0, 0x80})).first(8));
        QVERIFY_THROWS_EXCEPTION(Error, setMusicMode(1, 0, 4));
        QVERIFY_THROWS_EXCEPTION(Error, setMusicMode(kModeMusicBars, 3, 4));

        const std::array<std::uint8_t, kMusicBands> bands{0, 1, 2, 3, 4, 5, 6, 7, 9, 0, 0, 0, 0, 0, 0, 0xff};
        const Frame f = musicBands(bands);
        COMPARE_FRAME(f, bytes({0x0d, 0, 0, 0, 0, 0, 0, 0xf2, 0, 1, 2, 3, 4, 5, 6, 6, 6, 0, 0, 0, 0, 0, 0, 6}));
    }

    void userPicture()
    {
        std::vector<std::uint8_t> rgb(kUserpicBytes);
        for (std::size_t i = 0; i < rgb.size(); ++i)
            rgb[i] = static_cast<std::uint8_t>(i);
        const auto frames = setUserpic(3, rgb);
        QCOMPARE(int(frames.size()), 7);
        for (int p = 0; p < 7; ++p) {
            const Frame &f = frames[p];
            const int len = p < 6 ? 56 : 378 - 6 * 56;
            QCOMPARE(f[0], 0x0c);
            QCOMPARE(f[1], 3);
            QCOMPARE(f[2], 0xff);
            QCOMPARE(int(f[3]), p);
            QCOMPARE(int(f[4]), len);
            QCOMPARE(int(f[5]), p == 6 ? 1 : 0);
            QVERIFY(bit7Ok(f));
            QVERIFY(std::equal(f.begin() + 8, f.begin() + 8 + len, rgb.begin() + 56 * p));
        }
        QVERIFY_THROWS_EXCEPTION(Error, setUserpic(5, rgb));
        rgb.push_back(0);
        QVERIFY_THROWS_EXCEPTION(Error, setUserpic(0, rgb));

        COMPARE_FRAME(getUserpic(1, 5), bytes({0x8c, 1, 0xff, 5, 0, 0, 0, 0x6e}));
        std::vector<Frame> answers(kUserpicBlocks);
        for (int b = 0; b < kUserpicBlocks; ++b)
            for (int i = 0; i < 64; ++i)
                answers[b][i] = static_cast<std::uint8_t>(b * 64 + i);
        const auto joined = joinUserpic(answers);
        QCOMPARE(joined.size(), kUserpicBytes);
        QCOMPARE(joined[377], std::uint8_t(377 & 0xff));
    }

    // ---- Keymatrix, Fn table, key positions ----

    void keymatrixRequests()
    {
        for (int p = 0; p < kKeymatrixPages; ++p) {
            COMPARE_FRAME(getKeymatrix(0, 0, p), read("GET_KEYMATRIX l0 p" + std::to_string(p)).request);
            COMPARE_FRAME(getFn(0, 0, p), read("GET_FN sys0 p" + std::to_string(p)).request);
        }
        COMPARE_FRAME(getKeymatrix(0, 1, 0), read("GET_KEYMATRIX l1 p0").request);
        QVERIFY_THROWS_EXCEPTION(Error, getKeymatrix(0, 4, 0));
        QVERIFY_THROWS_EXCEPTION(Error, getFn(2, 0, 0));
    }

    void keymatrixWrites()
    {
        // Ctrl+C on profile 1, key 9 (A), layer 0, committed.
        COMPARE_FRAME(setKey(1, 9, 0, {0x00, 0xe0, 0x06, 0x00}, true),
                      bytes({0x0a, 1, 9, 0, 0, 1, 0, 0xea, 0x00, 0xe0, 0x06, 0x00}));
        COMPARE_FRAME(setKey(0, 125, 3, {0x03, 0x00, 0xe9, 0x00}, false),
                      bytes({0x0a, 0, 125, 0, 0, 0, 3, 0x75, 0x03, 0x00, 0xe9, 0x00}));
        COMPARE_FRAME(setFnKey(1, 2, 33, {0x08, 0x00, 0x04, 0x01}),
                      bytes({0x10, 1, 2, 33, 0, 0, 0, 0xcb, 0x08, 0x00, 0x04, 0x01}));
        QVERIFY_THROWS_EXCEPTION(Error, setKey(0, 126, 0, {}, false));
        QVERIFY_THROWS_EXCEPTION(Error, setFnKey(0, 4, 0, {}));
    }

    void layerZeroMatchesThePositionTable()
    {
        const auto configs = allConfigs("GET_KEYMATRIX l0");
        QCOMPARE(int(configs.size()), 128);
        std::set<int> known;
        for (const auto &k : keyPositions()) {
            known.insert(k.index);
            const Config expected = k.usage ? Config{0x00, 0x00, k.usage, 0x00} : Config{0x0a, 0x01, 0x00, 0x00};
            QVERIFY2(configs[k.index] == expected, k.name);
            QCOMPARE(keyIdAt(k.index), std::optional<std::uint16_t>(k.id));
            QCOMPARE(matrixIndex(k.id), std::optional<int>(k.index));
        }
        QCOMPARE(int(known.size()), kKeyCount);
        // The ISO keys hold \ and the non-US #; the other unused positions are empty.
        QVERIFY((configs[kIsoBackslashIndex] == Config{0x00, 0x00, 0x64, 0x00}));
        QVERIFY((configs[kIsoHashIndex] == Config{0x00, 0x00, 0x32, 0x00}));
        for (int i = 0; i < 128; ++i)
            if (!known.count(i) && i != kIsoBackslashIndex && i != kIsoHashIndex)
                QVERIFY2(configs[i] == Config{}, std::to_string(i).c_str());
        QVERIFY(!keyIdAt(11));
        QVERIFY(!matrixIndex(0x00));
        // Magnetar's key IDs all appear once.
        std::set<std::uint16_t> ids;
        for (const auto &p : layout())
            ids.insert(p.id);
        for (const auto &k : keyPositions())
            QVERIFY(ids.count(k.id));
    }

    void alternateLayerIsEmpty()
    {
        for (const auto &c : parseConfigs(read("GET_KEYMATRIX l1 p0").answer))
            QVERIFY(c == Config{});
    }

    void fnTable()
    {
        const auto fn = allConfigs("GET_FN sys0");
        auto at = [&](const char *name) {
            for (const auto &k : keyPositions())
                if (std::string(k.name) == name)
                    return fn[k.index];
            throw std::runtime_error(name);
        };
        auto action = [&](const char *name) { return toAction(at(name)); };
        QCOMPARE(action("Esc"), std::optional<Action>(keyAction(0x35)));
        QCOMPARE(action("F1"), std::optional<Action>(consumerAction(0x194)));
        QCOMPARE(action("F2"), std::optional<Action>(consumerAction(0x18a)));
        QCOMPARE(action("F6"), std::optional<Action>(consumerAction(0xcd)));
        QCOMPARE(action("M"), std::optional<Action>(consumerAction(0xe2)));
        QCOMPARE(action("Backspace"), std::optional<Action>(keyAction(0x4c)));
        QCOMPARE(action("G"), std::optional<Action>(Action{0x09, 0, 0, 0}));
        QCOMPARE(action("K"), std::optional<Action>(Action{0x09, 0, 0, 3}));
        QCOMPARE(action("Up"), std::optional<Action>(lightingAction(LightingTarget::Brightness, LightingStep::Increase)));
        QCOMPARE(action("Down"), std::optional<Action>(lightingAction(LightingTarget::Brightness, LightingStep::Decrease)));
        QCOMPARE(action("="), std::optional<Action>(lightingAction(LightingTarget::Speed, LightingStep::Increase)));
        QCOMPARE(action("-"), std::optional<Action>(lightingAction(LightingTarget::Speed, LightingStep::Decrease)));
        QCOMPARE(action("Right"), std::optional<Action>(lightingAction(LightingTarget::Direction, LightingStep::Increase)));
        QCOMPARE(action("Left"), std::optional<Action>(lightingAction(LightingTarget::Direction, LightingStep::Decrease)));
        QCOMPARE(action("\\"), std::optional<Action>(lightingAction(LightingTarget::Colour, LightingStep::Cycle)));
        // Board functions Magnetar has no action for.
        QVERIFY((at("`") == Config{0x0a, 0x02, 0x00, 0x00}));
        QVERIFY(!action("`"));
        QVERIFY(!action("LWin"));   // [0a 03] Win lock
        QVERIFY(!action("W"));      // [0a 0a] WASD swap
        QVERIFY(!action("Home"));   // [0d 01 04 00] an effect
        // An empty entry falls through.
        QCOMPARE(action("Q"), std::optional<Action>(kUnbound));
    }

    // ---- Configs ↔ actions ----

    void configsToActions()
    {
        QCOMPARE(toAction({0x00, 0x00, 0x04, 0x00}), std::optional<Action>(keyAction(0x04)));
        QCOMPARE(toAction({0x00, 0xe0, 0x06, 0x00}), std::optional<Action>(Action{0x00, 0x01, 0x06, 0x00}));
        QCOMPARE(toAction({0x00, 0xe0, 0xe1, 0x00}), std::optional<Action>(Action{0x00, 0x03, 0x00, 0x00}));
        QCOMPARE(toAction({0x00, 0x04, 0x05, 0x06}), std::nullopt);  // three keys: no Magnetar combo
        QCOMPARE(toAction({0x01, 0x00, 0x02, 0x00}), std::optional<Action>(mouseAction(2)));
        QCOMPARE(toAction({0x01, 0x00, 0x06, 0x00}), std::nullopt);
        QCOMPARE(toAction({0x08, 0x00, 0x01, 0x00}), std::nullopt);  // next profile
        QCOMPARE(toAction({0x0a, 0x01, 0x00, 0x00}), std::optional<Action>(layerAction(0)));
        QCOMPARE(toAction({0x0e, 0x01, 0x00, 0x00}), std::nullopt);
        QCOMPARE(toAction({0x00, 0x00, 0x00, 0x00}), std::optional<Action>(kUnbound));

        const RyMacro five{5, {}};
        const std::vector<RyMacro> macros{RyMacro{}, five};
        QCOMPARE(toAction({0x09, 0x00, 0x01, 0x00}, macros),
                 std::optional<Action>(macroAction({1, MacroLoop::Times, 5})));
        QCOMPARE(toAction({0x09, 0x00, 0x01, 0x00}), std::optional<Action>(macroAction({1, MacroLoop::Times, 1})));
        QCOMPARE(toAction({0x09, 0x01, 0x02, 0x00}), std::optional<Action>(macroAction({2, MacroLoop::UntilKeyPressed, 0})));
        QCOMPARE(toAction({0x09, 0x02, 0x0f, 0x00}), std::optional<Action>(macroAction({15, MacroLoop::WhileHeld, 0})));
        QCOMPARE(toAction({0x09, 0x03, 0x00, 0x00}), std::nullopt);
        QCOMPARE(toAction({0x09, 0x00, 0x10, 0x00}), std::nullopt);
    }

    void actionsToConfigs()
    {
        QCOMPARE(toConfig(keyAction(0x04)), std::optional<Config>(Config{0x00, 0x00, 0x04, 0x00}));
        QCOMPARE(toConfig(Action{0x00, 0x05, 0x06, 0x00}), std::optional<Config>(Config{0x00, 0xe0, 0xe2, 0x06}));
        QCOMPARE(toConfig(Action{0x00, 0x07, 0x06, 0x00}), std::nullopt);  // four usages
        QCOMPARE(toConfig(consumerAction(0x194)), std::optional<Config>(Config{0x03, 0x00, 0x94, 0x01}));
        QCOMPARE(toConfig(Action{0x09, 0, 0, 2}), std::optional<Config>(Config{0x08, 0x00, 0x04, 0x02}));
        QCOMPARE(toConfig(layerAction(1)), std::nullopt);  // Fn1
        QCOMPARE(toConfig(kUnbound), std::optional<Config>(Config{}));
        // Magnetar's effect keys are consumer usages: the board sends them like any other.
        QCOMPARE(toConfig(effectKeyAction(3)), std::optional<Config>(Config{0x03, 0x00, 0x0a, 0x00}));
        QCOMPARE(toConfig(lightingAction(LightingTarget::Effect, LightingStep::Cycle)), std::nullopt);
        QCOMPARE(toConfig(macroAction({4, MacroLoop::Times, 3})), std::optional<Config>(Config{0x09, 0x00, 0x04, 0x00}));
    }

    void configRoundTrips()
    {
        const Config configs[] = {
            {0x00, 0x00, 0x29, 0x00}, {0x00, 0xe0, 0x06, 0x00}, {0x00, 0xe0, 0xe1, 0x1b},
            {0x01, 0x00, 0x01, 0x00}, {0x01, 0x00, 0x05, 0x00}, {0x03, 0x00, 0xe9, 0x00},
            {0x03, 0x00, 0x23, 0x02}, {0x08, 0x00, 0x04, 0x03}, {0x09, 0x01, 0x07, 0x00},
            {0x09, 0x02, 0x00, 0x00}, {0x0a, 0x01, 0x00, 0x00}, {0x0d, 0x02, 0x01, 0x00},
            {0x0d, 0x03, 0x02, 0x00}, {0x0d, 0x05, 0x00, 0x02}, {0x0d, 0x05, 0x01, 0x00},
            {0x00, 0x00, 0x00, 0x00},
        };
        for (const auto &c : configs) {
            const auto a = toAction(c);
            QVERIFY2(a, hex(c).c_str());
            QCOMPARE(toConfig(*a), std::optional<Config>(c));
        }
    }

    // ---- Macros ----

    void macroRequestsFollowTheStrideBug()
    {
        COMPARE_FRAME(getMacro(0)[0], read("GET_MACRO m0 p0").request);
        COMPARE_FRAME(getMacro(4)[0], read("GET_MACRO m2 p0").request);  // read index 2 = slot 4
        const auto odd = getMacro(3);
        for (int i = 0; i < 4; ++i) {
            QCOMPARE(odd[i][1], 1);
            QCOMPARE(int(odd[i][2]), 4 + i);
            QVERIFY(bit7Ok(odd[i]));
        }
        QVERIFY_THROWS_EXCEPTION(Error, getMacro(16));
    }

    void macroOnOurBoard()
    {
        const RyMacro m = decodeMacro(read("GET_MACRO m0 p0").answer);
        QCOMPARE(m.repeat, std::uint16_t(5));
        const std::vector<MacroEvent> typed{
            {0x04, true, 30}, {0x04, false, 30}, {0x05, true, 30}, {0x05, false, 30},
            {0x06, true, 30}, {0x06, false, 30}, {0x2c, true, 30}, {0x2c, false, 30},
        };
        QCOMPARE(m.events, typed);
        // Back to bytes: the same 18 bytes and the end marker.
        const auto b = encodeMacro(m);
        QCOMPARE(int(b.size()), 20);
        QVERIFY(std::equal(b.begin(), b.end(), read("GET_MACRO m0 p0").answer.begin()));

        const RyMacro erased = decodeMacro(read("GET_MACRO m2 p0").answer);
        QCOMPARE(erased.repeat, std::uint16_t(0));
        QVERIFY(erased.events.empty());

        const Macro magnetar = toMacro(m);
        QCOMPARE(int(magnetar.steps.size()), 8);
        QCOMPARE(magnetar.steps[0], (MacroStep{true, 30, 0x04, kMacroKey}));
        QVERIFY(magnetar.name.empty());
        QCOMPARE(toRyMacro(magnetar, 5), std::optional<RyMacro>(m));
    }

    void macroEncoding()
    {
        const RyMacro m{2, {{0x04, true, 0}, {0x04, false, 127}, {0xe1, true, 128}, {0xe1, false, 1000}}};
        const std::vector<std::uint8_t> expected{0x02, 0x00, 0x04, 0x80, 0x00, 0x00, 0x04, 0x7f,
                                                 0xe1, 0x80, 0x80, 0x00, 0xe1, 0x00, 0xe8, 0x03, 0x00, 0x00};
        QCOMPARE(encodeMacro(m), expected);
        QCOMPARE(decodeMacro(expected), m);
        QVERIFY_THROWS_EXCEPTION(Error, encodeMacro(RyMacro{1, {{0x00, true, 10}}}));
        RyMacro tooLong{1, std::vector<MacroEvent>(127, {0x04, true, 10})};
        QVERIFY_THROWS_EXCEPTION(Error, encodeMacro(tooLong));
        tooLong.events.pop_back();
        QCOMPARE(int(encodeMacro(tooLong).size()), 256);

        Macro withMouse;
        withMouse.steps.push_back({true, 10, kMacroMouseLeft, kMacroMouse});
        QVERIFY(!toRyMacro(withMouse, 1));
    }

    void macroWrites()
    {
        const RyMacro shortOne{1, {{0x04, true, 10}, {0x04, false, 10}}};
        const auto one = setMacro(7, shortOne);
        QCOMPARE(int(one.size()), 1);
        QCOMPARE(one[0][1], 7);
        QCOMPARE(one[0][2], 0);   // page
        QCOMPARE(one[0][3], 56);  // padded to a full page
        QCOMPARE(one[0][4], 1);   // last
        QVERIFY(bit7Ok(one[0]));
        COMPARE_FRAME(std::span(one[0]).subspan(8, 8), std::span<const std::uint8_t>(bytes({0x01, 0x00, 0x04, 0x8a, 0x04, 0x0a, 0, 0})).first(8));

        const RyMacro longer{1, std::vector<MacroEvent>(40, {0x05, true, 20})};  // 2 + 80 + 2 = 84 bytes
        const auto two = setMacro(15, longer);
        QCOMPARE(int(two.size()), 2);
        QCOMPARE(two[0][3], 56);
        QCOMPARE(two[0][4], 0);
        QCOMPARE(two[1][2], 1);
        QCOMPARE(two[1][3], 28);
        QCOMPARE(two[1][4], 1);
        QVERIFY_THROWS_EXCEPTION(Error, setMacro(16, shortOne));
    }

    // ---- Magnetism ----

    void magnetismRequests()
    {
        for (const char *sub : {"00", "01", "06"})
            for (int p = 0; p < 4; ++p)
                COMPARE_FRAME(getMagnetism(std::uint8_t(std::stoi(sub, nullptr, 16)), p),
                              read(std::string("GET_MULTI_MAG s") + sub + " p" + std::to_string(p)).request);
        COMPARE_FRAME(getMagnetism(mag::kKeyMode, 1), read("GET_MULTI_MAG s07 p1").request);
        COMPARE_FRAME(getMagnetism(mag::kSnapTap, 0), read("GET_MULTI_MAG s09 p0").request);
        QCOMPARE(magnetismPages(mag::kPress), 4);
        QCOMPARE(magnetismPages(mag::kKeyMode), 2);
        QCOMPARE(magnetismPages(mag::kDksRowsGet), 8);
        QCOMPARE(magnetismValueSize(mag::kTopDead), 2);
        QCOMPARE(magnetismValueSize(mag::kModTapTime), 1);
    }

    void travelTablesOnOurBoard()
    {
        const auto press = parseU16Table(pages("GET_MULTI_MAG s00", 4));
        const auto lift = parseU16Table(pages("GET_MULTI_MAG s01", 4));
        const auto bottom = parseU16Table(pages("GET_MULTI_MAG s06", 4));
        const auto mode = parseU8Table(pages("GET_MULTI_MAG s07", 2));
        QCOMPARE(int(press.size()), kMatrixSize);
        QCOMPARE(int(mode.size()), kMatrixSize);
        for (const auto &k : keyPositions()) {
            QCOMPARE(press[k.index], std::uint16_t(360));  // 1.8 mm
            QCOMPARE(lift[k.index], std::uint16_t(360));
            QCOMPARE(bottom[k.index], std::uint16_t(60));  // 0.3 mm
            QCOMPARE(mode[k.index], std::uint8_t(0));
        }
        for (int iso : {kIsoBackslashIndex, kIsoHashIndex}) {
            QCOMPARE(press[iso], std::uint16_t(400));
            QCOMPARE(lift[iso], std::uint16_t(560));  // 2.8 mm at 0.005 mm: 5.6 mm at 0.01 is impossible
        }
        QCOMPARE(press[11], std::uint16_t(0));
        QCOMPARE(press[125], std::uint16_t(0));

        const auto partners = parseU8Table(pages("GET_MULTI_MAG s09", 2));
        for (int i = 3; i < kMatrixSize; ++i)
            QCOMPARE(partners[i], kSnapTapNone);

        // One key in Magnetar's terms.
        const KeyMagnetism esc{press[0], lift[0], 0, 0, 0, bottom[0], mode[0]};
        const KeyTravel t = toTravel(*keyIdAt(0), esc);
        QCOMPARE(t.key, std::uint16_t(0x01));
        QCOMPARE(t.actuation, std::uint16_t(360));
        QVERIFY(!t.rapidTrigger);
        QVERIFY(t.deadZones);
        QCOMPARE(t.deadBottom, std::uint16_t(60));
    }

    void magnetismWrites()
    {
        const std::uint8_t v[] = {0x68, 0x01};  // 360
        COMPARE_FRAME(setMagnetismKey(mag::kPress, 9, v, true),
                      bytes({0x65, 0x00, 0x00, 0x09, 0x01, 0, 0, 0x90, 0x68, 0x01}));
        COMPARE_FRAME(setMagnetismKey(mag::kKeyMode, 125, std::array<std::uint8_t, 1>{0x82}, false),
                      bytes({0x65, 0x07, 0x00, 0x7d, 0x00, 0, 0, 0x16, 0x82}));
        QVERIFY_THROWS_EXCEPTION(Error, setMagnetismKey(mag::kPress, 126, v, false));

        std::vector<std::uint8_t> table(kMatrixSize * 2);
        for (std::size_t i = 0; i < table.size(); ++i)
            table[i] = static_cast<std::uint8_t>(i);
        const auto frames = setMagnetismTable(mag::kLift, table);
        QCOMPARE(int(frames.size()), 5);  // 252 bytes in 56-byte pages
        for (int p = 0; p < 5; ++p) {
            QCOMPARE(frames[p][1], mag::kLift);
            QCOMPARE(frames[p][2], 1);
            QCOMPARE(int(frames[p][3]), p);
            QCOMPARE(int(frames[p][4]), p == 4 ? 1 : 0);
            QVERIFY(bit7Ok(frames[p]));
            QCOMPARE(int(frames[p][8]), 56 * p);
        }
        QCOMPARE(frames[4][8 + 27], std::uint8_t(251));
        QCOMPARE(frames[4][8 + 28], std::uint8_t(0));
        QVERIFY_THROWS_EXCEPTION(Error, setMagnetismTable(mag::kLift, std::span<const std::uint8_t>{}));
    }

    void travelRoundTrip()
    {
        const KeyMagnetism factory{360, 360, 0, 0, 0, 60, 0};
        KeyTravel t = toTravel(0x2b, factory);
        t.actuation = 200;
        t.rapidTrigger = true;
        t.press = 30;
        t.release = 40;
        const KeyMagnetism written = fromTravel(t, factory);
        QCOMPARE(written, (KeyMagnetism{200, 200, 30, 40, 0, 60, kRapidTrigger}));
        QCOMPARE(toTravel(0x2b, written), t);

        // A release point set apart stays; dead zones off are written as 0.
        const KeyMagnetism apart{360, 300, 0, 0, 20, 60, std::uint8_t(KeyMode::Dks)};
        KeyTravel u = toTravel(0x2b, apart);
        u.actuation = 100;
        u.deadZones = false;
        u.rapidTrigger = false;
        QCOMPARE(fromTravel(u, apart), (KeyMagnetism{100, 300, 0, 0, 0, 0, std::uint8_t(KeyMode::Dks)}));

        QCOMPARE(toMagnetarUnits(36, 100), std::uint16_t(72));
        QCOMPARE(toBoardUnits(72, 100), std::uint16_t(36));
        QCOMPARE(toMagnetarUnits(360, 200), std::uint16_t(360));
        QCOMPARE(toBoardUnits(360, 10), std::uint16_t(18));
    }

    // ---- DKS ----

    void dksRowBytes()
    {
        const std::array<DksAction, 4> p{DksAction::Once, DksAction::None, DksAction::UntilNext, DksAction::Across};
        QCOMPARE(dksRowByte(p), std::uint8_t(0b11'10'00'01));
        QCOMPARE(dksPhases(0xe1), p);
        for (int b = 0; b < 256; ++b)
            QCOMPARE(int(dksRowByte(dksPhases(std::uint8_t(b)))), b);

        // Row r of key k sits at r * 128 + k across the 8 pages.
        std::vector<Frame> answers(8);
        answers[0][5] = 0x11;
        answers[2][5] = 0x22;
        answers[4][5] = 0x33;
        answers[6][5] = 0x44;
        answers[7][63] = 0x55;
        QCOMPARE(dksRows(answers, 5), (std::array<std::uint8_t, 4>{0x11, 0x22, 0x33, 0x44}));
        QCOMPARE(dksRows(answers, 127)[3], 0x55);
    }

    void dksToAdvanced()
    {
        RyDks d;
        d.trigger = 100;
        d.actuation = 500;
        d.rows = {dksRowByte({DksAction::Once, DksAction::None, DksAction::None, DksAction::Once}),
                  dksRowByte({DksAction::None, DksAction::UntilNext, DksAction::None, DksAction::None}),
                  dksRowByte({DksAction::Across, DksAction::None, DksAction::None, DksAction::None}),
                  0};
        d.configs = {Config{0x00, 0x00, 0x04, 0x00}, Config{0x00, 0x00, 0xe1, 0x00}, Config{0x03, 0x00, 0xe9, 0x00}, Config{}};
        const auto a = toAdvanced(0x2b, d);
        QVERIFY(a);
        QCOMPARE(a->type, AdvancedType::Dks);
        QCOMPARE(a->key, std::uint16_t(0x2b));
        QCOMPARE(a->depths, (std::array<std::uint16_t, 4>{100, 500, 500, 100}));
        QCOMPARE(a->rows[0].action, keyAction(0x04));
        QCOMPARE(a->rows[0].stages, dksPatternStages({{0, 0}, {3, 3}}));
        QCOMPARE(a->rows[1].stages, dksStages({1, 2}));
        QCOMPARE(a->rows[2].stages, dksStages({0, 3}));
        QCOMPARE(a->rows[3].action, kNoAction);
        QCOMPARE(toRyDks(*a), std::optional<RyDks>(d));

        // No stage to end at, or a config Magnetar can't show.
        RyDks late = d;
        late.rows[0] = dksRowByte({DksAction::None, DksAction::None, DksAction::None, DksAction::UntilNext});
        QVERIFY(!toAdvanced(0x2b, late));
        late.rows[0] = dksRowByte({DksAction::None, DksAction::None, DksAction::Across, DksAction::None});
        QVERIFY(!toAdvanced(0x2b, late));
        RyDks odd = d;
        odd.configs[0] = {0x0e, 0x01, 0x00, 0x00};
        QVERIFY(!toAdvanced(0x2b, odd));

        // Four distinct depths don't fit the board's two points.
        AdvancedKey four = *a;
        four.depths = {100, 500, 400, 100};
        QVERIFY(!toRyDks(four));
        QVERIFY(!toRyDks(makeAdvanced(AdvancedType::Toggle, 0x2b)));
    }

    void snapTap()
    {
        const AdvancedKey s = snapTapAsSocd(0x2b, 0x2d);
        QCOMPARE(s.type, AdvancedType::Socd);
        QCOMPARE(s.key, std::uint16_t(0x2b));
        QCOMPARE(s.key2, std::uint16_t(0x2d));
        QCOMPARE(s.mode, SocdMode::LastInput);
    }

    // ---- Unsolicited reports ----

    void events()
    {
        using K = Event::Kind;
        auto ev = [](std::initializer_list<int> b) {
            std::vector<std::uint8_t> r(b.begin(), b.end());
            r.resize(31, 0);
            return parseEvent(r);
        };
        QCOMPARE(ev({0x05, 0x01, 0x02}), std::optional<Event>(Event{K::Profile, 2, 0}));
        QCOMPARE(ev({0x05, 0x00}), std::optional<Event>(Event{K::Wake, 0, 0}));
        QCOMPARE(ev({0x05, 0x00, 0x02}), std::optional<Event>(Event{K::Sleep, 2, 0}));
        QCOMPARE(ev({0x05, 0x03, 0x01, 0x01}), std::optional<Event>(Event{K::WinLock, 1, 0}));
        QCOMPARE(ev({0x05, 0x03, 0x08, 0x03}), std::optional<Event>(Event{K::WasdSwap, 1, 0}));
        QCOMPARE(ev({0x05, 0x03, 0x00, 0x03}), std::optional<Event>(Event{K::WasdSwap, 0, 0}));
        QCOMPARE(ev({0x05, 0x03, 0x01, 0x08}), std::optional<Event>(Event{K::FnLayer, 1, 0}));
        QCOMPARE(ev({0x05, 0x03, 0x00, 0x09}), std::optional<Event>(Event{K::LightsToggle, 0, 0}));
        QCOMPARE(ev({0x05, 0x04, 0x05}), std::optional<Event>(Event{K::Effect, 5, 0}));
        QCOMPARE(ev({0x05, 0x06, 0x03}), std::optional<Event>(Event{K::Brightness, 3, 0}));
        QCOMPARE(ev({0x05, 0x0b, 0x01}), std::optional<Event>(Event{K::SideColour, 1, 0}));
        QCOMPARE(ev({0x05, 0x0f, 0x01}), std::optional<Event>(Event{K::Saving, 1, 0}));
        QCOMPARE(ev({0x05, 0x1b, 0x68, 0x01, 0x09}), std::optional<Event>(Event{K::Depth, 9, 360}));
        QCOMPARE(ev({0x05, 0x7f})->kind, K::Other);
        QVERIFY(!ev({0x03, 0x01}));

        QCOMPARE(parseConsumer(std::array<std::uint8_t, 3>{0x03, 0xe9, 0x00}), std::optional<std::uint16_t>(0xe9));
        QCOMPARE(parseConsumer(std::array<std::uint8_t, 3>{0x03, 0x94, 0x01}), std::optional<std::uint16_t>(0x194));
        QVERIFY(!parseConsumer(std::array<std::uint8_t, 3>{0x05, 0x94, 0x01}));
    }
};

}  // namespace akko::ry

int runRongyuanTests(int argc, char **argv)
{
    akko::ry::RongyuanTests t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_rongyuan.moc"
