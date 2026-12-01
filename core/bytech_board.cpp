// SPDX-License-Identifier: GPL-3.0-or-later
#include "bytech_board.h"

#include "models.h"
#include "mural.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>

namespace akko {

Frame ByTechBoard::transact(std::uint8_t cmd, std::uint8_t sub, std::span<const std::uint8_t> payload,
                         int timeoutMs, int retries)
{
    return transactPacket(cmd, sub, 1, 0, payload, timeoutMs, retries);
}

Frame ByTechBoard::transactPacket(std::uint8_t cmd, std::uint8_t sub, std::uint8_t packetCount,
                               std::uint8_t packetIndex, std::span<const std::uint8_t> payload, int timeoutMs,
                               int retries, std::uint8_t arg)
{
    using clock = std::chrono::steady_clock;
    const Frame frame = buildFrame(cmd, sub, payload, packetCount, packetIndex, arg);
    std::array<std::uint8_t, kReportLen> report{};
    report[0] = kReportId;
    std::copy(frame.begin(), frame.end(), report.begin() + 1);

    for (int attempt = 0; attempt <= retries; ++attempt) {
        t_.drain();
        t_.write(report);
        const auto deadline = clock::now() + std::chrono::milliseconds(timeoutMs);
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now());
            if (left.count() <= 0)
                break;
            const auto data = t_.read(static_cast<int>(left.count()));
            if (!data)
                break;  // timed out: send again
            if (isReplyTo(*data, cmd, sub, packetIndex)) {
                Frame answer{};
                std::copy(data->begin() + 1, data->end(), answer.begin());
                return answer;
            }
            // Anything else (key events, another command's answer) is skipped.
        }
    }
    throw Error("no response to command " + commandName(cmd, sub));
}

const Model &ByTechBoard::model() const
{
    return *findModel(kModelTac75heV2);
}

int ByTechBoard::profile()
{
    return transact(0x90, 0x00)[kPayloadOffset];
}

int ByTechBoard::profileCount()
{
    int n = 0;
    try {
        n = transact(0x82, 0x0F)[kPayloadOffset + 3];
    } catch (const Error &) {
        n = 0;
    }
    const Model &m = model();
    return (n >= 1 && n <= m.maxProfiles) ? n : m.profileCountFallback;
}

void ByTechBoard::setProfile(int index)
{
    const std::uint8_t p[] = {static_cast<std::uint8_t>(index)};
    transact(0x10, 0x00, p);
}

std::optional<std::string> ByTechBoard::profileName(int index)
{
    const Frame r = transactPacket(0x9A, static_cast<std::uint8_t>(index), 1, 0);
    const std::size_t len = std::min<std::size_t>(r[5], kMaxPayload);
    const std::size_t n = len ? r[kPayloadOffset] : 0xFF;
    if (n == 0xFF || n + 1 > len)
        return std::nullopt;  // stock: the area is all ff
    const auto first = r.begin() + kPayloadOffset + 1;
    return std::string(first, first + static_cast<std::ptrdiff_t>(n));
}

std::optional<std::string> ByTechBoard::setProfileName(int index, std::string_view name)
{
    if (auto p = profileNameProblem(name, kMaxProfileName); !p.empty())
        throw Error(p);
    std::vector<std::uint8_t> p{static_cast<std::uint8_t>(name.size())};
    p.insert(p.end(), name.begin(), name.end());
    transactPacket(0x1A, static_cast<std::uint8_t>(index), 1, 0, p);
    auto back = profileName(index);
    if (back != std::string(name))
        throw Error("profile name not stored: the keyboard reads back something else");
    return back;
}

Lighting ByTechBoard::lighting()
{
    const Frame r = transact(0x84, 0x01);
    Lighting l;
    std::copy_n(r.begin() + kPayloadOffset, l.bytes.size(), l.bytes.begin());
    return l;
}

void ByTechBoard::setLighting(const Lighting &l)
{
    transact(0x04, 0x01, l.bytes);
}

void ByTechBoard::setEffect(int effect)
{
    const std::uint8_t p[] = {static_cast<std::uint8_t>(effect)};
    transact(0x04, 0x02, p);
}

