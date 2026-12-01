// SPDX-License-Identifier: GPL-3.0-or-later
// A pretend keyboard for tests: records every report written and answers from a script.
#pragma once

#include "frame.h"
#include "bytech_board.h"
#include "keymap.h"
#include "travel.h"
#include "transport.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <vector>

namespace akko::test {

using Bytes = std::vector<std::uint8_t>;

// A 64-byte input report answering cmd/sub with the given payload bytes.
inline Bytes reply(std::uint8_t cmd, std::uint8_t sub, std::initializer_list<std::uint8_t> payload = {})
{
    Bytes r(kReportLen, 0);
    r[0] = kReportId;
    r[1] = cmd;
    r[2] = sub;
    r[4] = 0x01;
    r[6] = static_cast<std::uint8_t>(payload.size());
    std::size_t i = 7;
    for (auto b : payload)
        r[i++] = b;
    return r;
}

class FakeTransport : public Transport {
public:
    // Called on every write with the report sent; returns what the keyboard "sends back".
    std::function<std::vector<Bytes>(const Bytes &)> respond;

    std::vector<Bytes> written;  // every report sent, report ID included
    std::deque<Bytes> pending;   // input not read yet
    int drains = 0;

    void drain() override
    {
        ++drains;
        pending.clear();
    }

    void write(std::span<const std::uint8_t> report) override
    {
        written.emplace_back(report.begin(), report.end());
        if (respond)
            for (auto &r : respond(written.back()))
                pending.push_back(std::move(r));
    }

    std::optional<Bytes> read(int) override
    {
        if (pending.empty())
            return std::nullopt;  // a timeout, without the wait
        Bytes r = std::move(pending.front());
        pending.pop_front();
        return r;
    }
};

// A pretend board that talks through feature reports (TransportKind::Feature): records every
// setFeature and answers getFeature from a script. Like a real device, a getFeature with
// nothing new ready reads the previous answer again, and zeros before the first one.
class FakeFeatureTransport : public Transport {
public:
    // Called on every setFeature with the report ID and the data sent; returns the answers the
    // device gets ready, read one per getFeature, in order.
    std::function<std::vector<Bytes>(std::uint8_t, const Bytes &)> respond;
    // getFeature calls after each setFeature that still read the previous answer (a read
    // made too early).
    int staleReads = 0;
    // Those early reads return the data just sent instead, as the RongYuan board does: it
    // answers in the request's own buffer, so a read before it gets to the request reads that.
    bool staleIsRequest = false;

    std::vector<std::pair<std::uint8_t, Bytes>> sent;  // every setFeature
    int gets = 0;                                      // getFeature calls
    std::deque<Bytes> ready;                           // answers not read yet
    Bytes last;                                        // what getFeature returns while nothing is ready

    void drain() override {}
    void write(std::span<const std::uint8_t>) override { throw Error("this board has no output reports"); }
    std::optional<Bytes> read(int) override { return std::nullopt; }

    void setFeature(std::uint8_t reportId, std::span<const std::uint8_t> data) override
    {
        sent.emplace_back(reportId, Bytes(data.begin(), data.end()));
        early_ = staleReads;
        if (respond)
            for (auto &r : respond(reportId, sent.back().second))
                ready.push_back(std::move(r));
    }

