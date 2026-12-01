// SPDX-License-Identifier: GPL-3.0-or-later
// The older TAC75 HE backend (core/rongyuan_board.*): every Board method against a pretend
// RongYuan board that starts as our white board read (fixtures/rongyuan-reads.txt), the writes it
// gets checked byte for byte.
#include "backend.h"
#include "bytech_board.h"
#include "cli.h"
#include "fake_transport.h"
#include "keyboard.h"
#include "memory_board.h"
#include "models.h"
#include "profile_file.h"
#include "rongyuan_board.h"

#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>

namespace akko {

namespace {

using test::Bytes;
using test::FakeFeatureTransport;
using ry::Config;
namespace mag = ry::mag;

// No waiting in tests; the read and retry counts stay as on the board.
const RongYuanTiming kFast = [] {
    RongYuanTiming t;
    t.answerMs = t.sameAsRequestMs = t.writeDelayMs = t.commitDelayMs = t.profileDelayMs = 0;
    t.bandsGapMs = t.restCalibrationMs = t.calibrationPollMs = 0;
    return t;
}();

ry::Frame hex(const std::string &text)
{
    ry::Frame f{};
    std::istringstream in(text);
    std::string byte;
    std::size_t i = 0;
    while (in >> byte && i < f.size())
        f[i++] = static_cast<std::uint8_t>(std::stoul(byte, nullptr, 16));
    return f;
}

struct Exchange {
    ry::Frame request{}, answer{};
};

// "## label", then "> request" and "< answer" (the codec suite reads the same file).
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
                out[label].request = hex(line.substr(2));
            else if (line.rfind("< ", 0) == 0)
                out[label].answer = hex(line.substr(2));
        }
        return out;
    }();
    return all;
}

const Exchange &fixture(const std::string &label)
{
    const auto it = reads().find(label);
    if (it == reads().end())
        throw std::runtime_error("no fixture " + label);
    return it->second;
}

Bytes joined(const std::string &prefix, int pages)
{
    Bytes out;
    for (int p = 0; p < pages; ++p) {
        const auto &a = fixture(prefix + " p" + std::to_string(p)).answer;
        out.insert(out.end(), a.begin(), a.end());
    }
    return out;
}

std::uint16_t id(const char *name)
{
    for (const auto &k : ry::keyPositions())
        if (std::string(k.name) == name)
            return k.id;
    throw std::runtime_error(std::string("no key ") + name);
}

int indexOf(const char *name)
{
    return *ry::matrixIndex(id(name));
}

using Table = std::array<Config, ry::kMatrixSize>;

// A RongYuan board as the backend sees it: writes change its state and get no answer; reads are
// answered in the buffer they came in, as on our board.
struct FakeRy {
    int profile = 0;
    std::array<std::uint8_t, 7> led{};  // 07 / 87 bytes 1-7, as on the wire
    std::uint8_t pollCode = 0;
    std::uint8_t debounce = 0;              // 06 / 86, as read on our board
    std::array<std::uint8_t, 5> options{};  // 09 / 89 bytes 1-5: os, fnLayer, antiMistouch, rtStability, wasdSwap
    std::array<std::uint8_t, 8> sleep{};    // 11 / 91 bytes 8-15
    std::array<std::array<Table, ry::kKeymatrixLayers>, ry::kProfileCount> keymatrix{};
    std::array<std::array<Table, ry::kProfileCount>, ry::kFnSystems> fn{};
    Bytes macros = Bytes(ry::kMacroSlots * ry::kMacroBytes, 0xff);
    Bytes staging;
    std::array<Bytes, ry::kUserpicSlots> userpic;
    std::map<std::uint8_t, Bytes> tables;  // magnetism sub → raw table
    std::function<void()> onProgressRead;  // e5 fe
    bool ignoreWrites = false;
    bool echoWrites = false;  // a write's buffer reads back until the next request
    std::set<std::uint8_t> silent;  // commands it never answers
    bool answerPagedWithRequest = false;
    std::vector<ry::Frame> writes;

    FakeRy()
    {
        const auto &l = fixture("GET 87").answer;
        std::copy(l.begin() + 1, l.begin() + 8, led.begin());
        const auto &z = fixture("GET 91").answer;
        std::copy(z.begin() + 8, z.begin() + 16, sleep.begin());
        const Bytes l0 = joined("GET_KEYMATRIX l0", 8), f0 = joined("GET_FN sys0", 8);
        for (int i = 0; i < ry::kMatrixSize; ++i) {
            std::copy_n(l0.begin() + 4 * i, 4, keymatrix[0][0][std::size_t(i)].begin());
            std::copy_n(f0.begin() + 4 * i, 4, fn[0][0][std::size_t(i)].begin());
        }
        const auto &m0 = fixture("GET_MACRO m0 p0").answer;
        std::copy(m0.begin(), m0.end(), macros.begin());
        for (auto &u : userpic)
            u.assign(ry::kUserpicBytes, 0);
        for (std::uint8_t sub : {mag::kPress, mag::kLift, mag::kBottomDead})
            tables[sub] = joined("GET_MULTI_MAG s" + hexByte(sub), 4);
        for (std::uint8_t sub : {mag::kKeyMode, mag::kSnapTap})
            tables[sub] = joined("GET_MULTI_MAG s" + hexByte(sub), 2);
        for (std::uint8_t sub : {mag::kRtPress, mag::kRtLift, mag::kTopDead, mag::kDksTravel, mag::kCalibration})
            tables[sub] = Bytes(256, 0);
        tables[mag::kDksRowsGet] = Bytes(512, 0);
    }

    static std::string hexByte(std::uint8_t b)
    {
        char s[3];
        std::snprintf(s, sizeof s, "%02x", b);
        return s;
    }

    std::uint16_t u16(std::uint8_t sub, int index) const
    {
        const Bytes &t = tables.at(sub);
        return std::uint16_t(t[2 * std::size_t(index)] | t[2 * std::size_t(index) + 1] << 8);
    }
    void setU16(std::uint8_t sub, int index, std::uint16_t v)
    {
        tables[sub][2 * std::size_t(index)] = std::uint8_t(v & 0xff);
        tables[sub][2 * std::size_t(index) + 1] = std::uint8_t(v >> 8);
    }

    static Bytes page(const Bytes &data, std::size_t offset)
    {
        Bytes out(ry::kFrameLen, 0);
        for (std::size_t i = 0; i < out.size() && offset + i < data.size(); ++i)
            out[i] = data[offset + i];
        return out;
    }
    static Bytes configPage(const Table &t, int page)
    {
        Bytes out;
        for (int k = 0; k < ry::kKeysPerPage; ++k) {
            const int i = page * ry::kKeysPerPage + k;
            const Config c = i < ry::kMatrixSize ? t[std::size_t(i)] : Config{};
            out.insert(out.end(), c.begin(), c.end());
        }
        return out;
    }

    void apply(const ry::Frame &f)
    {
        switch (f[0]) {
        case 0x04: profile = f[1]; break;
        case 0x07: std::copy(f.begin() + 1, f.begin() + 8, led.begin()); break;
        case 0x03: pollCode = f[2]; break;
        case 0x06: debounce = f[1]; break;
        case 0x09: std::copy(f.begin() + 1, f.begin() + 6, options.begin()); break;
        case 0x11: std::copy(f.begin() + 8, f.begin() + 16, sleep.begin()); break;
        case 0x0a: std::copy_n(f.begin() + 8, 4, keymatrix[f[1]][f[6]][f[2]].begin()); break;
        case 0x10: std::copy_n(f.begin() + 8, 4, fn[f[1]][f[2]][f[3]].begin()); break;
        case 0x0b: {
            const std::size_t at = std::size_t(f[2]) * 56;
            if (staging.size() < at + f[3])
                staging.resize(at + f[3], 0);
            std::copy_n(f.begin() + 8, f[3], staging.begin() + std::ptrdiff_t(at));
            if (f[4]) {
                std::fill_n(macros.begin() + std::ptrdiff_t(f[1]) * 256, 256, 0);
                std::copy(staging.begin(), staging.end(), macros.begin() + std::ptrdiff_t(f[1]) * 256);
                staging.clear();
            }
            break;
        }
        case 0x0c:
            std::copy_n(f.begin() + 8, f[4], userpic[f[1]].begin() + std::ptrdiff_t(f[3]) * 56);
            break;
        case 0x65: {
            const std::uint8_t sub = f[1];
            QVERIFY(f[2] == 0);  // the backend sends per-key writes only
            if (sub == mag::kDksRowsSet) {
                for (int r = 0; r < 4; ++r)
                    tables[mag::kDksRowsGet][std::size_t(r) * 128 + f[3]] = f[8 + std::size_t(r)];
            } else {
                const int size = ry::magnetismValueSize(sub);
                std::copy_n(f.begin() + 8, size, tables[sub].begin() + std::ptrdiff_t(f[3]) * size);
            }
            break;
        }
        default: break;
        }
    }

    std::vector<Bytes> operator()(std::uint8_t reportId, const Bytes &d)
    {
        if (reportId != 0)
            return {};
        ry::Frame f{};
        std::copy_n(d.begin(), std::min(d.size(), f.size()), f.begin());
        if (f[0] < 0x80) {
            writes.push_back(f);
            if (!ignoreWrites)
                apply(f);
            return echoWrites ? std::vector<Bytes>{d} : std::vector<Bytes>{};
        }
        if (silent.count(f[0]))
            return {};
        Bytes a(f.begin(), f.end());
        auto paged = [&](Bytes p) { return answerPagedWithRequest ? a : p; };
        switch (f[0]) {
        case 0x84: a[1] = std::uint8_t(profile); break;
        case 0x87: std::copy(led.begin(), led.end(), a.begin() + 1); break;
        case 0x8f: a.assign(fixture("GET 8f").answer.begin(), fixture("GET 8f").answer.end()); break;
        case 0x83: a[2] = pollCode; break;
        case 0x86: a[1] = debounce; break;
        case 0x89: std::copy(options.begin(), options.end(), a.begin() + 1); break;
        case 0x91: std::copy(sleep.begin(), sleep.end(), a.begin() + 8); break;
        case 0x8a: a = paged(configPage(keymatrix[f[1]][f[4]], f[3])); break;
        case 0x90: a = paged(configPage(fn[f[1]][f[2]], f[4])); break;
        case 0x8b: a = paged(page(macros, std::size_t(f[1]) * 512 + std::size_t(f[2]) * 64)); break;
        case 0x8c: a = paged(page(userpic[f[1]], std::size_t(f[3]) * 64)); break;
        case 0xe5:
            if (f[1] == mag::kCalibration && onProgressRead && f[3] == 0)
                onProgressRead();
            a = paged(page(tables.at(f[1]), std::size_t(f[3]) * 64));
            break;
        default: break;
        }
        return {a};
    }
};