std::uint16_t ByTechBoard::firmwareVersion()
{
    // The two bytes read 08 01 for v1.08: low byte first, unlike the rest of the protocol.
    const Frame r = transact(0x82, 0x02);
    return static_cast<std::uint16_t>(r[kPayloadOffset] | (r[kPayloadOffset + 1] << 8));
}

namespace {
constexpr int kPollingRates[] = {1000, 500, 250, 125, 8000, 4000, 2000};  // index = code

// The 04 xx / 84 xx sub of each Base Functions setting.
std::uint8_t baseSub(BaseSetting s)
{
    switch (s) {
    case BaseSetting::WinKeyLock: return 0x15;
    case BaseSetting::PollingRate: return 0x17;
    case BaseSetting::ComboOptimization: return 0x18;
    case BaseSetting::AdaptiveCalibration: return 0x19;
    default: break;
    }
    throw Error("unknown base setting");
}
}

int pollingRateHz(int code)
{
    return (code >= 0 && code < int(std::size(kPollingRates))) ? kPollingRates[code] : 0;
}

int pollingRateCode(int hz)
{
    const auto it = std::find(std::begin(kPollingRates), std::end(kPollingRates), hz);
    return it == std::end(kPollingRates) ? -1 : int(it - std::begin(kPollingRates));
}

BaseFunctions ByTechBoard::baseFunctions()
{
    const auto read = [this](BaseSetting s) { return transact(0x84, baseSub(s))[kPayloadOffset]; };
    BaseFunctions b;
    b.winKeyLock = read(BaseSetting::WinKeyLock) != 0;
    b.pollingRate = read(BaseSetting::PollingRate);
    b.comboOptimization = read(BaseSetting::ComboOptimization) != 0;
    b.adaptiveCalibration = read(BaseSetting::AdaptiveCalibration) != 0;
    return b;
}

int ByTechBoard::setBaseSetting(BaseSetting setting, int value)
{
    if (!model().has(setting))
        throw Error(model().name + " has no such setting");
    const auto sub = baseSub(setting);
    if (value < 0 || value > model().baseSettingMax(setting))
        throw Error("value " + std::to_string(value) + " out of range for " + commandName(0x04, sub));
    const std::uint8_t p[] = {static_cast<std::uint8_t>(value)};
    transact(0x04, sub, p);
    const std::uint8_t back = transact(0x84, sub)[kPayloadOffset];
    if (back != value)
        throw Error("the keyboard kept " + std::to_string(back) + " after " + commandName(0x04, sub));
    return back;
}

namespace {

void checkLayer(int layer)
{
    if (layer < 0 || layer >= kLayerCount)
        throw Error("no such layer: " + std::to_string(layer));
}

std::uint16_t be16(const Frame &f, std::size_t at)
{
    return static_cast<std::uint16_t>(f[at] << 8 | f[at + 1]);
}

}  // namespace

std::vector<std::pair<std::uint16_t, Action>> ByTechBoard::readLayer(int layer)
{
    checkLayer(layer);
    constexpr std::size_t kPerPacket = 9, kEntry = 6;  // key u16 + action
    const auto order = keyReadOrder();
    const auto packets = static_cast<std::uint8_t>((order.size() + kPerPacket - 1) / kPerPacket);
    std::vector<std::pair<std::uint16_t, Action>> keys;
    for (std::uint8_t p = 0; p < packets; ++p) {
        const auto chunk = order.subspan(p * kPerPacket, std::min(kPerPacket, order.size() - p * kPerPacket));
        std::vector<std::uint8_t> request;
        for (auto id : chunk) {
            request.push_back(static_cast<std::uint8_t>(id >> 8));
            request.push_back(static_cast<std::uint8_t>(id & 0xFF));
        }
        const Frame r = transactPacket(0x83, static_cast<std::uint8_t>(layer), packets, p, request);
        const std::size_t len = std::min<std::size_t>(r[5], kMaxPayload);
        for (std::size_t at = kPayloadOffset; at + kEntry <= kPayloadOffset + len; at += kEntry) {
            const std::uint16_t id = be16(r, at);
            if (std::find(chunk.begin(), chunk.end(), id) == chunk.end())
                continue;  // not a key we asked for in this packet
            Action a;
            std::copy_n(r.begin() + at + 2, 4, a.begin());
            keys.emplace_back(id, a);
        }
    }
    if (keys.size() != order.size())
        throw Error("incomplete keymap read on layer " + std::to_string(layer));
    return keys;
}