    Bytes getFeature(std::uint8_t, std::size_t length) override
    {
        ++gets;
        if (early_ > 0) {
            --early_;
            if (staleIsRequest && !sent.empty()) {
                Bytes out = sent.back().second;
                out.resize(length, 0);
                return out;
            }
        } else if (!ready.empty()) {
            last = std::move(ready.front());
            ready.pop_front();
        }
        Bytes out = last;
        out.resize(length, 0);
        return out;
    }

private:
    int early_ = 0;
};

// A keyboard that echoes writes and answers reads from a small state, like the real one.
struct FakeKeyboard {
    std::uint8_t profile = 0;
    std::uint8_t profileCount = 3;
    bool silentProfileCount = false;  // never answers 82 0f
    std::array<std::uint8_t, 7> lighting{0x02, 0x00, 0x00, 0xff, 0x00, 20, 0x04};
    std::map<std::uint16_t, Action> keymap[kLayerCount];  // starts as the factory keymap
    std::map<std::uint8_t, std::uint8_t> base{{0x15, 0}, {0x17, 0}, {0x18, 1}, {0x19, 1}};  // 04/84 xx, stock
    bool ignoreBaseWrites = false;  // echoes 04 xx but keeps the old value
    bool ignoreKeyWrites = false;                          // echoes 03 LL but keeps the old action
    std::map<std::uint16_t, KeyTravel> travel;  // starts as read in akko-capture2.txt
    bool ignoreTravelWrites = false;            // echoes 13/16/19 but keeps the old values
    std::map<std::uint16_t, std::array<std::uint8_t, 3>> colors;  // Custom effect, all black at first
    bool ignoreColorWrites = false;                               // echoes 06 00 but keeps the old colours
    // Advanced keys: key → (type, payload as written). A SOCD pair is stored on both keys.
    std::map<std::uint16_t, std::pair<std::uint8_t, Bytes>> advanced;
    bool ignoreAdvancedWrites = false;  // echoes 12 00 but keeps the old records
    bool listPacketsRepeat = false;     // 92 00 list packets 1.. answer packet 0's IDs again
    Bytes macros;                       // the macro blob, empty = no macros (reads ff ff)
    bool ignoreMacroWrites = false;     // echoes 05 00 but keeps the old blob
    Bytes macroIncoming;                // 05 00 packets gathered until the last one
    // Profile names (1a/9a PP): each profile's 56-byte area, all ff (stock) at first. A write
    // only overwrites the start, as on the board.
    std::array<std::array<std::uint8_t, 56>, 8> profileNames = [] {
        std::array<std::array<std::uint8_t, 56>, 8> a;
        for (auto &n : a)
            n.fill(0xFF);
        return a;
    }();
    bool ignoreProfileNameWrites = false;  // echoes 1a PP but keeps the old name
    // Calibration: key → (rest, bottom), every key 10500 / 1800 at first. A 94 00 keep-alive also
    // sends the reports waiting in calibrationReports (94 02, as captured); 94 04 stores the
    // lowest value each key reached in them as its bottom.
    std::map<std::uint16_t, std::pair<std::uint16_t, std::uint16_t>> calibration;
    std::deque<Bytes> calibrationReports;
    std::map<std::uint16_t, std::uint16_t> calibrationLowest;
    int keepAlives = 0, finishes = 0;
    std::vector<Bytes> mural;  // 08 04 packets received (never echoed, like the real board)

    FakeKeyboard()
    {
        for (int l = 0; l < kLayerCount; ++l)
            for (const auto &k : layout())
                keymap[l][k.id] = factoryAction(l, k.id);
        for (const auto &k : layout()) {
            KeyTravel t;
            t.key = k.id;
            t.actuation = 0x78;  // 0.6 mm
            t.deadTop = 0x1a;
            t.deadBottom = 0x19;
            travel[k.id] = t;
            calibration[k.id] = {10500, 1800};
        }
    }

    // 93 / 96 / 99: answers each key ID of the request with its entry, packet header kept.
    Bytes travelRead(const Bytes &w)
    {
        Bytes r(kReportLen, 0);
        std::copy_n(w.begin(), 6, r.begin());
        std::size_t at = 7;
        auto put = [&](std::uint16_t v) {
            r[at++] = static_cast<std::uint8_t>(v >> 8);
            r[at++] = static_cast<std::uint8_t>(v & 0xFF);
        };
        for (std::size_t i = 7; i + 1 < std::size_t(7) + w[6]; i += 2) {
            const std::uint16_t id = static_cast<std::uint16_t>(w[i] << 8 | w[i + 1]);
            const KeyTravel &t = travel[id];
            put(id);
            if (w[1] == 0x93) {
                put(t.actuation);
                r[at++] = t.actuationTail;
            } else if (w[1] == 0x96) {
                put(t.deadTop);
                put(t.deadBottom);
                put(t.deadZones ? 1 : 0);
            } else {
                r[at++] = t.rapidTrigger ? 1 : 0;
                put(t.press);
                put(t.release);
                r[at++] = t.rapidTail;
            }
        }
        r[6] = static_cast<std::uint8_t>(at - 7);
        return r;
    }