struct Rig {
    FakeRy fake;
    FakeFeatureTransport t;
    RongYuanBoard kb{t, kFast};
    Rig() { t.respond = std::ref(fake); }

    // Every write sent from now on.
    std::size_t mark() const { return fake.writes.size(); }
    std::vector<ry::Frame> since(std::size_t m) const
    {
        return {fake.writes.begin() + std::ptrdiff_t(m), fake.writes.end()};
    }
    // Writes of one command since m.
    std::vector<ry::Frame> sent(std::uint8_t command, std::size_t m = 0) const
    {
        std::vector<ry::Frame> out;
        for (auto i = m; i < fake.writes.size(); ++i)
            if (fake.writes[i][0] == command)
                out.push_back(fake.writes[i]);
        return out;
    }
};

// Sessions for the app on one pretend board, each with a RongYuanBoard of its own, as
// hidrawSessions opens them.
class V1Session : public Session {
public:
    V1Session(FakeRy &fake, std::mutex &mutex) : kb_(t_, kFast)
    {
        t_.respond = [&fake, &mutex](std::uint8_t id, const Bytes &d) {
            std::lock_guard lock(mutex);
            return fake(id, d);
        };
    }
    Board &board() override { return kb_; }
    std::string path() const override { return "/dev/hidraw-v1"; }

private:
    FakeFeatureTransport t_;
    RongYuanBoard kb_;
};

// The v2 backend on test::FakeKeyboard.
class V2Session : public Session {
public:
    V2Session(test::FakeKeyboard &fake, std::mutex &mutex) : kb_(t_)
    {
        t_.respond = [&fake, &mutex](const Bytes &w) {
            std::lock_guard lock(mutex);
            return fake(w);
        };
    }
    Board &board() override { return kb_; }
    std::string path() const override { return "/dev/hidraw-v2"; }

private:
    test::FakeTransport t_;
    ByTechBoard kb_;
};

// Automatic with both boards plugged opens the v2, as akko::chooseBoard does; the v1 once the
// v2 is gone (v2 null or *v2Plugged false).
SessionFactory swappedSessions(test::FakeKeyboard *v2, FakeRy &v1, std::mutex &mutex,
                               const std::atomic<bool> *v2Plugged = nullptr)
{
    return [v2, &v1, &mutex, v2Plugged](const std::string &) -> std::unique_ptr<Session> {
        if (v2 && (!v2Plugged || *v2Plugged))
            return std::make_unique<V2Session>(*v2, mutex);
        return std::make_unique<V1Session>(v1, mutex);
    };
}

QVariantMap macroRecord(const QString &name, int usage)
{
    return {{"name", name},
            {"steps", QVariantList{QVariantMap{{"press", true}, {"usage", usage}, {"delay", 30}},
                                   QVariantMap{{"press", false}, {"usage", usage}, {"delay", 20}}}}};
}

#define QCOMPARE_FRAME(actual, expected) QCOMPARE(QByteArray(reinterpret_cast<const char *>((actual).data()), 64).toHex(' '), QByteArray(reinterpret_cast<const char *>(hex(expected).data()), 64).toHex(' '))

}  // namespace

class RongyuanBoardTests : public QObject {
    Q_OBJECT

private slots:
    // ---- The model and opening it ----

    void openBoardV1()
    {
        FakeFeatureTransport ft;
        const auto board = openBoard(*findModel(kModelTac75heV1), ft);
        QVERIFY(dynamic_cast<RongYuanBoard *>(board.get()));
        QCOMPARE(QString::fromStdString(board->model().id), QString("tac75he-v1"));
        QVERIFY(ft.sent.empty());  // opening sends nothing
    }

    void modelFlags()
    {
        const Model &m = *findModel(kModelTac75heV1);
        QCOMPARE(int(m.effects.size()), 26);
        QCOMPARE(m.customEffect, 13);
        QCOMPARE(QString::fromStdString(m.effect(13)->name), QString("User picture"));
        QCOMPARE(m.layerCount(), 2);
        QCOMPARE(m.maxProfiles, 4);
        QCOMPARE(m.maxBrightness, 4);
        QCOMPARE(m.maxSpeed, 4);
        QCOMPARE(m.pollingRateHz(0), 8000);
        QCOMPARE(m.pollingRateHz(6), 125);
        QCOMPARE(m.visualiserBands, 16);
        QVERIFY(m.has(BaseSetting::PollingRate) && !m.has(BaseSetting::WinKeyLock));
        QVERIFY(m.has(AdvancedType::Dks) && m.has(AdvancedType::Socd));
        QVERIFY(!m.has(AdvancedType::ModTap) && !m.has(AdvancedType::Toggle) && !m.has(AdvancedType::MultiPoint));
        QVERIFY(m.has(ActionKind::Lighting) && m.has(ActionKind::Layer) && !m.has(ActionKind::System));
        QVERIFY(m.travel && m.perKeyColors && m.calibration && m.layerReset && m.macros);
        QVERIFY(!m.mural && m.provisional && m.open);
    }

    // ---- Requests and answers ----

    void queriesAsOnOurBoard()
    {
        Rig r;
        QCOMPARE(r.kb.profile(), 0);
        QCOMPARE(r.t.sent.size(), std::size_t(1));
        QCOMPARE(r.t.sent[0].first, std::uint8_t(0));
        QCOMPARE(r.t.sent[0].second, Bytes(fixture("GET 84").request.begin(), fixture("GET 84").request.end()));
        r.kb.lighting();
        QCOMPARE(r.t.sent[1].second, Bytes(fixture("GET 87").request.begin(), fixture("GET 87").request.end()));
        r.kb.readKey(0, id("Esc"));
        QCOMPARE(r.t.sent.back().second,
                 Bytes(fixture("GET_KEYMATRIX l0 p0").request.begin(), fixture("GET_KEYMATRIX l0 p0").request.end()));
    }

    void staleReadsAreReadAgain()
    {
        Rig r;
        r.t.staleReads = 1;  // every first read returns the previous report
        QCOMPARE(r.kb.lighting()[Lighting::Effect], std::uint8_t(1));
        QCOMPARE(r.kb.profile(), 0);
        QCOMPARE(r.kb.firmwareVersion(), std::uint16_t(0x0502));
        // Paged reads: the previous page is never taken for the next one.
        const auto layer = r.kb.readLayer(0);
        QCOMPARE(layer.size(), std::size_t(kKeyCount));
        for (const auto &[key, action] : layer)
            if (key == id("Esc"))
                QCOMPARE(action, keyAction(0x29));
        QCOMPARE(r.t.sent.size(), std::size_t(1 + 1 + 1 + 8));  // one request each (84 read once), no resend
    }

    void writeStillInTheBufferIsNotAnAnswer()
    {
        Rig r;
        r.fake.echoWrites = true;
        r.kb.setProfile(1);  // 04 echoed back, then 84
        QCOMPARE(r.fake.profile, 1);
    }

    void noAnswerThrows()
    {
        Rig r;
        r.fake.silent = {0x84};
        try {
            r.kb.profile();
            QFAIL("expected an error");
        } catch (const Error &e) {
            QCOMPARE(QString(e.what()), QString("no response to command 84"));
        }
        QCOMPARE(r.t.sent.size(), std::size_t(1 + kFast.retries));
        QCOMPARE(r.t.gets, (1 + kFast.retries) * kFast.reads);
    }