Action ByTechBoard::readKey(int layer, std::uint16_t key)
{
    checkLayer(layer);
    const std::uint8_t p[] = {static_cast<std::uint8_t>(key >> 8), static_cast<std::uint8_t>(key & 0xFF)};
    const Frame r = transact(0x83, static_cast<std::uint8_t>(layer), p);
    if (be16(r, kPayloadOffset) != key)
        throw Error("keymap read answered for another key");
    Action a;
    std::copy_n(r.begin() + kPayloadOffset + 2, 4, a.begin());
    return a;
}

Action ByTechBoard::setKey(int layer, std::uint16_t key, const Action &action)
{
    checkLayer(layer);
    const std::uint8_t p[] = {static_cast<std::uint8_t>(key >> 8), static_cast<std::uint8_t>(key & 0xFF),
                              action[0], action[1], action[2], action[3]};
    transact(0x03, static_cast<std::uint8_t>(layer), p);
    const Action back = readKey(layer, key);
    if (back != action)
        throw Error("the keyboard kept " + actionHex(back) + " instead of " + actionHex(action));
    return back;
}

std::vector<std::pair<std::uint16_t, Action>> ByTechBoard::resetLayer(int layer)
{
    if (layer < 0 || layer > 2)
        throw Error("no such layer");
    const std::uint8_t p[] = {0x01};
    transact(0x11, static_cast<std::uint8_t>(layer), p);
    return readLayer(layer);
}

// ---- per-key travel -------------------------------------------------------

namespace {

void put16(std::vector<std::uint8_t> &out, std::uint16_t v)
{
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

constexpr std::size_t kActuationPerPacket = 11, kActuationEntry = 5;  // key, actuation, tail
constexpr std::size_t kWidePerPacket = 7, kWideEntry = 8;             // RT and dead zone entries

}  // namespace

void ByTechBoard::perKey(std::uint8_t cmd, std::size_t perPacket, std::size_t entryLen,
                      std::span<const std::uint16_t> keys,
                      const std::function<void(std::vector<std::uint8_t> &, std::uint16_t)> &encode,
                      const std::function<void(const Frame &, std::size_t)> &onEntry, std::uint8_t sub)
{
    const auto packets = static_cast<std::uint8_t>((keys.size() + perPacket - 1) / perPacket);
    for (std::uint8_t p = 0; p < packets; ++p) {
        const auto chunk = keys.subspan(p * perPacket, std::min(perPacket, keys.size() - p * perPacket));
        std::vector<std::uint8_t> request;
        for (auto id : chunk)
            encode(request, id);
        const Frame r = transactPacket(cmd, sub, packets, p, request);
        const std::size_t len = std::min<std::size_t>(r[5], kMaxPayload);
        for (std::size_t at = kPayloadOffset; at + entryLen <= kPayloadOffset + len; at += entryLen)
            if (std::find(chunk.begin(), chunk.end(), be16(r, at)) != chunk.end())
                onEntry(r, at);
    }
}

std::vector<KeyTravel> ByTechBoard::readTravel(std::span<const std::uint16_t> keys)
{
    std::vector<KeyTravel> out(keys.size());
    std::vector<int> seen(keys.size(), 0);  // one bit per table
    auto slot = [&](std::uint16_t id) -> std::size_t {
        return static_cast<std::size_t>(std::find(keys.begin(), keys.end(), id) - keys.begin());
    };
    const auto ids = [](std::vector<std::uint8_t> &req, std::uint16_t id) { put16(req, id); };

    perKey(0x93, kActuationPerPacket, kActuationEntry, keys, ids, [&](const Frame &f, std::size_t at) {
        const auto i = slot(be16(f, at));
        out[i].actuation = be16(f, at + 2);
        out[i].actuationTail = f[at + 4];
        seen[i] |= 1;
    });
    perKey(0x96, kWidePerPacket, kWideEntry, keys, ids, [&](const Frame &f, std::size_t at) {
        const auto i = slot(be16(f, at));
        out[i].deadTop = be16(f, at + 2);
        out[i].deadBottom = be16(f, at + 4);
        out[i].deadZones = be16(f, at + 6) != 0;
        seen[i] |= 2;
    });
    perKey(0x99, kWidePerPacket, kWideEntry, keys, ids, [&](const Frame &f, std::size_t at) {
        const auto i = slot(be16(f, at));
        out[i].rapidTrigger = f[at + 2] != 0;
        out[i].press = be16(f, at + 3);
        out[i].release = be16(f, at + 5);
        out[i].rapidTail = f[at + 7];
        seen[i] |= 4;
    });
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (seen[i] != 7)
            throw Error("incomplete travel read");
        out[i].key = keys[i];
    }
    return out;
}