    // 13 / 16 / 19: stores every entry of the packet.
    void travelWrite(const Bytes &w)
    {
        const std::size_t entry = w[1] == 0x13 ? 5 : 8;
        auto be = [&](std::size_t i) { return static_cast<std::uint16_t>(w[i] << 8 | w[i + 1]); };
        for (std::size_t i = 7; i + entry <= std::size_t(7) + w[6]; i += entry) {
            KeyTravel &t = travel[be(i)];
            if (w[1] == 0x13) {
                t.actuation = be(i + 2);
                t.actuationTail = w[i + 4];
            } else if (w[1] == 0x16) {
                t.deadTop = be(i + 2);
                t.deadBottom = be(i + 4);
                t.deadZones = be(i + 6) != 0;
            } else {
                t.rapidTrigger = w[i + 2] != 0;
                t.press = be(i + 3);
                t.release = be(i + 5);
                t.rapidTail = w[i + 7];
            }
        }
    }

    // 92 00: with no key, the list of keys that have an advanced key; with one, its record
    // (type in the arg byte, all zero when it has none).
    Bytes advancedRead(const Bytes &w)
    {
        Bytes r(kReportLen, 0);
        std::copy_n(w.begin(), 6, r.begin());
        std::size_t at = 7;
        if (w[6] == 0) {
            // Like the board: packet 0's len counts every ID, but only 28 fit in a frame; packet
            // ii carries the next 28 (as in akko-capture6b.txt), unless listPacketsRepeat.
            const std::size_t skip = listPacketsRepeat ? 0 : 28 * std::size_t(w[5]);
            std::size_t n = 0;
            for (const auto &[id, rec] : advanced) {
                if (n++ < skip)
                    continue;
                if (at + 2 <= 7 + kMaxPayload) {
                    r[at] = static_cast<std::uint8_t>(id >> 8);
                    r[at + 1] = static_cast<std::uint8_t>(id & 0xFF);
                }
                at += 2;
            }
            if (w[5] != 0)
                at = std::min(at, 7 + kMaxPayload);
        } else {
            const std::uint16_t id = static_cast<std::uint16_t>(w[7] << 8 | w[8]);
            const auto found = advanced.find(id);
            if (found == advanced.end()) {
                r[at++] = w[7];
                r[at++] = w[8];
            } else {
                r[3] = found->second.first;
                for (auto b : found->second.second)
                    r[at++] = b;
            }
        }
        r[6] = static_cast<std::uint8_t>(at - 7);
        return r;
    }

    // 12 00: type 00 clears one key; SOCD (04) lands on both of its keys.
    void advancedWrite(const Bytes &w)
    {
        const std::uint8_t type = w[3];
        const Bytes payload(w.begin() + 7, w.begin() + 7 + w[6]);
        auto be = [&](std::size_t i) { return static_cast<std::uint16_t>(payload[i] << 8 | payload[i + 1]); };
        if (type == 0x00)
            advanced.erase(be(0));
        else if (type == 0x04)
            advanced[be(1)] = advanced[be(3)] = {type, payload};
        else
            advanced[be(0)] = {type, payload};
    }

    // 85 00: offset in sub (high) and arg (low), len = bytes wanted, packet header kept.
    Bytes macroRead(const Bytes &w)
    {
        Bytes r(kReportLen, 0);
        std::copy_n(w.begin(), 6, r.begin());
        const std::size_t offset = static_cast<std::size_t>(w[2] << 8 | w[3]), len = w[6];
        r[6] = static_cast<std::uint8_t>(len);
        if (macros.empty()) {
            r[7] = r[8] = 0xff;
            return r;
        }
        for (std::size_t i = 0; i < len && offset + i < macros.size(); ++i)
            r[7 + i] = macros[offset + i];
        return r;
    }

    // 05 00: packet i holds blob bytes i × 56 …; the blob is replaced on the last packet.
    void macroWrite(const Bytes &w)
    {
        const std::size_t count = w[4], index = w[5], len = w[6];
        if (index == 0)
            macroIncoming.clear();
        macroIncoming.insert(macroIncoming.end(), w.begin() + 7, w.begin() + 7 + static_cast<std::ptrdiff_t>(len));
        if (index + 1 == count && !ignoreMacroWrites)
            macros = macroIncoming;
    }