    void pagedRequestReadBackIsNotAnAnswer()
    {
        Rig r;
        r.fake.answerPagedWithRequest = true;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.readKey(0, id("Esc")));
    }

    // As on our board: until it gets to a request, a read returns the request itself.
    void unprocessedRequestIsReadAgain()
    {
        FakeRy fake;
        FakeFeatureTransport t;
        t.respond = std::ref(fake);
        t.staleIsRequest = true;
        t.staleReads = 4;
        RongYuanTiming timing = kFast;
        timing.sameAsRequestMs = 5000;  // never reached: the answers differ from the requests
        timing.answerMs = 10000;
        RongYuanBoard kb(t, timing);
        fake.profile = 2;  // 84 on profile 1 would read as the request: see the next test
        fake.keymatrix[2] = fake.keymatrix[0];
        QCOMPARE(kb.profile(), 2);
        QCOMPARE(kb.lighting()[Lighting::Effect], std::uint8_t(1));
        const auto layer = kb.readLayer(0);
        for (const auto &[key, action] : layer)
            if (key == id("Esc"))
                QCOMPARE(action, keyAction(0x29));
        QCOMPARE(t.sent.size(), std::size_t(1 + 1 + 8));  // one request each (84 read once), no resend
    }

    // 84 on profile 1 answers byte for byte as sent: taken only once the board had time to answer.
    void answerEqualToRequestIsTakenAfterAWait()
    {
        FakeRy fake;
        FakeFeatureTransport t;
        t.respond = std::ref(fake);
        RongYuanTiming timing = kFast;
        timing.sameAsRequestMs = 30;
        timing.answerMs = 60;
        RongYuanBoard kb(t, timing);
        QElapsedTimer clock;
        clock.start();
        QCOMPARE(kb.profile(), 0);
        QVERIFY(clock.elapsed() >= 30);
        QCOMPARE(t.sent.size(), std::size_t(1));
        fake.profile = 1;
        clock.restart();
        QCOMPARE(kb.profile(), 1);  // differs from the request: taken at once
        QVERIFY(clock.elapsed() < 30);
    }

    // A read while the board writes the answer: request and answer mixed. Not taken until it
    // reads the same twice.
    void halfWrittenAnswerIsReadAgain()
    {
        Rig r;
        r.t.respond = [&](std::uint8_t id, const Bytes &d) {
            auto v = r.fake(id, d);
            if (!d.empty() && d[0] == 0x87) {
                Bytes half = d;
                std::copy_n(v[0].begin(), 2, half.begin());  // effect written, the rest not yet
                v.insert(v.begin(), half);
            }
            return v;
        };
        const auto l = r.kb.lighting();
        QCOMPARE(l[Lighting::Effect], std::uint8_t(1));
        QCOMPARE(l[Lighting::Brightness], std::uint8_t(4));
        QCOMPARE(r.t.sent.size(), std::size_t(1));
    }

    void setProfileWaitsForTheBoard()
    {
        FakeRy fake;
        FakeFeatureTransport t;
        t.respond = std::ref(fake);
        RongYuanTiming timing = kFast;
        timing.profileDelayMs = 20;
        RongYuanBoard kb(t, timing);
        QElapsedTimer clock;
        clock.start();
        kb.setProfile(2);
        QVERIFY(clock.elapsed() >= 20);
        QCOMPARE(fake.profile, 2);
        QCOMPARE(t.sent.size(), std::size_t(2));  // 04, then 84
    }

    // ---- Profiles ----

    void profiles()
    {
        Rig r;
        QCOMPARE(r.kb.profileCount(), 4);
        QVERIFY(r.t.sent.empty());
        r.kb.setProfile(2);
        QCOMPARE(r.fake.writes.size(), std::size_t(1));
        QCOMPARE_FRAME(r.fake.writes[0], "04 02 00 00 00 00 00 f9");
        QCOMPARE(r.kb.profile(), 2);
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setProfile(4));
        QVERIFY(!r.kb.profileName(0));
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setProfileName(0, "Game"));
        QCOMPARE(r.fake.writes.size(), std::size_t(1));

        r.fake.ignoreWrites = true;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setProfile(0));
    }

    // The tables of the active profile are read with 84 asked once per Board object (each 84 on
    // profile 1 costs sameAsRequestMs), and a switch moves them to the new profile.
    void activeProfileAskedOnce()
    {
        Rig r;
        const auto count84 = [&] {
            return std::count_if(r.t.sent.begin(), r.t.sent.end(), [](const auto &s) { return !s.second.empty() && s.second[0] == 0x84; });
        };
        r.kb.readLayer(0);
        r.kb.readLayer(1);
        r.kb.readKey(0, r.kb.readLayer(0).front().first);
        QCOMPARE(count84(), 1);
        r.kb.setProfile(2);
        QCOMPARE(count84(), 2);  // the read back
        r.kb.readLayer(0);
        QCOMPARE(count84(), 2);
        const auto last8a = std::find_if(r.t.sent.rbegin(), r.t.sent.rend(), [](const auto &s) { return !s.second.empty() && s.second[0] == 0x8a; });
        QVERIFY(last8a != r.t.sent.rend());
        const auto want = ry::getKeymatrix(2, 0, ry::kKeymatrixPages - 1);
        QCOMPARE(last8a->second, Bytes(want.begin(), want.end()));  // profile 3's table
    }

    // ---- Lighting ----

    void lightingReadsOurBoard()
    {
        Rig r;
        const Lighting l = r.kb.lighting();  // 87 01 02 04 07 ff ff ff
        QCOMPARE(l[Lighting::Effect], std::uint8_t(1));
        QCOMPARE(l[Lighting::ColorMode], std::uint8_t(7));  // nibble 7 = rainbow (their code)
        QCOMPARE(l[Lighting::Red], std::uint8_t(0xff));
        QCOMPARE(l[Lighting::Brightness], std::uint8_t(4));
        QCOMPARE(l[Lighting::Speed], std::uint8_t(2));  // wire 2, inverted 4 - 2
    }

    void setLighting()
    {
        Rig r;
        Lighting l;
        l.bytes = {4, 0, 0xff, 0x00, 0x00, 3, 1};  // Wave, red, brightness 3, speed 1
        r.kb.setLighting(l);
        QCOMPARE(r.fake.writes.size(), std::size_t(1));
        // speed 1 = wire 3; option = direction 0, colour mode 8 (one colour); Bit8 checksum
        QCOMPARE_FRAME(r.fake.writes[0], "07 04 03 03 08 ff 00 00 e7");
        QCOMPARE(r.kb.lighting(), l);

        l[Lighting::ColorMode] = 7;
        r.kb.setLighting(l);
        QCOMPARE(r.fake.led[3], std::uint8_t(0x07));

        const auto before = r.fake.writes.size();
        l[Lighting::Brightness] = 5;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setLighting(l));
        l[Lighting::Brightness] = 4;
        l[Lighting::Effect] = 26;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setLighting(l));
        QCOMPARE(r.fake.writes.size(), before);

        r.fake.ignoreWrites = true;
        l[Lighting::Effect] = 2;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setLighting(l));
    }

    void setEffect()
    {
        Rig r;
        r.fake.led = {0x01, 0x02, 0x04, 0x37, 0xff, 0xff, 0xff};  // direction 3, rainbow
        r.kb.setEffect(13);  // User picture: slot 0 in the high nibble
        QCOMPARE_FRAME(r.fake.writes[0], "07 0d 02 04 07 ff ff ff e1");
        r.kb.setEffect(22);  // Music bars: rainbow is 8 there
        QCOMPARE(r.fake.led[0], std::uint8_t(22));
        QCOMPARE(r.fake.led[3], std::uint8_t(0x08));
        QCOMPARE(r.kb.lighting()[Lighting::ColorMode], std::uint8_t(7));
        r.fake.led[3] = 0x04;  // bars in the RGB colour
        QCOMPARE(r.kb.lighting()[Lighting::ColorMode], std::uint8_t(0));
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setEffect(26));
    }

    // ---- Device and settings ----

    void firmwareAndPollingRate()
    {
        Rig r;
        QCOMPARE(r.kb.firmwareVersion(), std::uint16_t(0x0502));
        QCOMPARE(QString::fromStdString(formatFirmware(r.kb.firmwareVersion())), QString("v5.02"));
        QCOMPARE(r.kb.baseFunctions().pollingRate, std::uint8_t(0));  // 8000 Hz, as read
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::PollingRate, 3), 3);
        QCOMPARE_FRAME(r.fake.writes[0], "03 00 03 00 00 00 00 f9");
        QCOMPARE(r.kb.model().pollingRateHz(r.kb.baseFunctions().pollingRate), 1000);
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::PollingRate, 7));
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::WinKeyLock, 1));
        QCOMPARE(r.fake.writes.size(), std::size_t(1));
    }

    // 86, 89 and 91 as our board answers them (rongyuan-reads.txt).
    void baseFunctionsReadEverySetting()
    {
        Rig r;
        BaseFunctions want;
        want.pollingRate = 0;
        want.debounce = 0;
        want.idleSleepBt = want.idleSleep24g = 120;
        want.deepSleepBt = 900;
        want.deepSleep24g = 600;
        QVERIFY(r.kb.baseFunctions() == want);
        r.fake.debounce = 12;
        r.fake.options = {1, 1, 1, 4, 1};
        const BaseFunctions b = r.kb.baseFunctions();
        QCOMPARE(b.debounce, 12);
        QVERIFY(b.antiMistouch && b.wasdSwap);
        QCOMPARE(b.rtStability, 4);
        QVERIFY(r.fake.writes.empty());
    }

    void debounceWritesThenReadsBack()
    {
        Rig r;
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::Debounce, 5), 5);
        QCOMPARE(r.fake.writes.size(), std::size_t(1));
        QCOMPARE_FRAME(r.fake.writes[0], "06 05 00 00 00 00 00 f4");
        QCOMPARE(r.kb.baseFunctions().debounce, 5);
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::Debounce, 50), 50);
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::Debounce, 51));
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::Debounce, -1));
        QCOMPARE(r.fake.writes.size(), std::size_t(2));
        r.fake.ignoreWrites = true;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::Debounce, 7));
    }

    // 09 carries five fields: the ones not changed go back as read (os, fnLayer included).
    void optionsWriteBackTheWholeSet()
    {
        Rig r;
        r.fake.options = {1, 1, 0, 2, 0};  // macOS, alternate layer, RT stability 50 ms
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::WasdSwap, 1), 1);
        QCOMPARE_FRAME(r.fake.writes.back(), "09 01 01 00 02 01 00 f1");
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::AntiMistouch, 1), 1);
        QCOMPARE_FRAME(r.fake.writes.back(), "09 01 01 01 02 01 00 f0");
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::RtStability, 5), 5);
        QCOMPARE_FRAME(r.fake.writes.back(), "09 01 01 01 05 01 00 ed");
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::WasdSwap, 0), 0);
        QCOMPARE_FRAME(r.fake.writes.back(), "09 01 01 01 05 00 00 ee");
        QCOMPARE(r.fake.writes.size(), std::size_t(4));
        const BaseFunctions b = r.kb.baseFunctions();
        QVERIFY(b.antiMistouch && !b.wasdSwap);
        QCOMPARE(b.rtStability, 5);
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::RtStability, 6));
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::WasdSwap, 2));
        QCOMPARE(r.fake.writes.size(), std::size_t(4));
        r.fake.ignoreWrites = true;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::AntiMistouch, 0));
    }

    // 11 carries the four times: one changes, the others go back as read.
    void sleepWritesOneTimeOfFour()
    {
        Rig r;
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::IdleSleep24g, 300), 300);
        QCOMPARE(r.fake.writes.size(), std::size_t(1));
        QCOMPARE_FRAME(r.fake.writes[0], "11 00 00 00 00 00 00 ee 78 00 2c 01 84 03 58 02");
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::DeepSleepBt, 0), 0);  // never
        QCOMPARE_FRAME(r.fake.writes[1], "11 00 00 00 00 00 00 ee 78 00 2c 01 00 00 58 02");
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::IdleSleepBt, 65535), 65535);
        QCOMPARE(r.kb.setBaseSetting(BaseSetting::DeepSleep24g, 1), 1);
        const BaseFunctions b = r.kb.baseFunctions();
        QCOMPARE(b.idleSleepBt, 65535);
        QCOMPARE(b.idleSleep24g, 300);
        QCOMPARE(b.deepSleepBt, 0);
        QCOMPARE(b.deepSleep24g, 1);
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setBaseSetting(BaseSetting::DeepSleep24g, 65536));
        QCOMPARE(r.fake.writes.size(), std::size_t(4));
    }

    // The app's copy takes them, a whole-keyboard restore writes back only those that differ,
    // before the polling rate, and the diff sees each one.
    void newSettingsInTheCopyAndTheRestore()
    {
        Rig r;
        const Model &v1 = r.kb.model();
        const KeyboardData now = readKeyboard(r.kb);
        QCOMPARE(now.base.idleSleepBt, 120);
        MemoryBoard edit(v1, now);
        QCOMPARE(edit.setBaseSetting(BaseSetting::Debounce, 8), 8);
        QCOMPARE(edit.setBaseSetting(BaseSetting::RtStability, 3), 3);
        QCOMPARE(edit.setBaseSetting(BaseSetting::WasdSwap, 1), 1);
        QCOMPARE(edit.setBaseSetting(BaseSetting::DeepSleep24g, 1800), 1800);
        QCOMPARE(edit.setBaseSetting(BaseSetting::PollingRate, 3), 3);
        QVERIFY_THROWS_EXCEPTION(Error, edit.setBaseSetting(BaseSetting::Debounce, 51));
        QVERIFY_THROWS_EXCEPTION(Error, edit.setBaseSetting(BaseSetting::WinKeyLock, 1));
        QCOMPARE(edit.baseFunctions().deepSleep24g, 1800);
        for (BaseSetting s : v1.baseSettings) {
            KeyboardData one = now;
            setBaseValue(one.base, s, baseValue(now.base, s) ^ 1);
            QVERIFY(!sameKeyboard(one, now, v1));
        }

        const auto plan = planKeyboard(edit.data(), now, v1);
        const std::vector<std::pair<BaseSetting, int>> settings{
            {BaseSetting::Debounce, 8}, {BaseSetting::WasdSwap, 1}, {BaseSetting::RtStability, 3},
            {BaseSetting::DeepSleep24g, 1800}, {BaseSetting::PollingRate, 3}};
        QCOMPARE(plan.settings, settings);
        QCOMPARE(plan.size(), settings.size());
        const auto m = r.mark();
        QVERIFY(applyKeyboard(r.kb, edit.data(), plan, now.active));
        std::vector<int> commands;
        for (const auto &w : r.since(m))
            commands.push_back(w[0]);
        QCOMPARE(commands, (std::vector<int>{0x06, 0x09, 0x09, 0x11, 0x03}));
        QCOMPARE(r.fake.debounce, std::uint8_t(8));
        QCOMPARE(r.fake.options, (std::array<std::uint8_t, 5>{0, 0, 0, 3, 1}));
        QCOMPARE(r.fake.pollCode, std::uint8_t(3));
        QCOMPARE(r.kb.baseFunctions().deepSleep24g, 1800);
        QCOMPARE(r.kb.baseFunctions().idleSleepBt, 120);  // the others as read
    }

    // ---- Keymap ----

    void readLayersOfOurBoard()
    {
        Rig r;
        for (const auto &[key, action] : r.kb.readLayer(0)) {
            QCOMPARE(action, factoryAction(0, key));  // the BY Tech board's factory keymap
        }
        std::map<std::uint16_t, Action> fn;
        for (const auto &[key, action] : r.kb.readLayer(1))
            fn[key] = action;
        QCOMPARE(fn[id("F1")], consumerAction(0x194));
        QCOMPARE(fn[id("G")], (Action{0x09, 0x00, 0x00, 0x00}));  // profile 1
        QCOMPARE(fn[id("Up")], lightingAction(LightingTarget::Brightness, LightingStep::Increase));
        QCOMPARE(fn[id("`")], (Action{0xea, 0x02, 0x00, 0x00}));  // 0a 02 kept raw
        QCOMPARE(fn[id("Q")], keyAction(0x14));                   // empty: does what Default does
        QCOMPARE(r.kb.readKey(1, id("F1")), consumerAction(0x194));
        QCOMPARE_FRAME(r.t.sent.back().second, "90 00 00 ff 00 00 00 70");
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.readLayer(2));
    }

    // An empty Fn entry falls through to Default: it reads as Default's action, writing that
    // action makes it empty again, and Unbound can't be written over a bound Default key.
    void transparentFnKeys()
    {
        Rig r;
        const auto q = std::size_t(indexOf("Q"));
        QCOMPARE(r.fake.fn[0][0][q], Config{});
        QCOMPARE(r.kb.readKey(1, id("Q")), keyAction(0x14));
        const ry::Frame page = ry::getKeymatrix(0, 0, int(q) / ry::kKeysPerPage);  // Default's page
        QVERIFY(r.t.sent.back().second == Bytes(page.begin(), page.end()));
        r.fake.keymatrix[0][0][q] = {0x00, 0x00, 0x15, 0x00};  // Default changes, Fn follows
        QCOMPARE(r.kb.readKey(1, id("Q")), keyAction(0x15));

        QCOMPARE(r.kb.setKey(1, id("Q"), keyAction(0x05)), keyAction(0x05));
        QCOMPARE(r.fake.fn[0][0][q], (Config{0x00, 0x00, 0x05, 0x00}));
        QCOMPARE(r.kb.setKey(1, id("Q"), keyAction(0x15)), keyAction(0x15));
        QVERIFY(r.fake.writes.back() == ry::setFnKey(0, 0, int(q), Config{}));
        QCOMPARE(r.fake.fn[0][0][q], Config{});

        const auto before = r.mark();
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setKey(1, id("Q"), kUnbound));
        QCOMPARE(r.mark(), before);
        r.fake.keymatrix[0][0][q] = {};
        QCOMPARE(r.kb.setKey(1, id("Q"), kUnbound), kUnbound);  // unbound on both: still empty
        QCOMPARE(r.fake.fn[0][0][q], Config{});

        // Read, then write every key back: nothing is written (F11 = Default's, explicit, stays).
        Rig w;
        QCOMPARE(w.fake.fn[0][0][std::size_t(indexOf("F11"))], w.fake.keymatrix[0][0][std::size_t(indexOf("F11"))]);
        for (const auto &[key, action] : w.kb.readLayer(1))
            QCOMPARE(w.kb.setKey(1, key, action), action);
        QCOMPARE(w.fake.writes.size(), std::size_t(0));
    }

    // Factory actions are the v1's own (our board's read), not the v2's.
    void factoryActions()
    {
        const Model &v1 = *findModel(kModelTac75heV1), &v2 = *findModel(kModelTac75heV2);
        Rig r;
        for (int l = 0; l < 2; ++l)
            for (const auto &[key, action] : r.kb.readLayer(l))
                QCOMPARE(v1.factoryAction(l, key), action);
        QCOMPARE(v1.factoryAction(1, id("F1")), consumerAction(0x194));
        QCOMPARE(v1.factoryAction(1, id("1")), keyAction(0x1e));            // empty: Default's
        QCOMPARE(v1.factoryAction(1, id("`")), (Action{0xea, 0x02, 0x00, 0x00}));  // raw
        QVERIFY_THROWS_EXCEPTION(Error, v1.factoryAction(2, id("A")));
        for (int l = 0; l < 3; ++l)
            for (auto key : keyReadOrder())
                QCOMPARE(v2.factoryAction(l, key), factoryAction(l, key));
    }

    // magctl on the v1: factory values and 'factory' writes come from the v1's tables.
    void cliFactoryOnV1()
    {
        Rig r;
        QTemporaryDir dir;
        const std::string state = (dir.path() + "/state.json").toStdString();
        auto run = [&](std::vector<std::string> args) {
            const auto p = cli::parseArgs(args);
            return QString::fromStdString(cli::execute(r.kb, *p.command, state));
        };
        auto entry = [](const char *name, const Action &a) {
            return QString("{\"key\": \"%1\", \"action\": \"%2\", \"factory\": \"%2\"}")
                .arg(QString::asprintf("%02x", id(name)), QString::fromStdString(actionHex(a)));
        };
        const QString fn = run({"keymap", "fn"});
        QVERIFY2(fn.contains(entry("1", keyAction(0x1e))), qPrintable(fn));
        QVERIFY2(fn.contains(entry("F1", consumerAction(0x194))), qPrintable(fn));
        r.fake.fn[0][0][std::size_t(indexOf("F1"))] = {0x00, 0x00, 0x05, 0x00};
        const QString key = run({"key", "fn", QString::asprintf("%02x", id("F1")).toStdString(), "factory"});
        QVERIFY2(key.contains(QString::fromStdString(actionHex(consumerAction(0x194)))), qPrintable(key));
        QCOMPARE(r.fake.fn[0][0][std::size_t(indexOf("F1"))], (Config{0x03, 0x00, 0x94, 0x01}));
        // A key empty at the factory goes back to empty, following Default.
        r.fake.fn[0][0][std::size_t(indexOf("1"))] = {0x00, 0x00, 0x05, 0x00};
        run({"key", "fn", QString::asprintf("%02x", id("1")).toStdString(), "factory"});
        QCOMPARE(r.fake.fn[0][0][std::size_t(indexOf("1"))], Config{});
    }

    // magctl settings on the v1: its settings after the four every model prints, set by name.
    void cliSettingsOnV1()
    {
        Rig r;
        QTemporaryDir dir;
        const std::string state = (dir.path() + "/state.json").toStdString();
        auto run = [&](std::vector<std::string> args) {
            const auto p = cli::parseArgs(args);
            return QString::fromStdString(cli::execute(r.kb, *p.command, state));
        };
        QCOMPARE(run({"settings"}),
                 QString("{\"connected\": true, \"winKeyLock\": false, \"pollingRate\": 8000, \"comboOptimization\": true, "
                         "\"adaptiveCalibration\": true, \"debounce\": 0, \"wasdSwap\": false, \"antiMistouch\": false, "
                         "\"rtStability\": 0, \"idleSleepBt\": 120, \"idleSleep24g\": 120, \"deepSleepBt\": 900, "
                         "\"deepSleep24g\": 600, \"restarting\": false}\n"));
        QVERIFY(r.fake.writes.empty());
        QVERIFY(run({"settings", "debounce", "12"}).contains("\"debounce\": 12,"));
        QCOMPARE(r.fake.debounce, std::uint8_t(12));
        QVERIFY(run({"settings", "Wasd-Swap", "on"}).contains("\"wasdSwap\": true,"));
        QVERIFY(run({"settings", "anti-mistouch", "on"}).contains("\"antiMistouch\": true,"));
        QVERIFY(run({"settings", "rt-stability", "3"}).contains("\"rtStability\": 3,"));
        QCOMPARE(r.fake.options, (std::array<std::uint8_t, 5>{0, 0, 1, 3, 1}));
        const QString slept = run({"settings", "idle-sleep-24g", "300"});
        QVERIFY(slept.contains("\"idleSleepBt\": 120, \"idleSleep24g\": 300,"));
        QVERIFY(slept.endsWith("\"restarting\": false}\n"));
        const auto m = r.mark();
        run({"settings", "debounce", "12"});  // unchanged: not written
        QVERIFY(r.since(m).empty());
        QVERIFY_THROWS_EXCEPTION(Error, run({"settings", "debounce", "51"}));
        QVERIFY_THROWS_EXCEPTION(Error, run({"settings", "rt-stability", "6"}));
        QVERIFY_THROWS_EXCEPTION(Error, run({"settings", "deep-sleep-bt", "65536"}));
        QVERIFY(r.since(m).empty());
        for (std::vector<std::string> bad : {std::vector<std::string>{"settings", "debounce", "-1"},
                                             {"settings", "debounce", "fast"}, {"settings", "wasd-swap", "1"}})
            QCOMPARE(cli::parseArgs(bad).exitCode, 2);
    }

    void rawActions()
    {
        const Config c{0x0e, 0x01, 0x02, 0x03};
        QCOMPARE(RongYuanBoard::rawAction(c), (Action{0xee, 0x01, 0x02, 0x03}));
        QCOMPARE(*RongYuanBoard::rawConfig(RongYuanBoard::rawAction(c)), c);
        QCOMPARE(actionKind(RongYuanBoard::rawAction(c)), ActionKind::Unknown);
        QVERIFY(!RongYuanBoard::rawConfig(kUnbound));
        QVERIFY(!RongYuanBoard::rawConfig(keyAction(0x04)));
    }

    void setKey()
    {
        Rig r;
        QCOMPARE(r.kb.setKey(0, id("A"), keyAction(0x05)), keyAction(0x05));
        QCOMPARE(r.fake.writes.size(), std::size_t(1));
        QCOMPARE_FRAME(r.fake.writes[0], "0a 00 09 00 00 01 00 eb 00 00 05 00");  // profile 0, A = 9, commit, layer 0

        // A config Magnetar can't name goes back as it was.
        const Action raw = r.kb.readKey(1, id("`"));
        r.kb.setKey(1, id("Esc"), raw);
        QCOMPARE_FRAME(r.fake.writes[1], "10 00 00 00 00 00 00 ef 0a 02 00 00");

        // A macro bound "Times 3": the count goes into slot 0 (repeat 5 on our board) first.
        const Action times3 = macroAction({0, MacroLoop::Times, 3});
        QCOMPARE(r.kb.setKey(0, id("S"), times3), times3);
        QCOMPARE(r.sent(0x0b).size(), std::size_t(1));
        QCOMPARE(r.fake.macros[0], std::uint8_t(3));
        QCOMPARE(r.fake.keymatrix[0][0][std::size_t(indexOf("S"))], (Config{0x09, 0x00, 0x00, 0x00}));
        QCOMPARE(r.kb.readKey(0, id("S")), times3);

        const auto before = r.fake.writes.size();
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setKey(0, id("A"), layerAction(1)));  // no Fn1 here
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setKey(2, id("A"), keyAction(0x04)));
        QCOMPARE(r.fake.writes.size(), before);

        r.fake.ignoreWrites = true;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setKey(0, id("A"), keyAction(0x06)));
    }

    void factoryTablesAreOurBoardsRead()
    {
        const Bytes l0 = joined("GET_KEYMATRIX l0", 8), f0 = joined("GET_FN sys0", 8);
        for (int i = 0; i < ry::kMatrixSize; ++i) {
            QCOMPARE(RongYuanBoard::factoryConfig(0, i), (Config{l0[4 * i], l0[4 * i + 1], l0[4 * i + 2], l0[4 * i + 3]}));
            QCOMPARE(RongYuanBoard::factoryConfig(1, i), (Config{f0[4 * i], f0[4 * i + 1], f0[4 * i + 2], f0[4 * i + 3]}));
        }
    }

    void resetLayer()
    {
        Rig r;
        r.fake.keymatrix[0][0][std::size_t(indexOf("A"))] = {0x00, 0x00, 0x05, 0x00};
        r.fake.keymatrix[0][0][std::size_t(indexOf("B"))] = {0x00, 0x00, 0x04, 0x00};
        const auto layer = r.kb.resetLayer(0);
        QCOMPARE(r.fake.writes.size(), std::size_t(2));  // only what differs
        QCOMPARE(r.fake.writes[0][5], std::uint8_t(0));  // no commit…
        QCOMPARE(r.fake.writes[1][5], std::uint8_t(1));  // …until the last one
        for (const auto &[key, action] : layer)
            if (key == id("A"))
                QCOMPARE(action, keyAction(0x04));

        r.fake.fn[0][0][std::size_t(indexOf("F1"))] = {};
        r.kb.resetLayer(1);
        QCOMPARE(r.sent(0x10).size(), std::size_t(1));
        QCOMPARE(r.fake.fn[0][0][std::size_t(indexOf("F1"))], (Config{0x03, 0x00, 0x94, 0x01}));
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.resetLayer(2));
    }

    // ---- Travel ----

    void readTravelOfOurBoard()
    {
        Rig r;
        const auto all = r.kb.readTravel();
        QCOMPARE(all.size(), std::size_t(kKeyCount));
        for (const auto &t : all) {
            QCOMPARE(t.actuation, std::uint16_t(360));  // 1.8 mm
            QVERIFY(!t.rapidTrigger);
            QVERIFY(t.deadZones);  // bottom dead zone 60 (0.3 mm)
            QCOMPARE(t.deadBottom, std::uint16_t(60));
            QCOMPARE(t.deadTop, std::uint16_t(0));
        }
    }

    void setTravel()
    {
        Rig r;
        KeyTravel a = r.kb.readTravel(std::vector<std::uint16_t>{id("A")})[0];
        a.actuation = 400;
        auto m = r.mark();
        auto back = r.kb.setTravel(TravelPart::Actuation, std::span(&a, 1));
        QCOMPARE(back[0].actuation, std::uint16_t(400));
        auto w = r.since(m);
        QCOMPARE(w.size(), std::size_t(2));
        QCOMPARE_FRAME(w[0], "65 00 00 09 00 00 00 91 90 01");  // press, A = 9
        QCOMPARE_FRAME(w[1], "65 01 00 09 01 00 00 8f 90 01");  // release follows, commits
        QCOMPARE(r.fake.u16(mag::kLift, 9), std::uint16_t(400));

        a.rapidTrigger = true;
        a.press = 20;
        a.release = 30;
        m = r.mark();
        back = r.kb.setTravel(TravelPart::RapidTrigger, std::span(&a, 1));
        QVERIFY(back[0].rapidTrigger);
        w = r.since(m);
        QCOMPARE(w.size(), std::size_t(3));
        QCOMPARE(w[0][1], mag::kRtPress);
        QCOMPARE(w[1][1], mag::kRtLift);
        QCOMPARE_FRAME(w[2], "65 07 00 09 01 00 00 89 80");  // mode | Rapid Trigger, commits
        QCOMPARE(back[0].actuation, std::uint16_t(400));     // other parts untouched

        a.deadZones = false;
        m = r.mark();
        back = r.kb.setTravel(TravelPart::DeadZones, std::span(&a, 1));
        QVERIFY(!back[0].deadZones);
        QCOMPARE(r.since(m).size(), std::size_t(1));  // bottom 60 → 0; top already 0

        KeyTravel bad = a;
        bad.actuation = 10;
        m = r.mark();
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setTravel(TravelPart::Actuation, std::span(&bad, 1)));
        QCOMPARE(r.since(m).size(), std::size_t(0));

        r.fake.ignoreWrites = true;
        a.actuation = 500;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setTravel(TravelPart::Actuation, std::span(&a, 1)));
    }

    // `fb` (their top dead zone) holds values that drift on their own on ours (257, then 680, then
    // 640 on one key): it isn't read, so the last known state matches the board on every connect.
    void topDeadZoneTableIsIgnored()
    {
        Rig r;
        r.fake.setU16(mag::kTopDead, 9, 257);
        const KeyTravel a = r.kb.readTravel(std::vector<std::uint16_t>{id("A")})[0];
        QCOMPARE(a.deadTop, std::uint16_t(0));
        QVERIFY(a.deadZones);  // bottom 60
        r.fake.setU16(mag::kTopDead, 9, 680);
        QVERIFY(r.kb.readTravel(std::vector<std::uint16_t>{id("A")})[0] == a);
        QVERIFY(r.kb.readTravel() == r.kb.readTravel());

        KeyTravel top = a;
        top.deadTop = 20;
        auto m = r.mark();
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setTravel(TravelPart::DeadZones, std::span(&top, 1)));
        QCOMPARE(r.since(m).size(), std::size_t(0));

        KeyTravel bottom = a;
        bottom.deadBottom = 80;
        m = r.mark();
        QCOMPARE(r.kb.setTravel(TravelPart::DeadZones, std::span(&bottom, 1))[0].deadBottom, std::uint16_t(80));
        const auto w = r.since(m);
        QCOMPARE(w.size(), std::size_t(1));
        QCOMPARE(w[0][1], mag::kBottomDead);  // never `fb`
        QCOMPARE(r.fake.u16(mag::kTopDead, 9), std::uint16_t(680));
    }

    // ---- Per-key colours ----

    void colors()
    {
        Rig r;
        const std::uint16_t keys[] = {id("Esc"), id("Enter")};
        for (const auto &c : r.kb.readColors(keys))
            QCOMPARE(c.rgb, (std::array<std::uint8_t, 3>{0, 0, 0}));
        const KeyColor want[] = {{id("Esc"), {0xff, 0x00, 0x00}}, {id("Enter"), {0x00, 0xff, 0x00}}};
        const auto back = r.kb.setColors(want);
        QCOMPARE(back[0], want[0]);
        QCOMPARE(back[1], want[1]);
        const auto w = r.sent(0x0c);
        QCOMPARE(w.size(), std::size_t(7));
        QCOMPARE_FRAME(w[0], "0c 00 ff 00 38 00 00 bc ff 00 00");  // slot 0, page 0, 56 bytes: Esc = index 0
        QCOMPARE(w[6][3], std::uint8_t(6));
        QCOMPARE(w[6][4], std::uint8_t(42));
        QCOMPARE(w[6][5], std::uint8_t(1));  // last page
        const auto enter = std::size_t(indexOf("Enter")) * 3;
        QCOMPARE(r.fake.userpic[0][enter + 1], std::uint8_t(0xff));

        r.fake.ignoreWrites = true;
        const KeyColor blue{id("Esc"), {0x00, 0x00, 0xff}};
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setColors(std::span(&blue, 1)));
    }

    // ---- Advanced keys ----

    void noAdvancedKeysOnOurBoard()
    {
        Rig r;  // Snap Tap page 0 reads 00 00 0b: no key names its partner back
        QVERIFY(r.kb.advancedKeyList().empty());
        QVERIFY(r.kb.readAdvancedKeys().empty());
        QCOMPARE(r.kb.readAdvanced(id("Esc")).type, AdvancedType::None);
    }

    void snapTap()
    {
        Rig r;
        AdvancedKey s = makeAdvanced(AdvancedType::Socd, id("A"));
        s.key2 = id("D");
        s.mode = SocdMode::Neutral;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setAdvanced(s));  // last input only
        QVERIFY(r.fake.writes.empty());

        s.mode = SocdMode::LastInput;
        const auto after = r.kb.setAdvanced(s);
        QCOMPARE(after.size(), std::size_t(1));
        QCOMPARE(after[0].type, AdvancedType::Socd);
        QCOMPARE(after[0].mode, SocdMode::LastInput);
        QCOMPARE(r.fake.writes.size(), std::size_t(2));
        QCOMPARE_FRAME(r.fake.writes[0], "65 09 00 09 00 00 00 88 15");  // A (9) ↔ D (21)
        QCOMPARE_FRAME(r.fake.writes[1], "65 09 00 15 01 00 00 7b 09");
        const auto list = r.kb.advancedKeyList();
        QCOMPARE(list.size(), std::size_t(2));
        QCOMPARE(r.kb.readAdvanced(id("D")).type, AdvancedType::Socd);

        const auto m = r.mark();
        QVERIFY(r.kb.clearAdvanced(id("D")).empty());
        QCOMPARE(r.since(m).size(), std::size_t(2));
        QCOMPARE(r.fake.tables[mag::kSnapTap][9], ry::kSnapTapNone);
        QCOMPARE(r.fake.tables[mag::kSnapTap][21], ry::kSnapTapNone);
    }

    void dks()
    {
        Rig r;
        AdvancedKey d = makeAdvanced(AdvancedType::Dks, id("W"));
        d.depths = {100, 300, 300, 100};
        d.rows[0] = {keyAction(0x2c), dksStages({0, 3})};
        d.rows[1] = {keyAction(0x05), dksStages({1, 1})};
        const auto after = r.kb.setAdvanced(d);
        QCOMPARE(after.size(), std::size_t(1));
        QCOMPARE(after[0], d);

        const int w = indexOf("W");  // 14 = 0e
        const auto mags = r.sent(0x65);
        QCOMPARE(mags.size(), std::size_t(5));
        QCOMPARE_FRAME(mags[0], "65 00 00 0e 00 00 00 8c 2c 01");  // actuation 300 (shared with Travel)
        QCOMPARE_FRAME(mags[1], "65 01 00 0e 00 00 00 8b 2c 01");  // the release point followed it
        QCOMPARE_FRAME(mags[2], "65 07 00 0e 01 00 00 84 02");     // mode DKS, commits
        QCOMPARE_FRAME(mags[3], "65 04 00 0e 00 00 00 88 64 00");  // trigger point 100
        QCOMPARE(mags[4][1], mag::kDksRowsSet);
        QCOMPARE(mags[4][4], std::uint8_t(1));
        const auto keys = r.sent(0x0a);
        QCOMPARE(keys.size(), std::size_t(4));
        for (int l = 0; l < 4; ++l) {
            QCOMPARE(keys[std::size_t(l)][6], std::uint8_t(l));
            QCOMPARE(keys[std::size_t(l)][5], std::uint8_t(l == 3));
        }
        QCOMPARE(r.fake.keymatrix[0][1][std::size_t(w)], (Config{0x00, 0x00, 0x05, 0x00}));
        QCOMPARE(r.kb.readAdvanced(id("W")), d);
        QCOMPARE(r.kb.readTravel(std::vector<std::uint16_t>{id("W")})[0].actuation, std::uint16_t(300));

        // Clearing: mode back to Normal, layer 1 emptied; layer 0 keeps the first row's action.
        const auto m = r.mark();
        QVERIFY(r.kb.clearAdvanced(id("W")).empty());
        const auto cleared = r.since(m);
        QCOMPARE(cleared.size(), std::size_t(2));
        QCOMPARE_FRAME(cleared[0], "65 07 00 0e 01 00 00 84 00");
        QCOMPARE_FRAME(cleared[1], "0a 00 0e 00 00 01 01 e5 00 00 00 00");
        QCOMPARE(r.kb.readKey(0, id("W")), keyAction(0x2c));

        // An empty first row keeps the key's own action on layer 0.
        AdvancedKey e = d;
        e.key = id("E");
        e.rows[0] = {kNoAction, {}};
        const auto withOwn = r.kb.setAdvanced(e);
        QCOMPARE(withOwn[0].rows[0].action, keyAction(0x08));
    }

    void advancedKeysRefused()
    {
        Rig r;
        AdvancedKey mp = makeAdvanced(AdvancedType::ModTap, id("A"));
        mp.action = keyAction(0xe1);
        mp.tap = keyAction(0x04);
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setAdvanced(mp));
        AdvancedKey d = makeAdvanced(AdvancedType::Dks, id("W"));
        d.depths = {100, 200, 300, 400};  // four points: the board has two
        d.rows[0] = {keyAction(0x2c), dksStages({0, 0})};
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setAdvanced(d));
        d.depths = {100, 300, 300, 100};
        AdvancedKey s = makeAdvanced(AdvancedType::Socd, id("W"));
        s.key2 = id("S");
        s.mode = SocdMode::LastInput;
        const AdvancedKey both[] = {d, s};
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.setAdvanced(both));  // W twice
        QVERIFY(r.fake.writes.empty());
    }

    // ---- Macros ----

    void readMacrosOfOurBoard()
    {
        Rig r;
        const auto macros = r.kb.readMacros();
        QCOMPARE(macros.size(), std::size_t(1));  // slot 0; the rest erased
        QVERIFY(macros[0].name.empty());
        QCOMPARE(macros[0].steps.size(), std::size_t(8));
        QCOMPARE(macros[0].steps[0], (MacroStep{true, 30, 0x04, kMacroKey}));
        QCOMPARE(macros[0].steps[7], (MacroStep{false, 30, 0x2c, kMacroKey}));
        // Slot 0 is complete in its first page: one read each for 16 slots.
        int macroReads = 0;
        for (const auto &s : r.t.sent)
            macroReads += s.second[0] == 0x8b;
        QCOMPARE(macroReads, 16);
    }

    void writeMacros()
    {
        Rig r;
        auto macros = r.kb.readMacros();
        Macro hi;
        hi.name = "Hi";  // not stored
        hi.steps = {{true, 10, 0x0b, kMacroKey}, {false, 200, 0x0b, kMacroKey}};
        macros.push_back(hi);
        const auto back = r.kb.writeMacros(macros);
        QCOMPARE(back.size(), std::size_t(2));
        QCOMPARE(back[1].steps, hi.steps);
        const auto w = r.sent(0x0b);
        QCOMPARE(w.size(), std::size_t(1));  // slot 0 unchanged, not rewritten
        QCOMPARE_FRAME(w[0], "0b 01 00 38 01 00 00 ba 01 00 0b 8a 0b 00 c8 00 00 00");
        QCOMPARE(r.fake.macros[0], std::uint8_t(5));  // slot 0 kept its repeat count

        // Fewer macros: the slot left over is emptied.
        r.kb.writeMacros(std::span(macros.data(), 1));
        QCOMPARE(r.kb.readMacros().size(), std::size_t(1));

        const auto before = r.fake.writes.size();
        Macro mouse = hi;
        mouse.steps[0].kind = kMacroMouse;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.writeMacros(std::span(&mouse, 1)));
        Macro tooLong;
        for (int i = 0; i < 70; ++i)
            tooLong.steps.push_back({i % 2 == 0, 1000, 0x04, kMacroKey});  // 4 bytes each
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.writeMacros(std::span(&tooLong, 1)));
        const std::vector<Macro> seventeen(17, hi);
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.writeMacros(seventeen));
        QCOMPARE(r.fake.writes.size(), before);
    }

    void deleteMacro()
    {
        Rig r;
        Macro hi;
        hi.steps = {{true, 10, 0x0b, kMacroKey}, {false, 10, 0x0b, kMacroKey}};
        std::vector<Macro> macros = r.kb.readMacros();
        macros.push_back(hi);
        r.kb.writeMacros(macros);
        r.kb.setKey(0, id("S"), macroAction({0, MacroLoop::WhileHeld, 0}));
        r.kb.setKey(1, id("A"), macroAction({1, MacroLoop::Times, 2}));

        const auto d = r.kb.deleteMacro(0);
        QCOMPARE(d.macros.size(), std::size_t(1));
        QCOMPARE(d.macros[0].steps, hi.steps);
        QCOMPARE(d.keys.size(), std::size_t(2));
        QCOMPARE(d.keys[0].layer, 0);
        QCOMPARE(d.keys[0].action, kUnbound);
        QCOMPARE(d.keys[1].layer, 1);
        QCOMPARE(d.keys[1].action, macroAction({0, MacroLoop::Times, 2}));  // moved down with its count
        QVERIFY(r.fake.macros[256] == 0x00 && r.fake.macros[258] == 0x00);  // slot 1 emptied
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.deleteMacro(1));
    }

    // The 16 macros are shared by every profile: a deletion rebinds the other profiles' keys too,
    // then the board is back on the profile it was on.
    void deleteMacroRebindsEveryProfile()
    {
        Rig r;
        QVERIFY(findModel(kModelTac75heV1)->macrosShared);
        Macro hi;
        hi.steps = {{true, 10, 0x0b, kMacroKey}, {false, 10, 0x0b, kMacroKey}};
        auto macros = r.kb.readMacros();
        macros.push_back(hi);
        r.kb.writeMacros(macros);
        r.kb.setProfile(2);
        r.kb.setKey(0, id("D"), macroAction({1, MacroLoop::WhileHeld, 0}));
        r.kb.setProfile(3);
        r.kb.setKey(0, id("F"), macroAction({0, MacroLoop::WhileHeld, 0}));
        r.kb.setProfile(1);

        const auto d = r.kb.deleteMacro(0);
        QCOMPARE(r.fake.profile, 1);
        QCOMPARE(r.kb.profile(), 1);
        std::map<int, std::vector<Board::MacroDeletion::KeyChange>> by;
        for (const auto &k : d.keys)
            by[k.profile].push_back(k);
        QCOMPARE(by[2].size(), std::size_t(1));
        QCOMPARE(by[2][0].key, id("D"));
        QCOMPARE(by[2][0].action, macroAction({0, MacroLoop::WhileHeld, 0}));  // followed its macro down
        QCOMPARE(by[3].size(), std::size_t(1));
        QCOMPARE(by[3][0].action, kUnbound);  // its macro is gone
        QVERIFY(by[0].empty());
        r.kb.setProfile(2);
        QCOMPARE(r.kb.readKey(0, id("D")), macroAction({0, MacroLoop::WhileHeld, 0}));
        r.kb.setProfile(3);
        QCOMPARE(r.kb.readKey(0, id("F")), kUnbound);
    }

    void emptyMacroKeepsItsSlot()
    {
        Rig r;
        auto macros = r.kb.readMacros();
        macros.push_back(Macro{"Empty", {}});
        const auto back = r.kb.writeMacros(macros);
        QCOMPARE(back.size(), std::size_t(2));
        QVERIFY(back[1].steps.empty());
        const auto w = r.sent(0x0b);
        QCOMPARE(w.size(), std::size_t(1));
        QCOMPARE_FRAME(w[0], "0b 01 00 38 01 00 00 ba 01 00 00 00");  // repeat 1, end marker
        QCOMPARE(r.kb.readMacros().size(), std::size_t(2));

        // Between two macros, then removed: the last slot goes back to repeat 0.
        macros.push_back(macros[0]);
        QCOMPARE(r.kb.writeMacros(macros).size(), std::size_t(3));
        QCOMPARE(r.kb.deleteMacro(0).macros.size(), std::size_t(2));
        QVERIFY(r.kb.readMacros()[0].steps.empty());
        QCOMPARE(r.kb.deleteMacro(0).macros.size(), std::size_t(1));
        QCOMPARE(r.fake.macros[256], std::uint8_t(0));  // slot 1: repeat 0, no steps
        r.kb.writeMacros(std::vector<Macro>{});
        QCOMPARE(r.kb.readMacros().size(), std::size_t(0));
    }

    void macroNamesLiveInTheNamesFile()
    {
        Rig r;
        QVERIFY(r.kb.readMacros()[0].name.empty());  // no file: no names
        QTemporaryDir dir;
        const std::string file = dir.filePath("state/tac75he-v1-macro-names.txt").toStdString();
        r.kb.setMacroNamesFile(file);
        auto macros = r.kb.readMacros();
        QVERIFY(macros[0].name.empty());  // no name saved yet
        macros[0].name = "Our macro";
        macros.push_back(Macro{"Empty", {}});
        macros.push_back(Macro{"Hi", {{true, 10, 0x0b, kMacroKey}, {false, 10, 0x0b, kMacroKey}}});
        auto back = r.kb.writeMacros(macros);
        QCOMPARE(back[0].name, std::string("Our macro"));
        QCOMPARE(back[2].name, std::string("Hi"));
        QCOMPARE(r.kb.readMacros(), back);
        {
            RongYuanBoard again(r.t, kFast);
            again.setMacroNamesFile(file);
            QCOMPARE(again.readMacros(), back);  // kept for the next session
        }

        // Delete: the names move down with their slots.
        const auto d = r.kb.deleteMacro(1);
        QCOMPARE(d.macros.size(), std::size_t(2));
        QCOMPARE(d.macros[1].name, std::string("Hi"));
        QCOMPARE(r.kb.readMacros()[1].name, std::string("Hi"));

        // Steps changed elsewhere (the vendor app): the slot's name no longer applies.
        r.fake.macros[256 + 2] = 0x0c;
        QVERIFY(r.kb.readMacros()[1].name.empty());
        QCOMPARE(r.kb.readMacros()[0].name, std::string("Our macro"));

        // A "Times n" binding changes the repeat count only: the name stays.
        r.kb.setKey(0, id("S"), macroAction({0, MacroLoop::Times, 3}));
        QCOMPARE(r.kb.readMacros()[0].name, std::string("Our macro"));

        // Unwritable file: the macros are on the board, the error says the names aren't.
        std::ofstream(dir.filePath("plain").toStdString()) << "a file, not a folder";
        r.kb.setMacroNamesFile(dir.filePath("plain/names.txt").toStdString());
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.writeMacros(r.kb.readMacros()));
    }

    // ---- Calibration ----

    void calibrate()
    {
        Rig r;
        int polls = 0;
        r.fake.onProgressRead = [&] {
            ++polls;
            r.fake.setU16(mag::kCalibration, indexOf("Esc"), polls == 1 ? 150 : 320);
            r.fake.setU16(mag::kCalibration, indexOf("A"), 100);
        };
        std::vector<CalibrationSample> seen;
        int checks = 0;
        r.kb.calibrate([&] { return ++checks < 6 && polls < 2; },
                       [&](std::span<const CalibrationSample> s) { seen.insert(seen.end(), s.begin(), s.end()); });
        const auto w = r.since(0);
        QCOMPARE(w.size(), std::size_t(4));
        QCOMPARE_FRAME(w[0], "1c 01 00 00 00 00 00 e2");
        QCOMPARE_FRAME(w[1], "1c 00 00 00 00 00 00 e3");
        QCOMPARE_FRAME(w[2], "1e 01 00 00 00 00 00 e0");
        QCOMPARE_FRAME(w[3], "1e 00 00 00 00 00 00 e1");
        QCOMPARE(seen.size(), std::size_t(3));
        QCOMPARE(seen[0], (CalibrationSample{id("Esc"), 150, 150, false}));
        QCOMPARE(seen[1].key, id("A"));
        QCOMPARE(seen[2], (CalibrationSample{id("Esc"), 0, 0, false}));  // at the bottom
        const std::uint16_t keys[] = {id("Esc"), id("A")};
        const auto cal = r.kb.readCalibration(keys);
        QCOMPARE(cal[0], (KeyCalibration{id("Esc"), 300, 1}));
        QCOMPARE(cal[1], (KeyCalibration{id("A"), 300, 0}));
    }

    void calibrationAlwaysStops()
    {
        Rig r;
        r.fake.answerPagedWithRequest = true;  // the progress read never answers
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.calibrate([] { return true; }, [](std::span<const CalibrationSample>) {}));
        QCOMPARE_FRAME(r.fake.writes.back(), "1e 00 00 00 00 00 00 e1");
    }

    // ---- Live lighting ----

    void streamBands()
    {
        Rig r;
        int ticks = 0;
        r.kb.streamBands([&] { return ticks < 3; },
                         [&](std::array<std::uint8_t, 16> &b) {
                             ++ticks;
                             if (ticks == 2)
                                 return false;  // nothing new: the last bands again
                             b.fill(std::uint8_t(ticks + 6));  // 7, then 9: clamped to 6
                             b[0] = std::uint8_t(ticks);
                             return true;
                         });
        const auto w = r.since(0);
        QCOMPARE(w.size(), std::size_t(5));
        QCOMPARE_FRAME(w[0], "07 16 00 04 08 00 00 00 d6");  // Music bars, rainbow, brightness 4
        QCOMPARE_FRAME(w[1], "0d 00 00 00 00 00 00 f2 01 06 06 06 06 06 06 06 06 06 06 06 06 06 06 06");
        QCOMPARE(w[2], w[1]);
        QCOMPARE(w[3][8], std::uint8_t(3));
        QCOMPARE_FRAME(w[4], "07 01 02 04 07 ff ff ff ed");  // our board's lighting back
        QCOMPARE(r.fake.led[0], std::uint8_t(1));

        r.fake.led[0] = 20;  // a music effect already on: kept, nothing to put back
        const auto m = r.mark();
        ticks = 0;
        r.kb.streamBands([&] { return ticks < 1; }, [&](std::array<std::uint8_t, 16> &) { ++ticks; return true; });
        QCOMPARE(r.since(m).size(), std::size_t(1));
        QCOMPARE(r.since(m)[0][0], std::uint8_t(0x0d));
    }

    // A stream held across sessions (the app's ~1 s slices): Music bars once, no lighting back
    // between two sessions (the board showed its own effect there), back once at endBands.
    void streamBandsHeldAcrossSessions()
    {
        Rig r;
        BandsHold hold;
        int ticks = 0;
        const auto tick = [&](std::array<std::uint8_t, 16> &) { ++ticks; return true; };
        r.kb.streamBands([&] { return ticks < 2; }, tick, &hold);
        QVERIFY(hold.held);
        QCOMPARE(r.fake.led[0], std::uint8_t(22));  // Music bars left on
        ticks = 0;
        RongYuanBoard next(r.t, kFast);  // the next session
        next.streamBands([&] { return ticks < 2; }, tick, &hold);
        auto w = r.since(0);
        QCOMPARE(w.size(), std::size_t(5));  // 07 Music bars, then only 0d frames
        QCOMPARE(w[0][0], std::uint8_t(0x07));
        for (std::size_t i = 1; i < w.size(); ++i)
            QCOMPARE(w[i][0], std::uint8_t(0x0d));
        next.endBands(hold);
        QVERIFY(!hold.held);
        QCOMPARE_FRAME(r.since(0).back(), "07 01 02 04 07 ff ff ff ed");  // our board's lighting back
        QCOMPARE(r.fake.led[0], std::uint8_t(1));
        auto m = r.mark();
        next.endBands(hold);  // nothing held: nothing sent
        QVERIFY(r.since(m).empty());

        // Someone else set other lighting between two sessions: that is what goes back at the end.
        ticks = 0;
        r.kb.streamBands([&] { return ticks < 1; }, tick, &hold);
        r.fake.led[0] = 3;
        ticks = 0;
        m = r.mark();
        r.kb.streamBands([&] { return ticks < 1; }, tick, &hold);
        QCOMPARE(r.since(m)[0][0], std::uint8_t(0x07));  // Music bars again
        r.kb.endBands(hold);
        QCOMPARE(r.since(m).back()[1], std::uint8_t(3));
    }

    void noMuralNoVisualiser()
    {
        Rig r;
        QVERIFY_THROWS_EXCEPTION(Error, r.kb.streamMural([] { return true; }, [](std::vector<KeyColor> &) { return false; }));
        test::FakeTransport t;
        ByTechBoard v2(t);
        try {
            v2.streamBands([] { return true; }, [](std::array<std::uint8_t, 16> &) { return false; });
            QFAIL("expected an error");
        } catch (const Error &e) {
            QCOMPARE(QString(e.what()), QString("Akko TAC75 HE v2 has no music visualiser"));
        }
        QVERIFY(t.written.empty());
    }

    // ---- The app over this backend ----

    // The keyboard file (backups, the app's offline state) carries the new settings; one written
    // before them loads with them unknown, and a restore of it leaves the board's as they are.
    void keyboardFileKeepsTheNewSettings()
    {
        Rig r;
        const Model &v1 = r.kb.model();
        KeyboardData d = readKeyboard(r.kb);
        d.base.debounce = 7;
        d.base.wasdSwap = true;
        d.base.rtStability = 2;
        d.base.deepSleepBt = 1200;
        const QByteArray json = keyboardFileJson(d, 0x0502, v1);
        const auto settings = QJsonDocument::fromJson(json).object().value("settings").toObject();
        QCOMPARE(settings.value("debounce").toInt(), 7);
        QCOMPARE(settings.value("wasdSwap").toBool(), true);
        QCOMPARE(settings.value("antiMistouch").toBool(), false);
        QCOMPARE(settings.value("rtStability").toInt(), 2);
        QCOMPARE(settings.value("idleSleepBt").toInt(), 120);
        QCOMPARE(settings.value("deepSleepBt").toInt(), 1200);
        const auto back = parseKeyboardFile(json, v1);
        QVERIFY(back.data);
        QVERIFY(back.data->base == d.base);
        QVERIFY(back.data->unknownSettings.empty());

        // Out of range: refused.
        QJsonObject root = QJsonDocument::fromJson(json).object();
        QJsonObject bad = settings;
        bad["debounce"] = 51;
        root["settings"] = bad;
        QCOMPARE(parseKeyboardFile(QJsonDocument(root).toJson(), v1).refusal, QString("badValue"));

        // Written before them: unknown, never written back, never a difference.
        QJsonObject old = settings;
        for (const char *key : {"debounce", "wasdSwap", "antiMistouch", "rtStability", "idleSleepBt", "idleSleep24g",
                                "deepSleepBt", "deepSleep24g"})
            old.remove(QLatin1String(key));
        root["settings"] = old;
        const QByteArray oldJson = QJsonDocument(root).toJson();
        const auto read = parseKeyboardFile(oldJson, v1);
        QVERIFY(read.data);
        QCOMPARE(read.data->unknownSettings.size(), std::size_t(8));
        const KeyboardData now = readKeyboard(r.kb);
        QVERIFY(sameKeyboard(*read.data, now, v1));
        QVERIFY(planKeyboard(*read.data, now, v1).empty());
        // Saved again, they stay unknown; set in the app's copy, they are known.
        QCOMPARE(parseKeyboardFile(keyboardFileJson(*read.data, 0, v1), v1).data->unknownSettings.size(), std::size_t(8));
        MemoryBoard copy(v1, *read.data);
        copy.setBaseSetting(BaseSetting::Debounce, 3);
        QCOMPARE(copy.data().unknownSettings.size(), std::size_t(7));
        QCOMPARE(planKeyboard(copy.data(), now, v1).settings,
                 (std::vector<std::pair<BaseSetting, int>>{{BaseSetting::Debounce, 3}}));

        // The v2's file is as before: none of them.
        test::FakeKeyboard v2board;
        test::FakeTransport t;
        t.respond = std::ref(v2board);
        ByTechBoard v2(t);
        const auto v2settings = QJsonDocument::fromJson(keyboardFileJson(readKeyboard(v2), 0, v2.model()))
                                    .object().value("settings").toObject();
        QCOMPARE(v2settings.keys(), (QStringList{"adaptiveCalibration", "comboOptimization", "pollingRate"}));
    }

    // The app writes them through the v1 backend and shows the read-back; sleep times in seconds.
    void appWritesTheNewSettings()
    {
        FakeRy fake;
        std::mutex mutex;
        QTemporaryDir dir;
        Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        QCOMPARE(b.baseValues().value("deepSleepBt").toInt(), 900);
        QVERIFY(b.setBaseValue("debounce", 7));
        QVERIFY(b.setBaseValue("antiMistouch", 1));
        QVERIFY(b.setBaseValue("rtStability", 2));
        QVERIFY(b.setBaseValue("idleSleep24g", 300));
        QTRY_COMPARE(b.baseValues().value("idleSleep24g").toInt(), 300);
        QTRY_COMPARE(b.baseValues().value("debounce").toInt(), 7);
        QCOMPARE(b.baseValues().value("antiMistouch").toInt(), 1);
        QCOMPARE(b.baseValues().value("rtStability").toInt(), 2);
        {
            std::lock_guard lock(mutex);
            QCOMPARE(fake.debounce, std::uint8_t(7));
            QCOMPARE(fake.options, (std::array<std::uint8_t, 5>{0, 0, 1, 2, 0}));
        }
        QVERIFY(!b.setBaseValue("rtStability", 6));
        QVERIFY(!b.setBaseValue("idleSleepBt", 65536));
        QVERIFY(!b.setBaseValue("nkro", 1));
        QCOMPARE(b.features().value("rtStabilityStepMs").toInt(), 25);
        QCOMPARE(b.features().value("baseSettingMax").toMap().value("debounce").toInt(), 50);
    }

    // A last known state written before Magnetar knew them doesn't ask on the next plug-in; one
    // with them asks when the board's differ.
    void lastKnownStateWithoutTheNewSettings()
    {
        FakeRy fake;
        std::mutex mutex;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        const QString file = offline + "/tac75he-v1-last-known.json";
        {
            Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(file));
        }
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        QJsonObject settings = root.value("settings").toObject();
        QCOMPARE(settings.value("idleSleepBt").toInt(), 120);
        for (const char *key : {"debounce", "wasdSwap", "antiMistouch", "rtStability", "idleSleepBt", "idleSleep24g",
                                "deepSleepBt", "deepSleep24g"})
            settings.remove(QLatin1String(key));
        root["settings"] = settings;
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(root).toJson());
        f.close();
        fake.debounce = 9;
        {
            Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(b.connected());
            QTest::qWait(300);
            QVERIFY2(b.reconcile().isEmpty(), qPrintable(b.reconcile()));
        }
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(f.readAll()).object().value("settings").toObject().value("debounce").toInt(), 9);
        f.close();
        fake.options[2] = 1;  // anti-mistouch changed elsewhere
        Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
        b.setOfflineDir(offline);
        QTRY_COMPARE(b.reconcile(), QString("keyboardChanged"));
    }

    // A macro added and named in the app (then renamed) is in the last known state: the next
    // launch doesn't ask. Through the real v1 backend, on a profile other than the first.
    void savedMacroStaysInTheLastKnownState()
    {
        FakeRy fake;
        fake.profile = 2;
        std::mutex mutex;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        {
            Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v1-last-known.json"));
            QTRY_VERIFY(b.ready());
            QVERIFY(b.saveMacro(-1, macroRecord("ab", 0x04)));
            QTRY_VERIFY(!b.macroBusy());
            QTRY_COMPARE(b.macros().size(), 2);
            QVERIFY(b.saveMacro(1, macroRecord("cd", 0x04)));
            QTRY_VERIFY(!b.macroBusy());
            QTRY_COMPARE(b.macros()[1].toMap().value("name").toString(), QString("cd"));
        }
        Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
        b.setOfflineDir(offline);
        QTRY_VERIFY(b.connected());
        QTest::qWait(300);
        QVERIFY2(b.reconcile().isEmpty(), qPrintable(b.reconcile()));
        QCOMPARE(b.macros()[1].toMap().value("name").toString(), QString("cd"));
    }

    // Regression (board result): a macro added and named on the v1 brought "differs from its last
    // known state" at the next launch. Automatic, both boards plugged: the v2 is used; unplugged,
    // the next batch opened the v1 with no error between, so its whole read never ran and the
    // last known state (still the v2's) took none of the v1's changes.
    void anotherBoardInTheSameSessionIsReadWhole()
    {
        FakeRy fake;
        std::mutex mutex;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        {
            Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v1-last-known.json"));
        }
        test::FakeKeyboard v2;
        std::atomic<bool> v2Plugged = true;
        {
            Backend b(swappedSessions(&v2, fake, mutex, &v2Plugged), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v2-last-known.json"));
            QTRY_COMPARE(b.modelId(), QString::fromStdString(std::string(kModelTac75heV2)));
            v2Plugged = false;
            b.refresh();  // the report listener lost its node: a read
            QTRY_COMPARE(b.modelId(), QString::fromStdString(std::string(kModelTac75heV1)));
            QTRY_VERIFY(b.ready());
            QTRY_VERIFY(b.macrosReady());
            QVERIFY(b.saveMacro(-1, macroRecord("ab", 0x04)));
            QTRY_VERIFY(!b.macroBusy());
            QTRY_COMPARE(b.macros().size(), 2);
        }
        Backend b(swappedSessions(nullptr, fake, mutex), dir.filePath("state.json"));
        b.setOfflineDir(offline);
        QTRY_VERIFY(b.connected());
        QTest::qWait(300);
        QVERIFY2(b.reconcile().isEmpty(), qPrintable(b.reconcile()));
    }
};

}  // namespace akko

int runRongyuanBoardTests(int argc, char **argv)
{
    akko::RongyuanBoardTests t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_rongyuan_board.moc"