std::vector<KeyTravel> ByTechBoard::setTravel(TravelPart part, std::span<const KeyTravel> keys)
{
    std::vector<std::uint16_t> ids;
    for (const auto &t : keys) {
        if (const auto problem = travelProblem(t, part); !problem.empty())
            throw Error(problem);
        ids.push_back(t.key);
    }
    auto entry = [&](std::uint16_t id) -> const KeyTravel & {
        return *std::find_if(keys.begin(), keys.end(), [&](const KeyTravel &t) { return t.key == id; });
    };
    const auto ignore = [](const Frame &, std::size_t) {};

    switch (part) {
    case TravelPart::Actuation:
        perKey(0x13, kActuationPerPacket, kActuationEntry, ids,
               [&](std::vector<std::uint8_t> &out, std::uint16_t id) {
                   const auto &t = entry(id);
                   put16(out, id);
                   put16(out, t.actuation);
                   out.push_back(t.actuationTail);
               },
               ignore);
        break;
    case TravelPart::RapidTrigger:
        perKey(0x19, kWidePerPacket, kWideEntry, ids,
               [&](std::vector<std::uint8_t> &out, std::uint16_t id) {
                   const auto &t = entry(id);
                   put16(out, id);
                   out.push_back(t.rapidTrigger ? 1 : 0);
                   put16(out, t.press);
                   put16(out, t.release);
                   out.push_back(t.rapidTail);
               },
               ignore);
        break;
    case TravelPart::DeadZones:
        // Each frame a single packet of up to 7 keys: the form checked on the board. A
        // multi-packet 16 00 was never sent.
        for (std::size_t i = 0; i < ids.size(); i += kWidePerPacket)
            perKey(0x16, kWidePerPacket, kWideEntry,
                   std::span(ids).subspan(i, std::min(kWidePerPacket, ids.size() - i)),
                   [&](std::vector<std::uint8_t> &out, std::uint16_t id) {
                       const auto &t = entry(id);
                       put16(out, id);
                       put16(out, t.deadTop);
                       put16(out, t.deadBottom);
                       put16(out, t.deadZones ? 1 : 0);
                   },
                   ignore);
        break;
    }

    auto back = readTravel(ids);
    for (std::size_t i = 0; i < back.size(); ++i)
        if (!samePart(back[i], keys[i], part))
            throw Error("the keyboard kept other travel values on key " + std::to_string(back[i].key));
    return back;
}

namespace {
constexpr std::size_t kCalibrationPerPacket = 9, kCalibrationEntry = 6;  // key, rest, bottom
}  // namespace

std::vector<KeyCalibration> ByTechBoard::readCalibration(std::span<const std::uint16_t> keys)
{
    std::vector<KeyCalibration> out(keys.size());
    std::vector<bool> seen(keys.size(), false);
    perKey(0x94, kCalibrationPerPacket, kCalibrationEntry, keys,
           [](std::vector<std::uint8_t> &req, std::uint16_t id) { put16(req, id); },
           [&](const Frame &f, std::size_t at) {
               const auto i = static_cast<std::size_t>(std::find(keys.begin(), keys.end(), be16(f, at)) - keys.begin());
               out[i] = {be16(f, at), be16(f, at + 2), be16(f, at + 4)};
               seen[i] = true;
           },
           0x05);
    if (std::find(seen.begin(), seen.end(), false) != seen.end())
        throw Error("incomplete calibration read");
    return out;
}