    std::vector<Bytes> operator()(const Bytes &w)
    {
        const std::uint8_t cmd = w[1], sub = w[2];
        if (cmd == 0x08 && sub == 0x04) {
            mural.push_back(w);
            return {};
        }
        if (cmd == 0x85)
            return {macroRead(w)};
        if (cmd == 0x9A && sub < profileNames.size()) {
            Bytes r(kReportLen, 0);
            std::copy_n(w.begin(), 6, r.begin());
            r[6] = 0x38;
            std::copy(profileNames[sub].begin(), profileNames[sub].end(), r.begin() + 7);
            return {r};
        }
        if (cmd == 0x1A && sub < profileNames.size() && !ignoreProfileNameWrites)
            std::copy_n(w.begin() + 7, std::min<std::size_t>(w[6], 56), profileNames[sub].begin());
        if (cmd == 0x05 && sub == 0x00)
            macroWrite(w);
        if (cmd == 0x92 && sub == 0x00)
            return {advancedRead(w)};
        if (cmd == 0x12 && sub == 0x00 && !ignoreAdvancedWrites)
            advancedWrite(w);
        if (cmd == 0x83 && sub < kLayerCount) {
            // Answers each key ID listed in the request with key + action, packet header kept.
            Bytes r(kReportLen, 0);
            std::copy_n(w.begin(), 6, r.begin());
            std::size_t at = 7;
            for (std::size_t i = 7; i + 1 < std::size_t(7) + w[6]; i += 2) {
                const std::uint16_t id = static_cast<std::uint16_t>(w[i] << 8 | w[i + 1]);
                const Action a = keymap[sub][id];
                r[at++] = w[i];
                r[at++] = w[i + 1];
                for (auto b : a)
                    r[at++] = b;
            }
            r[6] = static_cast<std::uint8_t>(at - 7);
            return {r};
        }
        if ((cmd == 0x93 || cmd == 0x96 || cmd == 0x99) && sub == 0x00)
            return {travelRead(w)};
        if (cmd == 0x94 && sub == 0x05) {
            // Answers each key ID of the request with key, rest, bottom, packet header kept.
            Bytes r(kReportLen, 0);
            std::copy_n(w.begin(), 6, r.begin());
            std::size_t at = 7;
            auto put = [&](std::uint16_t v) {
                r[at++] = static_cast<std::uint8_t>(v >> 8);
                r[at++] = static_cast<std::uint8_t>(v & 0xFF);
            };
            for (std::size_t i = 7; i + 1 < std::size_t(7) + w[6]; i += 2) {
                const std::uint16_t id = static_cast<std::uint16_t>(w[i] << 8 | w[i + 1]);
                put(id);
                put(calibration[id].first);
                put(calibration[id].second);
            }
            r[6] = static_cast<std::uint8_t>(at - 7);
            return {r};
        }
        if (cmd == 0x94 && sub == 0x00) {
            ++keepAlives;
            std::vector<Bytes> out{Bytes(w)};
            while (!calibrationReports.empty()) {
                const Bytes rep = calibrationReports.front();
                calibrationReports.pop_front();
                for (std::size_t at = 7; at + 6 <= std::size_t(7) + rep[6]; at += 6) {
                    const std::uint16_t id = static_cast<std::uint16_t>(rep[at] << 8 | rep[at + 1]);
                    const std::uint16_t low = static_cast<std::uint16_t>(rep[at + 4] << 8 | rep[at + 5]);
                    auto it = calibrationLowest.find(id);
                    if (it == calibrationLowest.end() || low < it->second)
                        calibrationLowest[id] = low;
                }
                out.push_back(rep);
            }
            return out;
        }
        if (cmd == 0x94 && sub == 0x04) {
            ++finishes;
            for (auto [id, low] : calibrationLowest)
                calibration[id].second = low;
            calibrationLowest.clear();
        }
        if (cmd == 0x86 && sub == 0x00) {
            // Answers each key ID of the request with key, R, G, B, packet header kept.
            Bytes r(kReportLen, 0);
            std::copy_n(w.begin(), 6, r.begin());
            std::size_t at = 7;
            for (std::size_t i = 7; i + 1 < std::size_t(7) + w[6]; i += 2) {
                r[at++] = w[i];
                r[at++] = w[i + 1];
                for (auto b : colors[static_cast<std::uint16_t>(w[i] << 8 | w[i + 1])])
                    r[at++] = b;
            }
            r[6] = static_cast<std::uint8_t>(at - 7);
            return {r};
        }
        if (cmd == 0x06 && sub == 0x00 && !ignoreColorWrites)
            for (std::size_t i = 7; i + 5 <= std::size_t(7) + w[6]; i += 5)
                std::copy_n(w.begin() + i + 2, 3, colors[static_cast<std::uint16_t>(w[i] << 8 | w[i + 1])].begin());
        if ((cmd == 0x13 || cmd == 0x16 || cmd == 0x19) && sub == 0x00 && !ignoreTravelWrites)
            travelWrite(w);
        if (cmd == 0x11 && sub < kLayerCount && w[7] == 0x01)
            for (const auto &k : layout())
                keymap[sub][k.id] = factoryAction(sub, k.id);
        if (cmd == 0x03 && sub < kLayerCount && !ignoreKeyWrites)
            std::copy_n(w.begin() + 9, 4, keymap[sub][static_cast<std::uint16_t>(w[7] << 8 | w[8])].begin());
        if (cmd == 0x90 && sub == 0x00)
            return {reply(cmd, sub, {profile})};
        if (cmd == 0x82 && sub == 0x0f) {
            if (silentProfileCount)
                return {};
            return {reply(cmd, sub, {0x00, 0x00, 0x00, profileCount})};
        }
        if (cmd == 0x82 && sub == 0x02)
            return {reply(cmd, sub, {0x08, 0x01})};
        if (cmd == 0x84 && sub == 0x01) {
            const auto &l = lighting;
            return {reply(cmd, sub, {l[0], l[1], l[2], l[3], l[4], l[5], l[6]})};
        }
        if (cmd == 0x84 && base.count(sub))
            return {reply(cmd, sub, {base[sub]})};
        if (cmd == 0x04 && base.count(sub) && !ignoreBaseWrites)
            base[sub] = w[7];
        if (cmd == 0x10 && sub == 0x00)
            profile = w[7];
        else if (cmd == 0x04 && sub == 0x01)
            std::copy_n(w.begin() + 7, 7, lighting.begin());
        else if (cmd == 0x04 && sub == 0x02)
            lighting[0] = w[7];
        Bytes echo(w);  // writes are echoed back unchanged
        return {echo};
    }
};

// Gives the active profile something in every part a profile backup holds, all unlike the
// factory profile: name, macros, a key on each layer, advanced keys (a SOCD pair too), travel,
// key colours, Win Key Lock and lighting.
inline void makeDistinctProfile(Board &kb, int profile = 0)
{
    kb.setProfileName(profile, "Backup test");
    Macro m{"ab", {{true, 50, 0x04}, {false, 50, 0x04}, {true, 50, 0x05}, {false, 1, 0x05}}};
    kb.writeMacros(std::vector<Macro>{m});
    kb.setKey(0, 0x62, keyAction(0x0a));                 // Insert → G
    kb.setKey(1, 0x62, macroAction({0, MacroLoop::Times, 1}));
    kb.setKey(2, 0x1d, comboAction(0x01, std::vector<std::uint8_t>{0x19}));  // Fn1+Q → Ctrl+V
    AdvancedKey release = makeAdvanced(AdvancedType::Release, 0x64);
    release.action = keyAction(0x05);
    AdvancedKey socd = makeAdvanced(AdvancedType::Socd, 0x66);
    socd.key2 = 0x67;
    socd.mode = SocdMode::LastInput;
    kb.setAdvanced(std::vector<AdvancedKey>{release, socd});
    KeyTravel t = kb.readTravel(std::vector<std::uint16_t>{0x0d})[0];
    t.actuation = 274;
    t.rapidTrigger = true;
    t.press = 26;
    t.release = 57;
    t.deadZones = true;
    t.deadTop = 37;
    kb.setTravel(TravelPart::Actuation, std::vector<KeyTravel>{t});
    kb.setTravel(TravelPart::RapidTrigger, std::vector<KeyTravel>{t});
    kb.setTravel(TravelPart::DeadZones, std::vector<KeyTravel>{t});
    kb.setColors(std::vector<KeyColor>{{0x01, {0xff, 0x00, 0x00}}, {0x46, {0x00, 0x80, 0xff}}});
    kb.setBaseSetting(BaseSetting::WinKeyLock, 1);
    kb.setEffect(kEffectCustom);
    Lighting l;
    l.bytes = {kEffectCustom, 0x00, 0x12, 0x34, 0x56, 10, 3};
    kb.setLighting(l);
}

}  // namespace akko::test