void ByTechBoard::calibrate(const std::function<bool()> &keepGoing,
                         const std::function<void(std::span<const CalibrationSample>)> &onSamples)
{
    using clock = std::chrono::steady_clock;
    using std::chrono::milliseconds;
    constexpr auto kKeepAlive = milliseconds(1000), kSilence = milliseconds(3500), kPoll = milliseconds(100);

    std::array<std::uint8_t, kReportLen> keepAlive{};
    keepAlive[0] = kReportId;
    const Frame f = buildFrame(0x94, 0x00);
    std::copy(f.begin(), f.end(), keepAlive.begin() + 1);

    try {
        auto next = clock::now(), lastEcho = clock::now();
        while (keepGoing()) {
            auto now = clock::now();
            if (now >= next) {
                t_.write(keepAlive);
                next = now + kKeepAlive;
            }
            if (now - lastEcho > kSilence)
                throw Error("no response to command 94 00 while calibrating");
            const auto wait = std::min(kPoll, std::chrono::duration_cast<milliseconds>(next - now));
            const auto data = t_.read(static_cast<int>(std::max<long long>(wait.count(), 1)));
            if (!data)
                continue;
            if (isReplyTo(*data, 0x94, 0x00)) {
                lastEcho = clock::now();
                continue;
            }
            const auto samples = calibrationSamples(*data);
            if (!samples.empty())
                onSamples(samples);
        }
    } catch (...) {
        try {
            transact(0x94, 0x04);
        } catch (...) {
        }
        throw;
    }
    transact(0x94, 0x04);
}

void ByTechBoard::streamMural(const std::function<bool()> &keepGoing,
                           const std::function<bool(std::vector<KeyColor> &)> &nextColors)
{
    using clock = std::chrono::steady_clock;
    using std::chrono::milliseconds;
    constexpr auto kResend = milliseconds(1000), kMinGap = milliseconds(32), kPoll = milliseconds(32);

    std::vector<KeyColor> colors;
    std::vector<Frame> frames = muralFrames(colors);  // all dark until nextColors() says otherwise
    bool changed = true;
    auto last = clock::now() - kResend;
    while (keepGoing()) {
        changed = nextColors(colors) || changed;
        const auto now = clock::now();
        if ((changed && now - last >= kMinGap) || now - last >= kResend) {
            if (changed)
                frames = muralFrames(colors);
            changed = false;
            for (const auto &f : frames) {
                std::array<std::uint8_t, kReportLen> report{};
                report[0] = kReportId;
                std::copy(f.begin(), f.end(), report.begin() + 1);
                t_.write(report);
            }
            last = clock::now();
        }
        t_.read(static_cast<int>(kPoll.count()));  // waits, and drops unsolicited reports
    }
}

namespace {
constexpr std::size_t kColorReadPerPacket = 11, kColorWritePerFrame = 8, kColorEntry = 5;  // key, R, G, B
}  // namespace

std::vector<KeyColor> ByTechBoard::readColors(std::span<const std::uint16_t> keys)
{
    std::vector<KeyColor> out(keys.size());
    std::vector<bool> seen(keys.size(), false);
    perKey(0x86, kColorReadPerPacket, kColorEntry, keys,
           [](std::vector<std::uint8_t> &req, std::uint16_t id) { put16(req, id); },
           [&](const Frame &f, std::size_t at) {
               const auto i = static_cast<std::size_t>(std::find(keys.begin(), keys.end(), be16(f, at)) - keys.begin());
               out[i].rgb = {f[at + 2], f[at + 3], f[at + 4]};
               seen[i] = true;
           });
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (!seen[i])
            throw Error("incomplete colour read");
        out[i].key = keys[i];
    }
    return out;
}

std::vector<KeyColor> ByTechBoard::setColors(std::span<const KeyColor> keys)
{
    std::vector<KeyColor> back;
    for (std::size_t first = 0; first < keys.size(); first += kColorWritePerFrame) {
        const auto chunk = keys.subspan(first, std::min(kColorWritePerFrame, keys.size() - first));
        std::vector<std::uint16_t> ids;
        for (const auto &c : chunk)
            ids.push_back(c.key);
        std::size_t next = 0;
        perKey(0x06, kColorWritePerFrame, kColorEntry, ids,
               [&](std::vector<std::uint8_t> &out, std::uint16_t id) {
                   put16(out, id);
                   for (auto b : chunk[next++].rgb)
                       out.push_back(b);
               },
               [](const Frame &, std::size_t) {});
        const auto got = readColors(ids);
        for (std::size_t i = 0; i < got.size(); ++i) {
            if (got[i] != chunk[i])
                throw Error("the keyboard kept another colour on key " + std::to_string(got[i].key));
            back.push_back(got[i]);
        }
    }
    return back;
}

// ---- advanced keys --------------------------------------------------------

namespace {

bool covers(const AdvancedKey &a, std::uint16_t key)
{
    const auto ids = advancedKeyIds(a);
    return std::find(ids.begin(), ids.end(), key) != ids.end();
}

bool onBoard(std::uint16_t id)
{
    const auto keys = layout();
    return std::any_of(keys.begin(), keys.end(), [&](const KeyPosition &k) { return k.id == id; });
}

}  // namespace

std::vector<std::uint16_t> ByTechBoard::advancedKeyList()
{
    std::vector<AdvancedKey> found;
    return listAdvanced(found);
}

std::vector<std::uint16_t> ByTechBoard::listAdvanced(std::vector<AdvancedKey> &found)
{
    std::vector<std::uint16_t> ids, raw;
    std::size_t received = 0;
    auto collect = [&](const Frame &r) {
        const std::size_t len = std::min<std::size_t>(r[5], kMaxPayload);
        received += len;
        for (std::size_t at = kPayloadOffset; at + 2 <= kPayloadOffset + len; at += 2) {
            const std::uint16_t id = be16(r, at);
            if (id != 0)
                raw.push_back(id);
            // 0 and IDs that aren't keys are skipped: akko-capture.txt and akko-capture6b.txt
            // answered this read with a 108-ID layout table, padded with zeros.
            if (onBoard(id) && std::find(ids.begin(), ids.end(), id) == ids.end())
                ids.push_back(id);
        }
    };
    const Frame first = transact(0x92, 0x00);
    collect(first);
    const std::size_t total = first[5];
    if (total <= kMaxPayload)
        return ids;
    // More than 28 IDs: the answer still says one packet, but its len counts them all. The vendor
    // app then asks for the rest as packets 1.. of ceil(len / 56) (92 00 00 nn ii), and each
    // answer carries the next IDs (akko-capture6b.txt, a 216 B list).
    const auto packets = static_cast<std::uint8_t>((total + kMaxPayload - 1) / kMaxPayload);
    for (std::uint8_t p = 1; p < packets; ++p)
        collect(transactPacket(0x92, 0x00, packets, p));
    std::vector<std::uint16_t> sorted = raw;
    std::sort(sorted.begin(), sorted.end());
    if (received == total && std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end())
        return ids;
    // The packets don't add up to the list (or repeat IDs): read every key the first packet didn't
    // show on its own (92 00 key, which sees them all), and check the count against the list's.
    ids.clear();
    raw.clear();
    received = 0;
    collect(first);
    const std::size_t listed = total / 2;
    for (auto id : keyReadOrder()) {
        if (std::find(ids.begin(), ids.end(), id) != ids.end())
            continue;
        AdvancedKey a = readAdvanced(id);
        if (a.type == AdvancedType::None)
            continue;
        ids.push_back(id);
        if (std::none_of(found.begin(), found.end(), [&](const AdvancedKey &k) { return covers(k, id); }))
            found.push_back(std::move(a));
    }
    if (ids.size() != listed)
        throw Error("the advanced key list counts " + std::to_string(listed) + " keys, per-key reads found " +
                    std::to_string(ids.size()));
    return ids;
}

AdvancedKey ByTechBoard::readAdvanced(std::uint16_t key)
{
    const std::uint8_t p[] = {static_cast<std::uint8_t>(key >> 8), static_cast<std::uint8_t>(key & 0xFF)};
    const Frame r = transact(0x92, 0x00, p);
    const std::uint8_t type = r[2];
    if (type == 0)
        return makeAdvanced(AdvancedType::None, key);
    const std::size_t len = std::min<std::size_t>(r[5], kMaxPayload);
    const auto a = decodeAdvanced(type, std::span(r).subspan(kPayloadOffset, len));
    if (!a)
        throw Error("unreadable advanced key on key " + std::to_string(key));
    if (!covers(*a, key))
        throw Error("advanced key read answered for another key");
    return *a;
}

std::vector<AdvancedKey> ByTechBoard::readAdvancedKeys()
{
    std::vector<AdvancedKey> out, found;
    for (auto id : listAdvanced(found)) {
        if (std::any_of(out.begin(), out.end(), [&](const AdvancedKey &a) { return covers(a, id); }))
            continue;  // the other key of a SOCD pair already read
        const auto known = std::find_if(found.begin(), found.end(), [&](const AdvancedKey &a) { return covers(a, id); });
        AdvancedKey a = known != found.end() ? *known : readAdvanced(id);
        if (a.type != AdvancedType::None)
            out.push_back(std::move(a));
    }
    return out;
}

void ByTechBoard::clearKeys(std::span<const std::uint16_t> keys, const std::vector<AdvancedKey> &current)
{
    std::vector<std::uint16_t> cleared;
    for (auto key : keys) {
        const auto held = std::find_if(current.begin(), current.end(), [&](const AdvancedKey &a) { return covers(a, key); });
        if (held == current.end())
            continue;
        for (auto id : advancedKeyIds(*held)) {
            if (std::find(cleared.begin(), cleared.end(), id) != cleared.end())
                continue;
            const auto payload = encodeAdvanced(makeAdvanced(AdvancedType::None, id));
            transactPacket(0x12, 0x00, 1, 0, payload, 1000, 2, 0x00);
            cleared.push_back(id);
        }
    }
}

std::vector<AdvancedKey> ByTechBoard::setAdvanced(const AdvancedKey &a)
{
    return setAdvanced(std::span<const AdvancedKey>(&a, 1));
}

std::vector<AdvancedKey> ByTechBoard::setAdvanced(std::span<const AdvancedKey> records)
{
    std::vector<std::uint16_t> ids;
    for (const auto &a : records) {
        if (const auto problem = advancedProblem(a); !problem.empty())
            throw Error(problem);
        for (auto id : advancedKeyIds(a)) {
            if (std::find(ids.begin(), ids.end(), id) != ids.end())
                throw Error("two advanced keys on key " + std::to_string(id));
            ids.push_back(id);
        }
    }
    if (records.empty())
        return readAdvancedKeys();
    clearKeys(ids, readAdvancedKeys());
    for (const auto &a : records)
        transactPacket(0x12, 0x00, 1, 0, encodeAdvanced(a), 1000, 2, static_cast<std::uint8_t>(a.type));
    auto after = readAdvancedKeys();
    for (const auto &a : records) {
        const auto back = std::find_if(after.begin(), after.end(), [&](const AdvancedKey &b) { return covers(b, a.key); });
        if (back == after.end() || *back != a)
            throw Error("the keyboard kept another advanced key on key " + std::to_string(a.key));
    }
    return after;
}

std::vector<AdvancedKey> ByTechBoard::clearAdvanced(std::uint16_t key)
{
    return clearAdvanced(std::span<const std::uint16_t>(&key, 1));
}

std::vector<AdvancedKey> ByTechBoard::clearAdvanced(std::span<const std::uint16_t> keys)
{
    clearKeys(keys, readAdvancedKeys());
    auto after = readAdvancedKeys();
    for (auto key : keys)
        if (std::any_of(after.begin(), after.end(), [&](const AdvancedKey &b) { return covers(b, key); }))
            throw Error("the keyboard kept the advanced key on key " + std::to_string(key));
    return after;
}

// ---- macros ---------------------------------------------------------------

namespace {

std::vector<std::uint8_t> payloadOf(const Frame &f)
{
    const std::size_t len = std::min<std::size_t>(f[5], kMaxPayload);
    return {f.begin() + kPayloadOffset, f.begin() + kPayloadOffset + static_cast<std::ptrdiff_t>(len)};
}

}  // namespace

std::vector<Macro> ByTechBoard::readMacros()
{
    // 85 00: the byte offset rides in sub (high) and arg (low); len = bytes wanted, sent as
    // that many zero payload bytes, which gives the captured frame.
    auto readAt = [&](std::size_t offset, std::size_t len, std::uint8_t count, std::uint8_t index) {
        const std::vector<std::uint8_t> want(len, 0);
        const Frame r = transactPacket(0x85, static_cast<std::uint8_t>(offset >> 8), count, index, want, 1000, 2,
                                       static_cast<std::uint8_t>(offset & 0xFF));
        auto got = payloadOf(r);
        if (got.size() < len)
            throw Error("short macro read");
        got.resize(len);
        return got;
    };
    const auto head = readAt(0, 2, 1, 0);
    if (head[0] == 0xff && head[1] == 0xff)
        return {};
    const std::size_t dirSize = static_cast<std::size_t>(head[0] | head[1] << 8);
    if (dirSize == 0 || dirSize % 4 != 0 || dirSize > kMacroStorage)
        throw Error("bad macro directory size");
    // One read as captured; a directory over 56 bytes (15+ macros) is read in packets like the
    // blob, as the vendor app does (akko-capture13.txt mark 1).
    std::vector<std::uint8_t> dir;
    const auto dirPackets = static_cast<std::uint8_t>((dirSize + kMacroPacket - 1) / kMacroPacket);
    for (std::uint8_t p = 0; p < dirPackets; ++p) {
        const std::size_t at = p * kMacroPacket;
        const auto part = readAt(at, std::min(kMacroPacket, dirSize - at), dirPackets, p);
        dir.insert(dir.end(), part.begin(), part.end());
    }
    std::size_t total = dirSize;
    for (std::size_t e = 0; e < dirSize; e += 4)
        total = std::max<std::size_t>(total, (dir[e] | dir[e + 1] << 8) + (dir[e + 2] | dir[e + 3] << 8));
    if (total > kMacroStorage)
        throw Error("bad macro directory");
    const auto packets = static_cast<std::uint8_t>((total + kMacroPacket - 1) / kMacroPacket);
    std::vector<std::uint8_t> blob;
    for (std::uint8_t p = 0; p < packets; ++p) {
        const std::size_t at = p * kMacroPacket;
        const auto part = readAt(at, std::min(kMacroPacket, total - at), packets, p);
        blob.insert(blob.end(), part.begin(), part.end());
    }
    return parseMacroBlob(blob);
}

std::vector<Macro> ByTechBoard::writeMacros(std::span<const Macro> macros)
{
    std::vector<Macro> want;
    for (const auto &m : macros)
        want.push_back(normalizedMacro(m));
    const auto blob = macroBlob(want);  // throws before anything is sent
    const auto packets = static_cast<std::uint8_t>(std::max<std::size_t>(1, (blob.size() + kMacroPacket - 1) / kMacroPacket));
    for (std::uint8_t p = 0; p < packets; ++p) {
        const std::size_t at = p * kMacroPacket;
        const std::span<const std::uint8_t> part(blob.data() + std::min(at, blob.size()),
                                                 std::min(kMacroPacket, blob.size() - std::min(at, blob.size())));
        transactPacket(0x05, 0x00, packets, p, part);
    }
    auto back = readMacros();
    if (back != want)
        throw Error("the keyboard kept other macros than the ones sent");
    return back;
}

ByTechBoard::MacroDeletion ByTechBoard::deleteMacro(int index)
{
    auto macros = readMacros();
    if (index < 0 || index >= static_cast<int>(macros.size()))
        throw Error("no such macro: " + std::to_string(index + 1));
    std::array<std::vector<std::pair<std::uint16_t, Action>>, kLayerCount> layers;
    for (int l = 0; l < kLayerCount; ++l)
        layers[l] = readLayer(l);

    MacroDeletion out;
    auto rebind = [&](bool removed) {
        for (int l = 0; l < kLayerCount; ++l)
            for (const auto &[key, action] : layers[l]) {
                const auto b = macroBinding(action);
                if (!b || (removed ? b->index != index : b->index <= index))
                    continue;
                Action next = kUnbound;
                if (!removed) {
                    auto lowered = *b;
                    --lowered.index;
                    next = macroAction(lowered);
                }
                out.keys.push_back({l, key, setKey(l, key, next)});
            }
    };
    rebind(true);
    macros.erase(macros.begin() + index);
    out.macros = writeMacros(macros);
    rebind(false);
    return out;
}

}  // namespace akko
