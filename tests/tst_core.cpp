// SPDX-License-Identifier: GPL-3.0-or-later
// Core library tests. No keyboard needed: the device is faked and sysfs is a temp tree.
#include "device.h"
#include "fake_transport.h"
#include "bytech_board.h"
#include "lights.h"
#include "mural.h"
#include "profile.h"
#include "keyboard.h"
#include "memory_board.h"
#include "models.h"

#include <QTemporaryDir>
#include <QtTest>

#include <fstream>
#include <set>
#include <sstream>

using namespace akko;
using namespace akko::test;

namespace {

Bytes parseHex(const std::string &text)
{
    Bytes out;
    std::istringstream in(text);
    std::string tok;
    while (in >> tok)
        if (tok != "-")
            out.push_back(static_cast<std::uint8_t>(std::stoul(tok, nullptr, 16)));
    return out;
}

struct FrameCase {
    std::uint8_t cmd, sub;
    Bytes payload, frame;
};

std::vector<FrameCase> loadFrames(const QString &name)
{
    std::ifstream in((QStringLiteral(FIXTURES_DIR "/") + name).toStdString());
    std::vector<FrameCase> cases;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#')
            continue;
        const auto bar = line.find('|');
        const Bytes head = parseHex(line.substr(0, bar));
        cases.push_back({head[0], head[1], Bytes(head.begin() + 2, head.end()), parseHex(line.substr(bar + 1))});
    }
    return cases;
}

// The frames under "## name" in vendor-travel.txt.
std::vector<Bytes> travelFrames(const std::string &name)
{
    std::ifstream in(FIXTURES_DIR "/vendor-travel.txt");
    std::vector<Bytes> frames;
    bool inside = false;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("## ", 0) == 0)
            inside = line.substr(3) == name;
        else if (inside && !line.empty() && line[0] != '#')
            frames.push_back(parseHex(line));
    }
    return frames;
}

// The frames under "## name" in vendor-advanced.txt; only the 12 00 writes when writesOnly.
std::vector<Bytes> advancedFrames(const std::string &name, bool writesOnly = false)
{
    std::ifstream in(FIXTURES_DIR "/vendor-advanced.txt");
    std::vector<Bytes> frames;
    bool inside = false;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("## ", 0) == 0)
            inside = line.substr(3) == name;
        else if (inside && !line.empty() && line[0] != '#') {
            Bytes f = parseHex(line);
            if (!writesOnly || f[0] == 0x12)
                frames.push_back(f);
        }
    }
    return frames;
}

// The record a captured 12 00 frame carries.
AdvancedKey advancedOf(const Bytes &frame)
{
    const auto a = decodeAdvanced(frame[2], std::span(frame).subspan(6, frame[5]));
    if (!a)
        throw Error("fixture frame does not decode");
    return *a;
}

// The frames of one "## name" section of a fixture file.
std::vector<Bytes> fixtureSection(const std::string &file, const std::string &name)
{
    std::ifstream in(FIXTURES_DIR "/" + file);
    std::vector<Bytes> frames;
    bool inside = false;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("## ", 0) == 0)
            inside = line.substr(3) == name;
        else if (inside && !line.empty() && line[0] != '#')
            frames.push_back(parseHex(line));
    }
    return frames;
}

std::vector<Bytes> colorFrames(const std::string &name)
{
    return fixtureSection("vendor-colors.txt", name);
}

std::vector<Bytes> calibrationFrames(const std::string &name)
{
    return fixtureSection("vendor-calibration.txt", name);
}

// A captured frame as the keyboard sends it: report ID first.
Bytes asReport(const Bytes &frame)
{
    Bytes r{kReportId};
    r.insert(r.end(), frame.begin(), frame.end());
    return r;
}

std::vector<Frame> muralPackets(const std::string &name)
{
    std::vector<Frame> out;
    for (const auto &b : fixtureSection("vendor-mural.txt", name)) {
        Frame f{};
        std::copy_n(b.begin(), std::min(b.size(), f.size()), f.begin());
        out.push_back(f);
    }
    return out;
}

std::vector<Bytes> macroFrames(const std::string &name)
{
    return fixtureSection("vendor-macros.txt", name);
}

std::vector<Bytes> longMacroFrames(const std::string &name)
{
    return fixtureSection("vendor-macros-long.txt", name);
}

// 40 Release keys and one SOCD pair: 42 IDs, more than one list packet holds (28).
std::vector<AdvancedKey> fillPast28(FakeKeyboard &board)
{
    const auto order = keyReadOrder();
    std::vector<AdvancedKey> want;
    for (std::size_t i = 0; i < 40; ++i) {
        AdvancedKey a = makeAdvanced(AdvancedType::Release, order[i]);
        a.action = Action{0x00, 0x00, 0x00, 0x04};
        board.advanced[a.key] = {0x06, encodeAdvanced(a)};
        want.push_back(a);
    }
    AdvancedKey socd = makeAdvanced(AdvancedType::Socd, order[50]);
    socd.key2 = order[51];
    socd.mode = SocdMode::LastInput;
    board.advanced[socd.key] = board.advanced[socd.key2] = {0x04, encodeAdvanced(socd)};
    want.push_back(socd);
    return want;
}

bool sameIds(std::vector<std::uint16_t> ids, const FakeKeyboard &board)
{
    std::vector<std::uint16_t> stored;
    for (const auto &[id, rec] : board.advanced)
        stored.push_back(id);
    std::sort(ids.begin(), ids.end());
    return ids == stored;
}

// A transport that answers the n-th write with the n-th frame given (report ID added).
void replay(FakeTransport &t, std::vector<Bytes> answers)
{
    t.respond = [answers = std::move(answers), n = std::size_t(0)](const Bytes &) mutable {
        Bytes r{0x09};
        r.insert(r.end(), answers.at(n).begin(), answers.at(n).end());
        ++n;
        return std::vector<Bytes>{r};
    };
}

Bytes sent(const FakeTransport &t, std::size_t i)
{
    return Bytes(t.written.at(i).begin() + 1, t.written.at(i).end());
}

void writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
}

void addHidraw(const QString &root, const QString &name, const QByteArray &uevent, const QByteArray &rdesc)
{
    QVERIFY(QDir().mkpath(root + "/" + name + "/device"));
    writeFile(root + "/" + name + "/device/uevent", uevent);
    writeFile(root + "/" + name + "/device/report_descriptor", rdesc);
}

const QByteArray kAkkoUevent = "DRIVER=hid-generic\nHID_ID=0003:000038EE:00000016\nHID_NAME=TAC75 HE\n";
const QByteArray kVendorRdesc = QByteArray::fromHex("0660ff0961a101");
const QByteArray kKeyboardRdesc = QByteArray::fromHex("05010906a101");

}  // namespace

class CoreTests : public QObject {
    Q_OBJECT

private slots:
    // ---- frames ----------------------------------------------------------
    // Reports logged on the vendor node while each Fn shortcut was pressed (2026-11-26), whole
    // 64-byte reports with the board's checksum.
    void boardReports()
    {
        auto report = [](std::initializer_list<std::uint8_t> bytes) {
            std::vector<std::uint8_t> r(kReportLen, 0);
            r[0] = kReportId;
            std::copy(bytes.begin(), bytes.end(), r.begin() + 1);
            r[kReportLen - 1] = checksum(std::span(r).subspan(1));
            return r;
        };
        using Kind = BoardReport::Kind;
        QCOMPARE(boardReport(report({0xfe, 0x0b, 0x01, 0x04})), (std::optional(BoardReport{Kind::Effect, 0x04, {}})));
        QCOMPARE(boardReport(report({0xfe, 0x0b, 0x01, 0x13})), (std::optional(BoardReport{Kind::Effect, 0x13, {}})));
        QCOMPARE(boardReport(report({0xfe, 0x0b, 0x02, 0x0f})), (std::optional(BoardReport{Kind::Brightness, 15, {}})));
        QCOMPARE(boardReport(report({0xfe, 0x0b, 0x03, 0x04})), (std::optional(BoardReport{Kind::Speed, 4, {}})));
        QCOMPARE(boardReport(report({0xfe, 0x0b, 0x04, 0x03, 0xff, 0x61, 0x00})),
                 (std::optional(BoardReport{Kind::Color, 3, {0xff, 0x61, 0x00}})));
        QCOMPARE(boardReport(report({0xfe, 0x0b, 0x04, 0x07, 0x00, 0xff, 0x00})),
                 (std::optional(BoardReport{Kind::Color, 7, {0x00, 0xff, 0x00}})));
        QCOMPARE(boardReport(report({0xfe, 0x09, 0x02})), (std::optional(BoardReport{Kind::Profile, 2, {}})));
        QCOMPARE(boardReport(report({0xfe, 0x09, 0x00})), (std::optional(BoardReport{Kind::Profile, 0, {}})));
        QVERIFY(!boardReport(report({0xfe, 0x0b, 0x01, 0x14})));  // past the last effect
        QVERIFY(!boardReport(report({0xfe, 0x0b, 0x03, 0x05})));  // past the fastest speed
        QVERIFY(!boardReport(report({0xfe, 0x0b, 0x04, 0x08})));  // past rainbow
        QVERIFY(!boardReport(report({0xfe, 0x09, 0x08})));        // past 8 profiles
        QVERIFY(!boardReport(report({0xfe, 0x0b, 0x05, 0x01})));  // never seen
        QVERIFY(!boardReport(report({0x84, 0x01, 0x00, 0x01})));  // an answer to a read
        QVERIFY(!boardReport(report({0x04, 0x01, 0x00, 0x01})));  // a write's echo
        auto r = report({0xfe, 0x09, 0x01});
        r[kReportLen - 1] ^= 1;
        QVERIFY(!boardReport(r));  // bad checksum
        QCOMPARE(brightnessReport(report({0xfe, 0x0b, 0x02, 0x05})), std::optional<int>(5));
        QVERIFY(!brightnessReport(report({0xfe, 0x0b, 0x03, 0x02})));  // speed, not brightness
    }

    // fe 0b reports as captured (akko-capture11.txt mark 14), whole 64-byte reports.
    void brightnessReports()
    {
        auto report = [](std::uint8_t cmd, std::uint8_t sub, std::uint8_t a, std::uint8_t b) {
            std::vector<std::uint8_t> r(kReportLen, 0);
            r[0] = kReportId;
            r[1] = cmd, r[2] = sub, r[3] = a, r[4] = b;
            r[kReportLen - 1] = checksum(std::span(r).subspan(1));
            return r;
        };
        auto r = report(0xfe, 0x0b, 0x02, 0x05);
        QCOMPARE(r[kReportLen - 1], std::uint8_t(0xe6));  // the captured checksum
        QCOMPARE(brightnessReport(r), std::optional<int>(5));
        QCOMPARE(brightnessReport(report(0xfe, 0x0b, 0x02, 0x00)), std::optional<int>(0));
        QCOMPARE(brightnessReport(report(0xfe, 0x0b, 0x02, 0x14)), std::optional<int>(20));
        QVERIFY(!brightnessReport(report(0xfe, 0x0b, 0x02, 0x15)));  // past the maximum
        QVERIFY(!brightnessReport(report(0xfe, 0x0c, 0x02, 0x05)));
        QVERIFY(!brightnessReport(report(0x98, 0x01, 0x02, 0x05)));
        QVERIFY(!brightnessReport(report(0xfe, 0x0b, 0x01, 0x05)));
        r[kReportLen - 1] ^= 1;
        QVERIFY(!brightnessReport(r));  // bad checksum
        r = report(0xfe, 0x0b, 0x02, 0x05);
        QVERIFY(!brightnessReport(std::span(r).first(10)));
        r[0] = 0x07;
        QVERIFY(!brightnessReport(r));
    }

    void framesMatchPythonTool()
    {
        const auto cases = loadFrames("python-frames.txt");
        QVERIFY(cases.size() >= 9);
        for (const auto &c : cases) {
            const Frame f = buildFrame(c.cmd, c.sub, c.payload);
            QCOMPARE(Bytes(f.begin(), f.end()), c.frame);
        }
    }

    void framesMatchVendorApp()
    {
        const auto cases = loadFrames("vendor-frames.txt");
        QCOMPARE(cases.size(), std::size_t(12));
        for (const auto &c : cases) {
            const Frame f = buildFrame(c.cmd, c.sub, c.payload);
            QCOMPARE(Bytes(f.begin(), f.end()), c.frame);
        }
    }

    void checksumRule()
    {
        for (const auto &c : loadFrames("python-frames.txt")) {
            unsigned sum = kReportId;
            for (auto b : c.frame)
                sum += b;
            QCOMPARE(sum & 0xFF, 0xFFu);
        }
    }

    void payloadTooLongIsRefused()
    {
        const Bytes ok(kMaxPayload, 0xAA), tooLong(kMaxPayload + 1, 0xAA);
        buildFrame(0x04, 0x01, ok);
        QVERIFY_THROWS_EXCEPTION(Error, buildFrame(0x04, 0x01, tooLong));
    }

    void replyMatching()
    {
        QVERIFY(isReplyTo(reply(0x90, 0x00), 0x90, 0x00));
        QVERIFY(!isReplyTo(reply(0x90, 0x00), 0x84, 0x01));
        Bytes wrongId = reply(0x90, 0x00);
        wrongId[0] = 0x01;
        QVERIFY(!isReplyTo(wrongId, 0x90, 0x00));
        Bytes shortReport = reply(0x90, 0x00);
        shortReport.pop_back();
        QVERIFY(!isReplyTo(shortReport, 0x90, 0x00));
    }

    // ---- transact --------------------------------------------------------
    void transactSendsReportIdAndFrame()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        kb.transact(0x90, 0x00);
        QCOMPARE(t.written.size(), std::size_t(1));
        QCOMPARE(t.written[0].size(), kReportLen);
        QCOMPARE(t.written[0][0], kReportId);
        const Frame f = buildFrame(0x90, 0x00);
        QVERIFY(std::equal(f.begin(), f.end(), t.written[0].begin() + 1));
        QCOMPARE(t.drains, 1);
    }

    void transactSkipsUnrelatedInput()
    {
        FakeTransport t;
        t.respond = [](const Bytes &) {
            Bytes keyEvent(kReportLen, 0);
            keyEvent[0] = 0x01;
            return std::vector<Bytes>{keyEvent, reply(0x84, 0x01), reply(0x90, 0x00, {0x02})};
        };
        ByTechBoard kb(t);
        QCOMPARE(kb.profile(), 2);
        QCOMPARE(t.written.size(), std::size_t(1));
    }

    void transactRetriesThenSucceeds()
    {
        FakeTransport t;
        int calls = 0;
        t.respond = [&](const Bytes &) {
            return ++calls < 3 ? std::vector<Bytes>{} : std::vector<Bytes>{reply(0x90, 0x00, {0x01})};
        };
        ByTechBoard kb(t);
        QCOMPARE(kb.profile(), 1);
        QCOMPARE(t.written.size(), std::size_t(3));
        QCOMPARE(t.drains, 3);  // stale input is dropped before every attempt
    }

    void transactGivesUpAfterRetries()
    {
        FakeTransport t;  // never answers
        ByTechBoard kb(t);
        try {
            kb.transact(0x90, 0x00);
            QFAIL("expected an error");
        } catch (const Error &e) {
            QCOMPARE(QString(e.what()), QString("no response to command 90 00"));
        }
        QCOMPARE(t.written.size(), std::size_t(3));  // first try + 2 retries, as in the Python tool
    }

    // ---- commands --------------------------------------------------------
    void profileReadAndWrite()
    {
        FakeTransport t;
        FakeKeyboard fake;
        fake.profile = 1;
        t.respond = std::ref(fake);
        ByTechBoard kb(t);
        QCOMPARE(kb.profile(), 1);
        kb.setProfile(2);
        QCOMPARE(fake.profile, std::uint8_t(2));
        const Frame f = buildFrame(0x10, 0x00, Bytes{0x02});
        QVERIFY(std::equal(f.begin(), f.end(), t.written.back().begin() + 1));
    }

    void profileNamesLikeTheVendorApp()
    {
        // akko-capture13.txt marks 28-30: profile 2 renamed "Gaming", then "Onboard Profile 2".
        const auto f = [](const char *name) { return fixtureSection("vendor-profile-names.txt", name).at(0); };
        FakeTransport t;
        replay(t, {f("gaming-write"), f("gaming-read-answer")});
        ByTechBoard kb(t);
        QCOMPARE(kb.setProfileName(1, "Gaming"), std::optional<std::string>("Gaming"));
        QCOMPARE(sent(t, 0), f("gaming-write"));
        QCOMPARE(sent(t, 1), f("gaming-read"));

        FakeTransport t2;
        FakeKeyboard fake;
        t2.respond = std::ref(fake);
        ByTechBoard kb2(t2);
        QCOMPARE(kb2.profileName(0), std::nullopt);  // stock: all ff
        kb2.setProfileName(1, "Onboard Profile 2");
        QCOMPARE(sent(t2, 1), f("back-write"));
        QCOMPARE(kb2.profileName(1), std::optional<std::string>("Onboard Profile 2"));
        // A shorter name only overwrites the start; n bounds it.
        QCOMPARE(kb2.setProfileName(1, "Gaming"), std::optional<std::string>("Gaming"));
        QCOMPARE(kb2.profileName(0), std::nullopt);
        const std::string longest(kMaxProfileName, 'x');
        QCOMPARE(kb2.setProfileName(2, longest), std::optional<std::string>(longest));
    }

    void profileNamesRefuseWhatCantBeStored()
    {
        FakeTransport t;
        FakeKeyboard fake;
        t.respond = std::ref(fake);
        ByTechBoard kb(t);
        for (const std::string bad : {std::string(), std::string(kMaxProfileName + 1, 'x'), std::string("Caf\xc3\xa9"),
                                      std::string("tab\there")}) {
            QVERIFY(!profileNameProblem(bad, kMaxProfileName).empty());
            QVERIFY_THROWS_EXCEPTION(Error, kb.setProfileName(0, bad));
        }
        QVERIFY(t.written.empty());
        QVERIFY(profileNameProblem("Gaming 2 ~!", kMaxProfileName).empty());

        fake.ignoreProfileNameWrites = true;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setProfileName(0, "Gaming"));
    }

    void profileCountAndFallbacks()
    {
        for (auto [reported, expected] : {std::pair{3, 3}, {1, 1}, {8, 8}, {0, 3}, {9, 3}}) {
            FakeTransport t;
            FakeKeyboard fake;
            fake.profileCount = static_cast<std::uint8_t>(reported);
            t.respond = std::ref(fake);
            ByTechBoard kb(t);
            QCOMPARE(kb.profileCount(), expected);
        }
        FakeTransport silent;
        ByTechBoard kb(silent);
        QCOMPARE(kb.profileCount(), 3);  // no answer to 82 0f is not an error
    }

    void lightingReadModifyWrite()
    {
        FakeTransport t;
        FakeKeyboard fake;
        t.respond = std::ref(fake);
        ByTechBoard kb(t);
        Lighting l = kb.lighting();
        QCOMPARE(l[Lighting::Brightness], std::uint8_t(20));
        QVERIFY(!l.rainbow());
        l[Lighting::Brightness] = 7;
        l[Lighting::ColorMode] = 7;
        kb.setLighting(l);
        QCOMPARE(fake.lighting[Lighting::Brightness], std::uint8_t(7));
        QVERIFY(kb.lighting().rainbow());
        QCOMPARE(fake.lighting[Lighting::Effect], std::uint8_t(0x02));  // untouched bytes survive
        QCOMPARE(fake.lighting[Lighting::Speed], std::uint8_t(0x04));
    }

    void effectSwitch()
    {
        FakeTransport t;
        FakeKeyboard fake;
        t.respond = std::ref(fake);
        ByTechBoard kb(t);
        kb.setEffect(0x13);
        const Frame f = buildFrame(0x04, 0x02, Bytes{0x13});
        QVERIFY(std::equal(f.begin(), f.end(), t.written.back().begin() + 1));
        QCOMPARE(kb.lighting()[Lighting::Effect], std::uint8_t(0x13));
    }

    void firmwareVersionReadsLowByteFirst()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        QCOMPARE(kb.firmwareVersion(), std::uint16_t(0x0108));
        QCOMPARE(QString::fromStdString(formatFirmware(0x0108)), QString("v1.08"));
        QCOMPARE(QString::fromStdString(formatFirmware(0x0210)), QString("v2.10"));
    }

    // ---- keymap ----------------------------------------------------------
    void layoutHasEveryKeyOnce()
    {
        QCOMPARE(layout().size(), std::size_t(kKeyCount));
        std::set<std::uint16_t> ids, read;
        for (const auto &k : layout())
            ids.insert(k.id);
        for (auto id : keyReadOrder())
            read.insert(id);
        QCOMPARE(ids.size(), std::size_t(kKeyCount));
        QVERIFY(ids == read);
        // No two keys overlap.
        for (const auto &a : layout())
            for (const auto &b : layout())
                if (a.id != b.id)
                    QVERIFY2(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + 4 <= b.y || b.y + 4 <= a.y,
                             qPrintable(QString("keys %1 and %2 overlap").arg(a.id).arg(b.id)));
    }

    void factoryKeymap()
    {
        QCOMPARE(QString::fromStdString(actionHex(factoryAction(0, 0x01))), QString("00 00 00 29"));  // Esc
        QCOMPARE(QString::fromStdString(actionHex(factoryAction(0, 0x48))), QString("0d 00 00 00"));  // Fn
        QCOMPARE(QString::fromStdString(actionHex(factoryAction(1, 0x40))), QString("02 00 00 e9"));  // Fn+. = Vol+
        QVERIFY(factoryAction(2, 0x62) == factoryAction(0, 0x62));  // Fn1 starts as Default
    }

    void actionEncodings()
    {
        // The SEEN forms of akko-protocol.md, Units.
        QCOMPARE(QString::fromStdString(actionHex(keyAction(0x29))), QString("00 00 00 29"));
        const std::uint8_t v[] = {0x19}, ab[] = {0x04, 0x05};
        QCOMPARE(QString::fromStdString(actionHex(comboAction(0x01, v))), QString("00 01 19 00"));
        QCOMPARE(QString::fromStdString(actionHex(comboAction(0x03, ab))), QString("00 03 05 04"));
        QCOMPARE(QString::fromStdString(actionHex(comboAction(0x80, {}))), QString("00 80 00 00"));
        QCOMPARE(QString::fromStdString(actionHex(mouseAction(2))), QString("01 02 01 00"));
        QCOMPARE(QString::fromStdString(actionHex(consumerAction(0xe9))), QString("02 00 00 e9"));
        QCOMPARE(QString::fromStdString(actionHex(layerAction(1))), QString("0d 01 00 00"));
        QVERIFY_THROWS_EXCEPTION(Error, comboAction(0x00, ab));

        const auto c = keyCombo(*parseAction("00 03 05 04"));
        QVERIFY(c);
        QCOMPARE(c->modifiers, std::uint8_t(0x03));
        QVERIFY((c->keys == std::vector<std::uint8_t>{0x04, 0x05}));
        QVERIFY((keyCombo(keyAction(0x29))->keys == std::vector<std::uint8_t>{0x29}));
        QVERIFY(!keyCombo(kUnbound));
        QCOMPARE(int(actionKind(kUnbound)), int(ActionKind::Unbound));
        QCOMPARE(int(actionKind(*parseAction("09 00 00 01"))), int(ActionKind::Profile));
        QVERIFY(!parseAction("00 00 00"));
        QVERIFY(!parseAction("00 00 00 zz"));
        QVERIFY(!parseAction("00 00 00 29 "));
    }

    void vendorActionsEncodeLikeTheVendorApp()
    {
        // akko-capture13.txt marks 10 and 12: each action set on Insert (Fn layer), in the
        // fixture's order. Our encoders must give the same 03 01 frames, and read back as the same kind.
        using T = LightingTarget;
        using S = LightingStep;
        std::vector<Action> ours;
        for (T t : {T::Effect, T::Direction, T::Colour, T::Brightness, T::Speed})
            for (S s : {S::Cycle, S::Increase, S::Decrease})
                ours.push_back(lightingAction(t, s));
        ours.push_back(layerAction(1));               // Fn1
        ours.push_back(*parseAction("11 00 00 00"));  // www: shown, never offered
        for (std::uint8_t b : {1, 2, 3, 5, 4})
            ours.push_back(mouseAction(b));
        for (std::uint16_t u : {0xcd, 0x183, 0xe2, 0xb7, 0xb6, 0xb5, 0xe9, 0xea, 0x223, 0x192, 0x18a, 0x194, 0x22a})
            ours.push_back(consumerAction(u));

        auto vendor = fixtureSection("vendor-actions.txt", "lighting");
        const auto media = fixtureSection("vendor-actions.txt", "mouse-media");
        vendor.insert(vendor.end(), media.begin(), media.end());
        QCOMPARE(vendor.size(), ours.size());

        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        for (std::size_t i = 0; i < ours.size(); ++i) {
            QVERIFY(kb.setKey(1, 0x62, ours[i]) == ours[i]);
            QCOMPARE(Bytes(t.written[2 * i].begin() + 1, t.written[2 * i].end()), vendor[i]);
        }
        QCOMPARE(int(actionKind(ours[0])), int(ActionKind::Lighting));
        QCOMPARE(int(actionKind(ours[16])), int(ActionKind::Special));
        QCOMPARE(int(actionKind(ours[17])), int(ActionKind::Mouse));
        QCOMPARE(int(actionKind(ours.back())), int(ActionKind::Consumer));
    }

    void resetLayerLikeTheVendorApp()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.keymap[1][0x62] = keyAction(0x04);
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const auto keys = kb.resetLayer(1);

        // akko-capture13.txt mark 14: 11 01 then the 10 packets of 83 01.
        const auto reset = fixtureSection("vendor-actions.txt", "fn-reset");
        const auto reads = fixtureSection("vendor-actions.txt", "fn-factory-read");
        QCOMPARE(t.written.size(), 1 + reads.size());
        QCOMPARE(Bytes(t.written[0].begin() + 1, t.written[0].end()), reset[0]);
        for (std::size_t i = 0; i < reads.size(); ++i)
            QCOMPARE(Bytes(t.written[i + 1].begin() + 1, t.written[i + 1].end()), reads[i]);
        QCOMPARE(keys.size(), std::size_t(kKeyCount));
        for (const auto &[id, action] : keys)
            QVERIFY(action == factoryAction(1, id));

        // The board's answers to that read are our factory Fn table.
        for (const auto &r : fixtureSection("vendor-actions.txt", "fn-factory-read-answers"))
            for (std::size_t at = 6; at + 6 <= std::size_t(6) + r[5]; at += 6) {
                const auto id = static_cast<std::uint16_t>(r[at] << 8 | r[at + 1]);
                QVERIFY2(Action({r[at + 2], r[at + 3], r[at + 4], r[at + 5]}) == factoryAction(1, id),
                         qPrintable(QString::number(id, 16)));
            }

        // Default resets the same way.
        kb.resetLayer(0);
        QCOMPARE(t.written[11][1], std::uint8_t(0x11));
        QCOMPARE(t.written[11][2], std::uint8_t(0x00));

        // Fn1 too (akko-capture14.txt mark 1): 11 02 then the 10 packets of 83 02.
        auto sent = t.written.size();
        const auto fn1 = kb.resetLayer(2);
        const auto fn1Reset = fixtureSection("vendor-actions.txt", "fn1-reset");
        const auto fn1Reads = fixtureSection("vendor-actions.txt", "fn1-factory-read");
        QCOMPARE(t.written.size(), sent + 1 + fn1Reads.size());
        QCOMPARE(Bytes(t.written[sent].begin() + 1, t.written[sent].end()), fn1Reset[0]);
        for (std::size_t i = 0; i < fn1Reads.size(); ++i)
            QCOMPARE(Bytes(t.written[sent + 1 + i].begin() + 1, t.written[sent + 1 + i].end()), fn1Reads[i]);
        QCOMPARE(fn1.size(), std::size_t(kKeyCount));
        // The board's factory Fn1 layer is our factory table for it (the Default one).
        for (const auto &r : fixtureSection("vendor-actions.txt", "fn1-factory-read-answers"))
            for (std::size_t at = 6; at + 6 <= std::size_t(6) + r[5]; at += 6) {
                const auto id = static_cast<std::uint16_t>(r[at] << 8 | r[at + 1]);
                QVERIFY2(Action({r[at + 2], r[at + 3], r[at + 4], r[at + 5]}) == factoryAction(2, id),
                         qPrintable(QString::number(id, 16)));
            }

        // No other layer: nothing is sent.
        sent = t.written.size();
        QVERIFY_THROWS_EXCEPTION(Error, kb.resetLayer(3));
        QCOMPARE(t.written.size(), sent);
    }

    void readLayerLikeTheVendorApp()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        const auto keys = kb.readLayer(0);
        QCOMPARE(keys.size(), std::size_t(kKeyCount));

        std::ifstream in(FIXTURES_DIR "/vendor-keymap-read.txt");
        std::vector<Bytes> expected;
        for (std::string line; std::getline(in, line);)
            if (!line.empty() && line[0] != '#')
                expected.push_back(parseHex(line));
        QCOMPARE(expected.size(), std::size_t(10));
        QCOMPARE(t.written.size(), expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i)
            QCOMPARE(Bytes(t.written[i].begin() + 1, t.written[i].end()), expected[i]);
        for (const auto &[id, action] : keys)
            QVERIFY(action == factoryAction(0, id));
    }

    void readLayerRejectsShortAnswers()
    {
        FakeTransport t;
        FakeKeyboard kb0;
        t.respond = [&](const Bytes &w) {
            auto r = kb0(w);
            if (w[1] == 0x83 && w[5] == 9)
                r[0][7] = 0x7f;  // last packet names a key we didn't ask for
            return r;
        };
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(Error, kb.readLayer(1));
        QVERIFY_THROWS_EXCEPTION(Error, kb.readLayer(3));
    }

    void setKeyWritesThenReadsBack()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const Action back = kb.setKey(2, 0x62, keyAction(0x04));
        QVERIFY(back == keyAction(0x04));
        QCOMPARE(t.written.size(), std::size_t(2));
        const auto vendor = loadFrames("vendor-frames.txt");
        QCOMPARE(Bytes(t.written[0].begin() + 1, t.written[0].end()), vendor[7].frame);  // 03 02 A on Insert
        QCOMPARE(t.written[1][1], std::uint8_t(0x83));
        QVERIFY(board.keymap[2][0x62] == keyAction(0x04));
        QVERIFY(kb.readKey(2, 0x62) == keyAction(0x04));
    }

    void setKeyFailsWhenTheBoardKeepsTheOldAction()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.ignoreKeyWrites = true;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(Error, kb.setKey(0, 0x62, keyAction(0x04)));
    }

    // ---- Base Functions --------------------------------------------------
    void baseFunctionsLikeTheVendorApp()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.base[0x15] = 1;
        board.base[0x17] = 3;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const BaseFunctions b = kb.baseFunctions();
        QVERIFY(b.winKeyLock);
        QCOMPARE(b.pollingRate, std::uint8_t(3));
        QVERIFY(b.comboOptimization);
        QVERIFY(b.adaptiveCalibration);
        QCOMPARE(t.written.size(), std::size_t(4));
        const auto vendor = loadFrames("vendor-frames.txt");
        QCOMPARE(Bytes(t.written[0].begin() + 1, t.written[0].end()), vendor[9].frame);   // 84 15
        QCOMPARE(Bytes(t.written[1].begin() + 1, t.written[1].end()), vendor[11].frame);  // 84 17
    }

    void setBaseSettingWritesThenReadsBack()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const auto vendor = loadFrames("vendor-frames.txt");

        QCOMPARE(kb.setBaseSetting(BaseSetting::WinKeyLock, 1), 1);
        QCOMPARE(t.written.size(), std::size_t(2));
        QCOMPARE(Bytes(t.written[0].begin() + 1, t.written[0].end()), vendor[8].frame);  // 04 15 01
        QCOMPARE(Bytes(t.written[1].begin() + 1, t.written[1].end()), vendor[9].frame);  // 84 15

        QCOMPARE(kb.setBaseSetting(BaseSetting::PollingRate, 3), 3);
        QCOMPARE(Bytes(t.written[2].begin() + 1, t.written[2].end()), vendor[10].frame);  // 04 17 03
        QCOMPARE(kb.setBaseSetting(BaseSetting::AdaptiveCalibration, 0), 0);
        QCOMPARE(kb.setBaseSetting(BaseSetting::ComboOptimization, 0), 0);
        QVERIFY((board.base == std::map<std::uint8_t, std::uint8_t>{{0x15, 1}, {0x17, 3}, {0x18, 0}, {0x19, 0}}));
    }

    void setBaseSettingRefusesOutOfRange()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(Error, kb.setBaseSetting(BaseSetting::WinKeyLock, 2));
        QVERIFY_THROWS_EXCEPTION(Error, kb.setBaseSetting(BaseSetting::PollingRate, 7));
        QVERIFY(t.written.empty());
    }

    // The v1's debounce, options and sleep times: the v2 lacks them, refused before anything is sent.
    void v2RefusesTheSettingsItLacks()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        MemoryBoard memory(kb.model(), readKeyboard(kb));
        t.written.clear();
        for (BaseSetting s : {BaseSetting::Debounce, BaseSetting::WasdSwap, BaseSetting::AntiMistouch,
                              BaseSetting::RtStability, BaseSetting::IdleSleepBt, BaseSetting::IdleSleep24g,
                              BaseSetting::DeepSleepBt, BaseSetting::DeepSleep24g}) {
            QVERIFY(!kb.model().has(s));
            QVERIFY_THROWS_EXCEPTION(Error, kb.setBaseSetting(s, 0));
            QVERIFY_THROWS_EXCEPTION(Error, memory.setBaseSetting(s, 0));
        }
        QVERIFY(t.written.empty());
    }

    // One setting's value in BaseFunctions, both ways.
    void baseValuesRoundTrip()
    {
        const std::pair<BaseSetting, int> values[] = {
            {BaseSetting::WinKeyLock, 1},    {BaseSetting::PollingRate, 3},   {BaseSetting::ComboOptimization, 0},
            {BaseSetting::AdaptiveCalibration, 0}, {BaseSetting::Debounce, 12}, {BaseSetting::WasdSwap, 1},
            {BaseSetting::AntiMistouch, 1},  {BaseSetting::RtStability, 4},   {BaseSetting::IdleSleepBt, 60},
            {BaseSetting::IdleSleep24g, 90}, {BaseSetting::DeepSleepBt, 600}, {BaseSetting::DeepSleep24g, 65535},
        };
        BaseFunctions b;
        for (const auto &[s, v] : values)
            setBaseValue(b, s, v);
        for (const auto &[s, v] : values)
            QCOMPARE(baseValue(b, s), v);
        QCOMPARE(b.debounce, 12);
        QCOMPARE(b.deepSleep24g, 65535);
        QVERIFY(b.wasdSwap && b.antiMistouch && b.winKeyLock && !b.comboOptimization);
        QCOMPARE(findModel(kModelTac75heV1)->baseSettingMax(BaseSetting::Debounce), 50);
        QCOMPARE(findModel(kModelTac75heV1)->baseSettingMax(BaseSetting::RtStability), 5);
        QCOMPARE(findModel(kModelTac75heV1)->baseSettingMax(BaseSetting::IdleSleepBt), 65535);
        QCOMPARE(findModel(kModelTac75heV2)->baseSettingMax(BaseSetting::PollingRate), 6);
        QCOMPARE(findModel(kModelTac75heV2)->baseSettingMax(BaseSetting::WinKeyLock), 1);
    }

    void setBaseSettingFailsWhenTheBoardKeepsTheOldValue()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.ignoreBaseWrites = true;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(Error, kb.setBaseSetting(BaseSetting::ComboOptimization, 0));
    }

    void pollingRateTable()
    {
        const int hz[] = {1000, 500, 250, 125, 8000, 4000, 2000};
        for (int code = 0; code < 7; ++code) {
            QCOMPARE(pollingRateHz(code), hz[code]);
            QCOMPARE(pollingRateCode(hz[code]), code);
        }
        QCOMPARE(pollingRateHz(7), 0);
        QCOMPARE(pollingRateHz(-1), 0);
        QCOMPARE(pollingRateCode(300), -1);
    }

    // ---- key calibration -------------------------------------------------
    void readCalibrationLikeTheVendorApp()
    {
        FakeTransport t;
        replay(t, calibrationFrames("read-reply"));
        ByTechBoard kb(t);
        const auto keys = kb.readCalibration();
        const auto request = calibrationFrames("read-request");
        QCOMPARE(t.written.size(), request.size());
        for (std::size_t i = 0; i < request.size(); ++i)
            QCOMPARE(sent(t, i), request[i]);
        QCOMPARE(keys.size(), std::size_t(kKeyCount));
        QCOMPARE(keys[0], (KeyCalibration{0x01, 0x2994, 0x06c0}));
        QCOMPARE(keys[82], (KeyCalibration{0x65, 0x27f7, 0x0651}));
    }

    void calibrationSamplesFromCapture()
    {
        const auto frames = calibrationFrames("samples");
        auto a = calibrationSamples(asReport(frames[0]));
        QCOMPARE(a.size(), std::size_t(1));  // len 06: one entry, the rest is stale buffer
        QCOMPARE(a[0], (CalibrationSample{0x0d, 0x2c41, 0x089c, true}));
        auto b = calibrationSamples(asReport(frames[1]));
        QCOMPARE(b[0], (CalibrationSample{0x0d, 0x2c40, 0x08ab, false}));
        QVERIFY(calibrationSamples(asReport(calibrationFrames("keepalive")[0])).empty());
    }

    void calibrateKeepsAliveThenFinishes()
    {
        FakeTransport t;
        FakeKeyboard board;
        for (const auto &f : calibrationFrames("samples"))
            board.calibrationReports.push_back(asReport(f));
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        std::vector<CalibrationSample> seen;
        kb.calibrate([&] { return seen.size() < 2; },
                     [&](std::span<const CalibrationSample> s) { seen.insert(seen.end(), s.begin(), s.end()); });
        QCOMPARE(seen.size(), std::size_t(2));
        QCOMPARE(t.written.size(), std::size_t(2));
        QCOMPARE(sent(t, 0), calibrationFrames("keepalive")[0]);
        QCOMPARE(sent(t, 1), calibrationFrames("finish")[0]);
        QCOMPARE(board.calibration[0x0d], (std::pair<std::uint16_t, std::uint16_t>{10500, 0x089c}));
        QCOMPARE(board.calibration[0x0c], (std::pair<std::uint16_t, std::uint16_t>{10500, 1800}));
    }

    // ---- Mural ------------------------------------------------------------
    void muralSolidFramesMatchTheVendorApp()
    {
        const std::pair<const char *, std::array<std::uint8_t, 3>> cases[] = {
            {"red", {0xff, 0, 0}}, {"green", {0, 0xff, 0}}, {"blue", {0, 0, 0xff}}};
        for (const auto &[name, rgb] : cases) {
            std::vector<KeyColor> colors;
            for (const auto &k : layout())
                colors.push_back({k.id, rgb});
            const auto frames = muralFrames(colors);
            const auto captured = muralPackets(name);
            QCOMPARE(captured.size(), std::size_t(2));
            QCOMPARE(frames.size(), captured.size());
            for (std::size_t i = 0; i < frames.size(); ++i)
                QCOMPARE(frames[i], captured[i]);
        }
    }

    void muralKeyMapCoversTheCapturedLeds()
    {
        std::set<std::uint8_t> leds;
        for (const auto &k : layout()) {
            const auto l = muralLed(k.id);
            QVERIFY2(l.has_value(), qPrintable(QString::number(k.id, 16)));
            leds.insert(*l);
        }
        QCOMPARE(leds.size(), kMuralLeds);
        std::set<std::uint8_t> captured;
        for (const auto &[l, c] : muralDecode(muralPackets("red")))
            captured.insert(l);
        QCOMPARE(leds, captured);
        QCOMPARE(*muralLed(0x01), std::uint8_t(0x00));  // Esc: column 0, row 0
        QCOMPARE(*muralLed(0x62), std::uint8_t(0x70));  // Insert: column 14, row 0
        QCOMPARE(*muralLed(0x4d), std::uint8_t(0x4d));  // Right: column 9, row 5
        QVERIFY(!muralLed(0x99));
    }

    void muralCapturedRainbowRoundTrips()
    {
        const auto decoded = muralDecode(muralPackets("rainbow"));
        QCOMPARE(decoded.size(), kMuralLeds);
        std::vector<KeyColor> colors;
        for (const auto &k : layout()) {
            const std::uint16_t c = decoded.at(*muralLed(k.id));
            // RGB565 back to 8 bits per channel, low bits zero: encodes to the same value.
            colors.push_back({k.id, {std::uint8_t((c >> 11) << 3), std::uint8_t(((c >> 5) & 0x3f) << 2),
                                     std::uint8_t((c & 0x1f) << 3)}});
        }
        const auto frames = muralFrames(colors);
        QCOMPARE(frames.size(), std::size_t(5));
        QCOMPARE(muralDecode(frames), decoded);
    }

    void muralFramesCutGroupsAcrossPackets()
    {
        std::vector<KeyColor> colors;
        int i = 0;
        for (const auto &k : layout()) {  // 83 different RGB565 colours
            colors.push_back({k.id, {std::uint8_t((i & 31) << 3), std::uint8_t((i >> 5) << 2), 0}});
            ++i;
        }
        const auto frames = muralFrames(colors);
        QCOMPARE(frames.size(), std::size_t(6));  // 83 × 4 bytes = 332 = 5 × 56 + 52
        QCOMPARE(int(frames[5][5]), 52);
        for (std::size_t p = 0; p < frames.size(); ++p) {
            QCOMPARE(int(frames[p][3]), 6);
            QCOMPARE(int(frames[p][4]), int(p));
        }
        QCOMPARE(muralDecode(frames).size(), kMuralLeds);
        QCOMPARE(muralFrames({}).size(), std::size_t(2));  // all black
    }

    void muralStreamsChangesAndResends()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        int calls = 0;
        QElapsedTimer clock;
        clock.start();
        kb.streamMural([&] { return clock.elapsed() < 1100; },
                       [&](std::vector<KeyColor> &out) {
                           if (++calls != 1)
                               return false;
                           out = {{0x01, {0xff, 0, 0}}};
                           return true;
                       });
        // The frame at once, then the same one again after a second; nothing echoed or read back.
        QCOMPARE(board.mural.size(), std::size_t(4));
        QCOMPARE(board.mural[0], board.mural[2]);
        Frame first{};
        std::copy(board.mural[0].begin() + 1, board.mural[0].end(), first.begin());
        Frame second{};
        std::copy(board.mural[1].begin() + 1, board.mural[1].end(), second.begin());
        const std::array<Frame, 2> sentFrame{first, second};
        const auto leds = muralDecode(sentFrame);
        QCOMPARE(leds.at(0x00), std::uint16_t(0xf800));
        QCOMPARE(leds.at(0x08), std::uint16_t(0));
        QCOMPARE(t.written.size(), board.mural.size());
    }

    void muralStopsWhenAsked()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        kb.streamMural([] { return false; }, [](std::vector<KeyColor> &) { return true; });
        QVERIFY(t.written.empty());
    }

    void calibrateFinishesOnError()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.calibrationReports.push_back(asReport(calibrationFrames("samples")[0]));
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 kb.calibrate([] { return true; },
                                              [](std::span<const CalibrationSample>) { throw std::runtime_error("x"); }));
        QCOMPARE(board.finishes, 1);
    }

    // ---- per-key travel --------------------------------------------------
    void readTravelLikeTheVendorApp()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        const auto keys = kb.readTravel();
        QCOMPARE(keys.size(), std::size_t(kKeyCount));

        std::vector<Bytes> frames = travelFrames("read-actuation");
        for (const char *name : {"read-deadzones", "read-rt"})
            for (auto &f : travelFrames(name))
                frames.push_back(f);
        QCOMPARE(frames.size(), std::size_t(8 + 12 + 12));
        QCOMPARE(t.written.size(), frames.size());
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, i), frames[i]);
        QCOMPARE(keys[0].key, std::uint16_t(0x01));
        QCOMPARE(keys[0].actuation, std::uint16_t(0x78));
        QCOMPARE(keys[0].deadTop, std::uint16_t(0x1a));
        QVERIFY(!keys[0].rapidTrigger && !keys[0].deadZones);
    }

    void setActuationOnAllKeysLikeTheVendorApp()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        auto keys = kb.readTravel();
        t.written.clear();
        for (auto &k : keys)
            k.actuation = 274;  // 1.37 mm
        const auto back = kb.setTravel(TravelPart::Actuation, keys);
        const auto frames = travelFrames("write-actuation-all-1.37");
        QCOMPARE(frames.size(), std::size_t(8));
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, i), frames[i]);
        QCOMPARE(t.written.size(), std::size_t(8 + 32));  // then reads everything back
        QVERIFY(back == keys);
        QCOMPARE(board.travel[0x65].actuation, std::uint16_t(274));
    }

    void setTravelOnF12LikeTheVendorApp()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const std::uint16_t f12[] = {0x0d};
        KeyTravel k = kb.readTravel(f12)[0];

        auto check = [&](TravelPart part, const char *fixture) {
            t.written.clear();
            const auto back = kb.setTravel(part, std::span(&k, 1));
            QCOMPARE(sent(t, 0), travelFrames(fixture)[0]);
            QCOMPARE(t.written.size(), std::size_t(4));  // the write, then 93 96 99 for F12
            QVERIFY(back[0] == k);
        };
        k.actuation = 84;  // 0.42 mm
        check(TravelPart::Actuation, "write-actuation-f12-0.42");
        QCOMPARE(sent(t, 1), travelFrames("read-actuation-f12")[0]);
        QCOMPARE(sent(t, 3), travelFrames("read-rt-f12")[0]);
        k.rapidTrigger = true;
        k.press = k.release = 1;
        check(TravelPart::RapidTrigger, "write-rt-f12-on");
        k.press = 0x22;
        k.release = 0x39;
        check(TravelPart::RapidTrigger, "write-rt-f12-0.17-0.29");
        k.rapidTrigger = false;
        check(TravelPart::RapidTrigger, "write-rt-f12-off");
        k.deadZones = true;
        check(TravelPart::DeadZones, "write-dz-f12-on");
        k.deadZones = false;
        k.deadTop = 0x25;
        k.deadBottom = 0x2e;
        check(TravelPart::DeadZones, "write-dz-f12-off");
    }

    void deadZonesGoSevenKeysPerFrame()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        // 9 keys: a frame of 7, then a frame of 2, each a single packet.
        const std::uint16_t ids[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x0d};
        auto keys = kb.readTravel(ids);
        t.written.clear();
        for (auto &k : keys)
            k.deadZones = true;
        kb.setTravel(TravelPart::DeadZones, keys);
        const std::uint8_t lens[] = {7 * 8, 2 * 8};
        for (std::size_t i = 0; i < 2; ++i) {
            QCOMPARE(t.written[i][1], std::uint8_t(0x16));
            QCOMPARE(t.written[i][4], std::uint8_t(1));  // packet count
            QCOMPARE(t.written[i][5], std::uint8_t(0));  // packet index
            QCOMPARE(t.written[i][6], lens[i]);
        }
        QCOMPARE(t.written[2][1], std::uint8_t(0x93));  // then the read-back
        QVERIFY(board.travel[0x02].deadZones);
        QVERIFY(board.travel[0x0d].deadZones);
    }

    // ---- macros -----------------------------------------------------------
    void readMacrosLikeTheVendorApp_data()
    {
        QTest::addColumn<QString>("set");
        QTest::addColumn<int>("count");
        QTest::addColumn<int>("bytes");
        QTest::newRow("one") << "one" << 1 << 127;
        QTest::newRow("three") << "three" << 3 << 165;
        QTest::newRow("long") << "long" << 1 << 609;
        QTest::newRow("mods") << "mods" << 2 << 46;
        QTest::newRow("empty") << "empty" << 0 << 0;
    }
    void readMacrosLikeTheVendorApp()
    {
        QFETCH(QString, set);
        QFETCH(int, count);
        QFETCH(int, bytes);
        const std::string s = set.toStdString();
        FakeTransport t;
        replay(t, macroFrames(s + "-read-answers"));
        ByTechBoard kb(t);
        const auto macros = kb.readMacros();
        const auto frames = macroFrames(s + "-read");
        QCOMPARE(t.written.size(), frames.size());
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, i), frames[i]);
        QCOMPARE(int(macros.size()), count);
        QCOMPARE(int(macroStorageUsed(macros)), bytes);
    }

    void macroBlobMatchesTheVendorApp_data()
    {
        QTest::addColumn<QString>("set");
        QTest::newRow("one") << "one";
        QTest::newRow("three") << "three";
        QTest::newRow("long") << "long";
        QTest::newRow("mods") << "mods";
    }
    void macroBlobMatchesTheVendorApp()
    {
        // Parse what the board answered, write it again: the frames must be the app's.
        QFETCH(QString, set);
        const std::string s = set.toStdString();
        FakeTransport rt;
        replay(rt, macroFrames(s + "-read-answers"));
        const auto macros = ByTechBoard(rt).readMacros();

        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY(kb.writeMacros(macros) == macros);
        const auto frames = macroFrames(s + "-write");
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, i), frames[i]);
        QCOMPARE(sent(t, frames.size())[0], std::uint8_t(0x85));  // then read back
    }

    void macroContentsAsDecoded()
    {
        FakeTransport t;
        replay(t, macroFrames("three-read-answers"));
        const auto m = ByTechBoard(t).readMacros();
        QCOMPARE(m.size(), std::size_t(3));
        QCOMPARE(m[1].name, std::string("ab"));
        const std::vector<MacroStep> ab{{true, 50, 0x04}, {false, 50, 0x04}, {true, 50, 0x05}, {false, 1, 0x05}};
        QVERIFY(m[1].steps == ab);
        QCOMPARE(m[2].name, std::string("cc"));
        const std::vector<MacroStep> cc{{true, 137, 0x06}, {false, 1, 0x06}};
        QVERIFY(m[2].steps == cc);
    }

    void modifierStepsAsDecoded()
    {
        // akko-capture12.txt mark 8: a modifier step is dir 10 (down) / 90 (up), plain keys 00 / 80.
        FakeTransport t;
        replay(t, macroFrames("mods-read-answers"));
        const auto m = ByTechBoard(t).readMacros();
        QCOMPARE(m.size(), std::size_t(2));
        QCOMPARE(m[0].name, std::string("sh"));
        const std::vector<MacroStep> sh{{true, 50, 0xe1}, {true, 50, 0x04}, {false, 50, 0x04}, {false, 1, 0xe1}};
        QVERIFY(m[0].steps == sh);
        QCOMPARE(m[1].name, std::string("ct"));
        const std::vector<MacroStep> ct{{true, 50, 0xe4}, {true, 50, 0x06}, {false, 50, 0x06}, {false, 1, 0xe4}};
        QVERIFY(m[1].steps == ct);
    }

    void writeNoMacrosSendsOneEmptyPacket()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.macros = {0x04, 0x00, 0x03, 0x00, 0x02, 0x61, 0x62};
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY(kb.writeMacros({}).empty());
        QCOMPARE(sent(t, 0), macroFrames("empty-write")[0]);
        QCOMPARE(sent(t, 1), macroFrames("empty-read")[0]);
        QVERIFY(board.macros.empty());
    }

    void macroWithNoStepsIsJustItsName()
    {
        // The blob allows a name with zero actions: directory entry, then name_len and the name.
        const std::vector<Macro> empty{{"ok", {}}};
        QVERIFY(macroProblem(empty[0]).empty());
        const std::vector<std::uint8_t> blob{0x04, 0x00, 0x03, 0x00, 0x02, 0x6f, 0x6b};
        QVERIFY(macroBlob(empty) == blob);
        const auto back = parseMacroBlob(blob);
        QCOMPARE(back.size(), std::size_t(1));
        QCOMPARE(back[0].name, std::string("ok"));
        QVERIFY(back[0].steps.empty());
        QCOMPARE(int(macroStorageUsed(empty)), 7);
    }

    void writeMacrosSetsTheLastDelayToOne()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const Macro m{"xy", {{true, 50, 0x1b}, {false, 300, 0x1b}}};
        const auto back = kb.writeMacros(std::span(&m, 1));
        QCOMPARE(back.at(0).steps.back().delayMs, std::uint16_t(1));
        QCOMPARE(back.at(0).steps.front().delayMs, std::uint16_t(50));
    }

    void writeMacrosRefusesBeforeSending_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("steps");
        QTest::addColumn<int>("usage");
        QTest::newRow("short name") << "a" << 2 << 4;
        QTest::newRow("non-ascii name") << QString::fromUtf8("é!") << 2 << 4;
        QTest::newRow("no key") << "ab" << 2 << 0;
        QTest::newRow("too big") << "ab" << 1100 << 4;
    }
    void writeMacrosRefusesBeforeSending()
    {
        QFETCH(QString, name);
        QFETCH(int, steps);
        QFETCH(int, usage);
        Macro m{name.toStdString(), {}};
        for (int i = 0; i < steps; ++i)
            m.steps.push_back({i % 2 == 0, 50, std::uint8_t(usage)});
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(Error, kb.writeMacros(std::span(&m, 1)));
        QVERIFY(t.written.empty());
    }

    void writeMacrosFailsWhenTheBoardKeepsTheOldBlob()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.ignoreMacroWrites = true;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const Macro m{"ab", {{true, 50, 4}, {false, 1, 4}}};
        QVERIFY_THROWS_EXCEPTION(Error, kb.writeMacros(std::span(&m, 1)));
    }

    void manyMacrosRoundTrip()
    {
        // 20 macros: a directory of 80 bytes, read in packets (15 macros are captured: longDirectoriesLikeTheVendorApp).
        std::vector<Macro> ms;
        for (int i = 0; i < 20; ++i)
            ms.push_back({"m" + std::to_string(10 + i), {{true, 50, std::uint8_t(4 + i)}, {false, 1, std::uint8_t(4 + i)}}});
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY(kb.writeMacros(ms) == ms);
        QVERIFY(kb.readMacros() == ms);
    }

    void longDirectoriesLikeTheVendorApp_data()
    {
        QTest::addColumn<QString>("set");
        QTest::addColumn<int>("count");
        QTest::addColumn<int>("bytes");
        QTest::newRow("fifteen") << "fifteen" << 15 << 231;  // directory 60 B: 2 packets
        QTest::newRow("fourteen") << "fourteen" << 14 << 216; // directory 56 B: 1 packet
    }
    void longDirectoriesLikeTheVendorApp()
    {
        // akko-capture13.txt marks 1 and 4: reads and the write as the vendor app sends them.
        QFETCH(QString, set);
        QFETCH(int, count);
        QFETCH(int, bytes);
        const std::string s = set.toStdString();
        FakeTransport rt;
        replay(rt, longMacroFrames(s + "-read-answers"));
        const auto macros = ByTechBoard(rt).readMacros();
        const auto reads = longMacroFrames(s + "-read");
        QCOMPARE(rt.written.size(), reads.size());
        for (std::size_t i = 0; i < reads.size(); ++i)
            QCOMPARE(sent(rt, i), reads[i]);
        QCOMPARE(int(macros.size()), count);
        QCOMPARE(int(macroStorageUsed(macros)), bytes);
        QCOMPARE(QString::fromStdString(macros.back().name), QString("m15"));

        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY(kb.writeMacros(macros) == macros);
        const auto writes = longMacroFrames(s + "-write");
        for (std::size_t i = 0; i < writes.size(); ++i)
            QCOMPARE(sent(t, i), writes[i]);
        // The read-back after the write is the vendor's read again.
        for (std::size_t i = 0; i < reads.size(); ++i)
            QCOMPARE(sent(t, writes.size() + i), reads[i]);
    }

    void mouseStepsAsCaptured()
    {
        // akko-capture13.txt mark 7: "ms" = one recorded left click.
        FakeTransport t;
        replay(t, longMacroFrames("mouse-read-answers"));
        const auto m = ByTechBoard(t).readMacros();
        const auto frames = longMacroFrames("mouse-read");
        QCOMPARE(t.written.size(), frames.size());
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, i), frames[i]);
        QCOMPARE(int(m.size()), 1);
        const std::vector<MacroStep> click{{true, 62, kMacroMouseLeft, kMacroMouse}, {false, 1, kMacroMouseLeft, kMacroMouse}};
        QVERIFY(m[0] == (Macro{"ms", click}));

        FakeTransport wt;
        FakeKeyboard board;
        wt.respond = std::ref(board);
        ByTechBoard kb(wt);
        QVERIFY(kb.writeMacros(m) == m);
        QCOMPARE(sent(wt, 0), longMacroFrames("mouse-write")[0]);
        // A mouse step needs a button.
        QVERIFY(!macroProblem({"ms", {{true, 1, 0, kMacroMouse}}}).empty());
    }

    void otherMouseButtonStepsEncodeLikeTheLeftClick()
    {
        // GUESS (never captured in a macro): right, middle, back, forward = 02–05, the keymap's
        // numbering, in the same 20/a0 steps as the left click. Not sent to the board.
        const std::vector<std::uint8_t> buttons{kMacroMouseRight, kMacroMouseMiddle, kMacroMouseBack, kMacroMouseForward};
        QCOMPARE(int(kMacroMouseRight), 0x02);
        QCOMPARE(int(kMacroMouseForward), 0x05);
        std::vector<MacroStep> steps;
        for (const auto b : buttons) {
            steps.push_back({true, 50, b, kMacroMouse});
            steps.push_back({false, 50, b, kMacroMouse});
        }
        steps.back().delayMs = 1;
        const Macro m{"mb", steps};
        QVERIFY(macroProblem(m).empty());
        const std::vector<Macro> list{m};
        const auto blob = macroBlob(list);
        // Directory entry (4), name length and name (3), then 4 bytes a step.
        const std::size_t first = 4 + 1 + 2;
        for (std::size_t i = 0; i < buttons.size(); ++i) {
            const auto *p = blob.data() + first + 8 * i;
            QCOMPARE(Bytes(p, p + 4), (Bytes{0x20, 0x00, 0x32, buttons[i]}));
            const std::uint8_t delay = i + 1 == buttons.size() ? 0x01 : 0x32;
            QCOMPARE(Bytes(p + 4, p + 8), (Bytes{0xa0, 0x00, delay, buttons[i]}));
        }
        QVERIFY(parseMacroBlob(blob) == list);

        FakeTransport wt;
        FakeKeyboard board;
        wt.respond = std::ref(board);
        QVERIFY(ByTechBoard(wt).writeMacros(list) == list);
    }

    void unknownStepKindsAreKept()
    {
        // Direction bytes we don't know (40/c0, and the modifier bit on a plain key) come back
        // unchanged; a modifier step without its bit is written with it, as the board needs.
        const std::vector<std::uint8_t> blob{0x04, 0x00, 0x13, 0x00, 0x02, 0x75, 0x6b,
                                             0x40, 0x00, 0x05, 0x00, 0xc0, 0x00, 0x05, 0x07,
                                             0x10, 0x00, 0x05, 0x04, 0x00, 0x00, 0x01, 0xe1};
        const auto m = parseMacroBlob(blob);
        QCOMPARE(int(m[0].steps.size()), 4);
        QCOMPARE(int(m[0].steps[0].kind), 0x40);
        QCOMPARE(int(m[0].steps[1].kind), 0x40);
        QVERIFY(!m[0].steps[1].press);
        QCOMPARE(int(m[0].steps[2].kind), 0x10);
        QCOMPARE(int(m[0].steps[3].kind), int(kMacroKey));
        QVERIFY(macroProblem(m[0]).empty());  // usage 0 is fine on a step we don't know
        auto want = blob;
        want[19] = 0x10;
        QVERIFY(macroBlob(m) == want);
    }

    void macroActionEncoding()
    {
        // akko-capture7b.txt and akko-capture9.txt
        QCOMPARE(actionHex(macroAction({1, MacroLoop::Times, 1})), std::string("03 01 01 01"));
        QCOMPARE(actionHex(macroAction({0, MacroLoop::Times, 4})), std::string("03 01 04 00"));
        QCOMPARE(actionHex(macroAction({2, MacroLoop::UntilKeyPressed, 9})), std::string("03 02 00 02"));
        QCOMPARE(actionHex(macroAction({0, MacroLoop::WhileHeld, 0})), std::string("03 04 00 00"));
        QVERIFY_THROWS_EXCEPTION(Error, macroAction({0, MacroLoop::Times, 0}));
        QVERIFY_THROWS_EXCEPTION(Error, macroAction({256, MacroLoop::Times, 1}));
        QVERIFY((macroBinding({0x03, 0x01, 0x04, 0x02}) == MacroBinding{2, MacroLoop::Times, 4}));
        QVERIFY(!macroBinding({0x03, 0x03, 0x00, 0x00}));
        QVERIFY(!macroBinding(keyAction(4)));
    }

    void deleteMacroFixesTheBindings()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const std::vector<Macro> ms{{"aa", {{true, 50, 4}, {false, 1, 4}}},
                                    {"bb", {{true, 50, 5}, {false, 1, 5}}},
                                    {"cc", {{true, 50, 6}, {false, 1, 6}}}};
        kb.writeMacros(ms);
        board.keymap[0][0x62] = macroAction({1, MacroLoop::Times, 3});      // Insert → bb
        board.keymap[2][0x01] = macroAction({1, MacroLoop::WhileHeld, 0});  // Fn1 Esc → bb
        board.keymap[0][0x63] = macroAction({2, MacroLoop::Times, 2});      // Delete → cc
        board.keymap[1][0x64] = macroAction({0, MacroLoop::Times, 1});      // Fn Home → aa
        const auto del = kb.deleteMacro(1);
        QCOMPARE(del.macros.size(), std::size_t(2));
        QCOMPARE(del.macros[1].name, std::string("cc"));
        QCOMPARE(del.keys.size(), std::size_t(3));
        QVERIFY(board.keymap[0][0x62] == kUnbound);
        QVERIFY(board.keymap[2][0x01] == kUnbound);
        QVERIFY(board.keymap[0][0x63] == macroAction({1, MacroLoop::Times, 2}));
        QVERIFY(board.keymap[1][0x64] == macroAction({0, MacroLoop::Times, 1}));
        // Order: unbind first, then the blob, then renumber.
        std::vector<std::uint8_t> writes;
        for (const auto &w : t.written)
            if (w[1] == 0x03 || w[1] == 0x05)
                writes.push_back(w[1]);
        const std::vector<std::uint8_t> sentOrder{0x05, 0x03, 0x03, 0x05, 0x03};  // first 05: the setup
        QVERIFY(writes == sentOrder);
        QVERIFY_THROWS_EXCEPTION(Error, kb.deleteMacro(2));
    }

    // ---- per-key colours ------------------------------------------------
    void readColorsLikeTheVendorApp()
    {
        // Replays the board's own answers from akko-capture2.txt.
        const auto answers = colorFrames("read-all-answers");
        QCOMPARE(answers.size(), std::size_t(8));
        FakeTransport t;
        std::size_t n = 0;
        t.respond = [&](const Bytes &) {
            Bytes r{0x09};
            r.insert(r.end(), answers[n].begin(), answers[n].end());
            ++n;
            return std::vector<Bytes>{r};
        };
        ByTechBoard kb(t);
        const auto colors = kb.readColors();
        const auto frames = colorFrames("read-all");
        QCOMPARE(t.written.size(), frames.size());
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, i), frames[i]);
        QCOMPARE(colors.size(), std::size_t(kKeyCount));
        const std::array<std::uint8_t, 3> blue{0x00, 0x00, 0xff}, black{};
        QCOMPARE(colors[0].key, std::uint16_t(0x01));
        QVERIFY(colors[0].rgb == blue);
        QVERIFY(colors[1].rgb == black);
        const auto last = colors.back();
        QCOMPARE(last.key, std::uint16_t(0x65));
        QVERIFY(last.rgb == black);
    }

    void setColorsOnTheFRowLikeTheVendorApp()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const std::array<std::uint8_t, 3> red{0xff, 0x00, 0x00};
        // The vendor app's batches as the selection grew: Esc, F1-F4, F5-F12, then two more keys.
        const std::vector<std::vector<std::uint16_t>> batches{
            {0x01}, {0x02, 0x03, 0x04, 0x05}, {0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d}, {0x63}, {0x62}};
        for (const auto &ids : batches) {
            std::vector<KeyColor> keys;
            for (auto id : ids)
                keys.push_back({id, red});
            QVERIFY(kb.setColors(keys) == keys);
        }
        const auto frames = colorFrames("f-row");
        QCOMPARE(t.written.size(), frames.size());
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, i), frames[i]);
        QVERIFY(board.colors[0x0d] == red);
    }

    void setColorsSplitsIntoFramesOfEightKeys()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        std::vector<KeyColor> keys;
        for (auto id : keyReadOrder())
            keys.push_back({id, {0x12, 0x34, 0x56}});
        QVERIFY(kb.setColors(keys) == keys);
        QCOMPARE(t.written.size(), std::size_t(2 * 11));  // 11 frames of up to 8 keys, each read back
        for (std::size_t i = 0; i < t.written.size(); i += 2) {
            QCOMPARE(t.written[i][1], std::uint8_t(0x06));
            QCOMPARE(t.written[i][4], std::uint8_t(1));  // a single packet
            QVERIFY(t.written[i][6] <= 8 * 5);
            QCOMPARE(t.written[i + 1][1], std::uint8_t(0x86));
        }
        QVERIFY(board.colors[0x65] == (std::array<std::uint8_t, 3>{0x12, 0x34, 0x56}));
    }

    void setColorsFailsWhenTheBoardKeepsTheOldColour()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.ignoreColorWrites = true;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const KeyColor k{0x0d, {0xff, 0x00, 0x00}};
        QVERIFY_THROWS_EXCEPTION(Error, kb.setColors(std::span(&k, 1)));
    }

    void setTravelRefusesOutOfRangeValues()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        KeyTravel k;
        k.key = 0x0d;
        k.actuation = 120;
        QVERIFY(travelProblem(k, TravelPart::RapidTrigger).empty());  // off with 0 / 0, as shipped
        for (auto bad : {std::uint16_t(19), std::uint16_t(701)}) {
            k.actuation = bad;
            QVERIFY_THROWS_EXCEPTION(Error, kb.setTravel(TravelPart::Actuation, std::span(&k, 1)));
        }
        k.rapidTrigger = true;  // on needs at least 0.005 mm
        QVERIFY_THROWS_EXCEPTION(Error, kb.setTravel(TravelPart::RapidTrigger, std::span(&k, 1)));
        k.press = k.release = 701;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setTravel(TravelPart::RapidTrigger, std::span(&k, 1)));
        k.deadBottom = 101;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setTravel(TravelPart::DeadZones, std::span(&k, 1)));
        QVERIFY(t.written.empty());
    }

    void setTravelFailsWhenTheBoardKeepsTheOldValues()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.ignoreTravelWrites = true;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const std::uint16_t f12[] = {0x0d};
        KeyTravel k = kb.readTravel(f12)[0];
        k.actuation = 84;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setTravel(TravelPart::Actuation, std::span(&k, 1)));
    }

    // ---- advanced keys ----------------------------------------------------
    void advancedFramesMatchVendorApp()
    {
        int checked = 0;
        for (const char *name : {"mpt-a", "mpt-abc", "socd-ad-last", "socd-qe-key1", "socd-zc-key2", "socd-fg-neutral",
                                 "dks-space", "mt-p", "tgl-j", "end-4", "dks-insert-hold-1", "dks-insert-hold-all",
                                 "dks-insert-b-c"})
            for (const auto &f : advancedFrames(name, true)) {
                if (f[2] == 0x00)
                    continue;  // clears are checked below
                const AdvancedKey a = advancedOf(f);
                QVERIFY2(advancedProblem(a).empty(), name);
                const auto payload = encodeAdvanced(a);
                const Frame built = buildFrame(0x12, 0x00, payload, 1, 0, f[2]);
                QCOMPARE(Bytes(built.begin(), built.end()), f);
                ++checked;
            }
        QCOMPARE(checked, 13);

        const AdvancedKey mt = advancedOf(advancedFrames("mt-p", true)[0]);
        QCOMPARE(mt.type, AdvancedType::ModTap);
        QCOMPARE(mt.key, std::uint16_t(0x26));  // P
        QVERIFY(mt.action == keyAction(0x15) && mt.tap == keyAction(0x17));  // hold R, tap T
        QCOMPARE(mt.holdMs, std::uint16_t(322));

        const AdvancedKey tgl = advancedOf(advancedFrames("tgl-j", true)[0]);
        QVERIFY(tgl.type == AdvancedType::Toggle && tgl.key == 0x31 && tgl.action == keyAction(0x0e));
        QCOMPARE(tgl.holdMs, std::uint16_t(965));

        const AdvancedKey end = advancedOf(advancedFrames("end-4", true)[0]);
        QVERIFY(end.type == AdvancedType::Release && end.key == 0x12 && end.action == keyAction(0x22));

        const AdvancedKey socd = advancedOf(advancedFrames("socd-zc-key2", true)[0]);
        QVERIFY(socd.key == 0x38 && socd.key2 == 0x3a && socd.mode == SocdMode::Key2);
        QVERIFY(advancedKeyIds(socd) == std::vector<std::uint16_t>({0x38, 0x3a}));

        const AdvancedKey mpt = advancedOf(advancedFrames("mpt-abc", true)[1]);
        QCOMPARE(mpt.points.size(), kMultiPointSlots);
        QVERIFY(mpt.points[0] == (PointSlot{keyAction(0x04), 0x7f}));   // A at 0.635 mm
        QVERIFY(mpt.points[2] == (PointSlot{keyAction(0x06), 0x27f}));  // C at 3.195 mm

        const AdvancedKey dks = advancedOf(advancedFrames("dks-insert-b-c", true)[0]);
        QVERIFY(dks.depths == (std::array<std::uint16_t, 4>{200, 600, 600, 200}));
        QVERIFY(dksStroke(dks.rows[0].stages) == (DksStroke{1, 2}));  // B held bottom → release from bottom
        QVERIFY(dksStroke(dks.rows[1].stages) == (DksStroke{3, 3}));  // C once at full release
        QVERIFY(dksStroke(dks.rows[2].stages) == DksStroke{});
    }

    void dksStrokes()
    {
        using S = std::array<std::uint8_t, 4>;
        QVERIFY(dksStages({0, 1}) == (S{0x0e, 0, 0, 0}));
        QVERIFY(dksStages({0, 3}) == (S{0x06, 0x04, 0x0c, 0}));
        QVERIFY(dksStages({1, 2}) == (S{0, 0x0e, 0, 0}));
        QVERIFY(dksStages({2, 2}) == (S{0, 0, 0x0a, 0}));
        QVERIFY(dksStages({}) == S{});
        QVERIFY(dksStages({2, 1}) == S{});  // backwards: nothing
        for (int from = 0; from < 4; ++from)
            for (int to = from; to < 4; ++to)
                QVERIFY(dksStroke(dksStages({from, to})) == (DksStroke{from, to}));
        QVERIFY(!dksStroke(S{0x02, 0, 0, 0}).has_value());     // never captured: not ours to name
        QVERIFY(!dksStroke(S{0x0a, 0, 0x0a, 0}).has_value());
    }

    // Every row pattern: 34 of them, each with its own stage bytes, the single strokes first.
    void dksPatternsAreAllDistinct()
    {
        using S = std::array<std::uint8_t, 4>;
        const auto &all = dksPatterns();
        QCOMPARE(all.size(), std::size_t(34));
        QVERIFY(all[0].empty());
        std::set<S> seen;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const S s = dksPatternStages(all[i]);
            QVERIFY(seen.insert(s).second);
            QCOMPARE(dksPatternIndex(s), std::optional<std::size_t>(i));
            if (i >= 1 && i <= 10) {  // the single strokes, as dksStroke() names them
                QCOMPARE(all[i].size(), std::size_t(1));
                QVERIFY(dksStroke(s) == all[i][0]);
            } else if (i > 10) {
                QVERIFY(all[i].size() >= 2 && all[i].size() >= all[i - 1].size());
                QVERIFY(!dksStroke(s).has_value());
            }
        }
        QVERIFY(dksPatternStages(DksPattern{{0, 0}, {2, 2}}) == (S{0x0a, 0, 0x0a, 0}));
        QVERIFY(dksPatternStages(DksPattern{{0, 0}, {1, 3}}) == (S{0x0a, 0x06, 0x0c, 0}));
        QVERIFY(dksPatternStages(DksPattern{{0, 0}, {1, 1}, {2, 2}, {3, 3}}) == (S{0x0a, 0x0a, 0x0a, 0x0a}));
        QVERIFY(dksPatternStages(DksPattern{{0, 1}, {1, 1}}) == S{});  // touching: nothing
        QVERIFY(dksPatternStages(DksPattern{{2, 2}, {0, 0}}) == S{});  // out of order: nothing
        QVERIFY(!dksPatternIndex(S{0x02, 0, 0, 0}).has_value());
    }

    void decodeRejectsShortPayloads()
    {
        const Bytes mt{0x00, 0x26, 0, 0, 0, 0x15};
        QVERIFY(!decodeAdvanced(0x02, mt).has_value());
        QVERIFY(!decodeAdvanced(0x07, Bytes{0x00, 0x26}).has_value());  // unknown type
        const Bytes mpt{0x00, 0x38, 0x03, 0, 0, 0, 0x04, 0x00, 0x7f};  // says 3, holds 1
        QVERIFY(!decodeAdvanced(0x05, mpt).has_value());
    }

    void setAdvancedLikeTheVendorApp()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const auto frames = advancedFrames("mt-p");
        const AdvancedKey mt = advancedOf(frames[0]);
        const auto after = kb.setAdvanced(mt);
        // First a look at what the board has (an empty list), then the write and the vendor's
        // read-back: the list, then the key.
        QCOMPARE(t.written.size(), std::size_t(1 + 3));
        QCOMPARE(sent(t, 0), frames[1]);
        for (std::size_t i = 0; i < frames.size(); ++i)
            QCOMPARE(sent(t, 1 + i), frames[i]);
        QCOMPARE(after.size(), std::size_t(1));
        QVERIFY(after[0] == mt);
        QVERIFY(kb.readAdvancedKeys() == after);
    }

    void savingOverAnAdvancedKeyClearsItFirst()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        kb.setAdvanced(advancedOf(advancedFrames("mpt-a", true)[0]));
        t.written.clear();
        const auto writes = advancedFrames("mpt-abc", true);  // clear, then the new record
        kb.setAdvanced(advancedOf(writes[1]));
        std::vector<Bytes> ours;
        for (std::size_t i = 0; i < t.written.size(); ++i)
            if (sent(t, i)[0] == 0x12)
                ours.push_back(sent(t, i));
        QVERIFY(ours == writes);
        QCOMPARE(board.advanced.at(0x38).second, encodeAdvanced(advancedOf(writes[1])));
    }

    void socdClearsBothKeys()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const auto after = kb.setAdvanced(advancedOf(advancedFrames("socd-ad-last", true)[0]));
        QCOMPARE(after.size(), std::size_t(1));  // one record for the pair
        QCOMPARE(board.advanced.size(), std::size_t(2));
        t.written.clear();
        QVERIFY(kb.clearAdvanced(0x2d).empty());  // either key removes the pair
        std::vector<Bytes> ours;
        for (std::size_t i = 0; i < t.written.size(); ++i)
            if (sent(t, i)[0] == 0x12)
                ours.push_back(sent(t, i));
        QVERIFY(ours == advancedFrames("socd-ad-restore", true));
        QVERIFY(board.advanced.empty());

        // A new record on one key of a pair takes the whole pair away first.
        kb.setAdvanced(advancedOf(advancedFrames("socd-ad-last", true)[0]));
        AdvancedKey end = makeAdvanced(AdvancedType::Release, 0x2d);
        end.action = keyAction(0x22);
        const auto now = kb.setAdvanced(end);
        QCOMPARE(now.size(), std::size_t(1));
        QVERIFY(now[0] == end);
        QVERIFY(!board.advanced.contains(0x2b));
    }

    void setAdvancedOnSeveralKeys()
    {
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        // P already has a Release: it is cleared before the batch is written.
        AdvancedKey end = makeAdvanced(AdvancedType::Release, 0x26);
        end.action = keyAction(0x22);
        kb.setAdvanced(end);
        t.written.clear();

        std::vector<AdvancedKey> batch;
        for (std::uint16_t key : {0x26, 0x31, 0x38}) {
            AdvancedKey mt = makeAdvanced(AdvancedType::ModTap, key);
            mt.action = keyAction(0x15);
            mt.tap = keyAction(0x17);
            mt.holdMs = 322;
            batch.push_back(mt);
        }
        const auto after = kb.setAdvanced(batch);
        QCOMPARE(after.size(), std::size_t(3));
        for (const auto &a : batch)
            QVERIFY(std::find(after.begin(), after.end(), a) != after.end());
        std::vector<Bytes> ours;
        for (std::size_t i = 0; i < t.written.size(); ++i)
            if (sent(t, i)[0] == 0x12)
                ours.push_back(sent(t, i));
        QCOMPARE(ours.size(), std::size_t(1 + 3));  // P's clear, then the three records
        QCOMPARE(ours[0][2], std::uint8_t(0x00));
        // The list is read once before and once after, not per key.
        std::size_t lists = 0;
        for (std::size_t i = 0; i < t.written.size(); ++i)
            if (sent(t, i)[0] == 0x92 && sent(t, i)[5] == 0)
                ++lists;
        QCOMPARE(lists, std::size_t(2));

        const std::uint16_t keys[] = {0x26, 0x38};
        const auto left = kb.clearAdvanced(keys);
        QCOMPARE(left.size(), std::size_t(1));
        QCOMPARE(left[0].key, std::uint16_t(0x31));

        // Two records on one key: refused before anything is sent.
        t.written.clear();
        batch.resize(2);
        batch[1].key = batch[0].key;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(batch));
        QVERIFY(t.written.empty());
    }

    void setAdvancedRefusesBadRecords()
    {
        FakeTransport t;
        t.respond = FakeKeyboard{};
        ByTechBoard kb(t);
        AdvancedKey tgl = makeAdvanced(AdvancedType::Toggle, 0x31);
        tgl.action = keyAction(0x0e);
        tgl.holdMs = 1001;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(tgl));
        tgl.holdMs = 965;
        tgl.key = 0x50;  // not a key on this board
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(tgl));

        AdvancedKey dks = advancedOf(advancedFrames("dks-space", true)[0]);
        std::swap(dks.depths[0], dks.depths[1]);
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(dks));
        dks = advancedOf(advancedFrames("dks-space", true)[0]);
        dks.depths[1] = kMaxDksDepth + 1;  // the vendor app stops at 4.0 mm
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(dks));
        dks.depths[1] = kMaxDksDepth;
        dks.depths[2] = 701;  // 3.505 mm: past the actuation range, but the vendor's DKS allows it
        QVERIFY(advancedProblem(dks).empty());
        dks = advancedOf(advancedFrames("dks-space", true)[0]);
        dks.rows[0].action = kNoAction;  // stages without an action
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(dks));

        AdvancedKey socd = advancedOf(advancedFrames("socd-fg-neutral", true)[0]);
        socd.key2 = socd.key;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(socd));
        AdvancedKey mpt = advancedOf(advancedFrames("mpt-a", true)[0]);
        mpt.points.pop_back();
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(mpt));
        mpt = advancedOf(fixtureSection("vendor-ranges.txt", "multipoint-depth-max")[0]);
        mpt.points[0].depth = 681;  // past the vendor app's 3.4 mm
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(mpt));
        QVERIFY(t.written.empty());
    }

    // The vendor app's extremes (akko-capture13.txt) pass our checks and encode the same bytes.
    void vendorRangesAreAccepted()
    {
        for (const char *name : {"modtap-hold-max", "multipoint-depth-max"}) {
            const Bytes f = fixtureSection("vendor-ranges.txt", name)[0];
            const AdvancedKey a = advancedOf(f);
            QVERIFY2(advancedProblem(a).empty(), name);
            const Frame built = buildFrame(0x12, 0x00, encodeAdvanced(a), 1, 0, f[2]);
            QCOMPARE(Bytes(built.begin(), built.end()), f);
        }
        AdvancedKey mt = advancedOf(fixtureSection("vendor-ranges.txt", "modtap-hold-max")[0]);
        mt.holdMs = 0;  // the slider's other end
        QVERIFY(advancedProblem(mt).empty());

        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const std::uint16_t f12[] = {0x0d};
        KeyTravel k = kb.readTravel(f12)[0];
        auto u16 = [](const Bytes &f, int i) { return std::uint16_t(f[i] << 8 | f[i + 1]); };
        int checked = 0;
        for (const char *name : {"rt-on", "rt-press-min", "rt-both-min", "rt-press-max", "rt-both-max", "rt-off",
                                 "deadzone-both-min", "deadzone-bottom-max", "deadzone-both-max", "deadzone-off"}) {
            const Bytes f = fixtureSection("vendor-ranges.txt", name)[0];
            TravelPart part;
            if (f[0] == 0x19) {
                part = TravelPart::RapidTrigger;
                k.rapidTrigger = f[8];
                k.press = u16(f, 9);
                k.release = u16(f, 11);
            } else {
                part = TravelPart::DeadZones;
                k.deadTop = u16(f, 8);
                k.deadBottom = u16(f, 10);
                k.deadZones = u16(f, 12);
            }
            t.written.clear();
            const auto back = kb.setTravel(part, std::span(&k, 1));
            QVERIFY2(sent(t, 0) == f, name);
            QVERIFY(back[0] == k);
            ++checked;
        }
        QCOMPARE(checked, 10);
    }

    void setAdvancedFailsWhenTheBoardKeepsTheOldRecord()
    {
        FakeTransport t;
        FakeKeyboard board;
        board.ignoreAdvancedWrites = true;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(Error, kb.setAdvanced(advancedOf(advancedFrames("end-4", true)[0])));
    }

    void advancedListPacketsLikeTheVendorApp()
    {
        // akko-capture6b.txt: the list answer said one packet but len d8 (108 IDs); the app asked
        // for packets 1-3 of 4 and got the rest. Zeros and IDs that aren't keys are skipped.
        FakeTransport t;
        replay(t, fixtureSection("vendor-advanced.txt", "list-216-in"));
        ByTechBoard kb(t);
        auto ids = kb.advancedKeyList();
        const auto out = fixtureSection("vendor-advanced.txt", "list-216-out");
        QCOMPARE(t.written.size(), out.size());
        for (std::size_t i = 0; i < out.size(); ++i)
            QCOMPARE(sent(t, i), out[i]);
        QCOMPARE(ids.size(), keyReadOrder().size());
        std::sort(ids.begin(), ids.end());
        std::vector<std::uint16_t> keys(keyReadOrder().begin(), keyReadOrder().end());
        std::sort(keys.begin(), keys.end());
        QVERIFY(ids == keys);
    }

    void advancedListPast28()
    {
        // The board keeps one on every key (80 tried); past 28 IDs the list goes on in packets.
        FakeTransport t;
        FakeKeyboard board;
        t.respond = std::ref(board);
        const auto want = fillPast28(board);
        ByTechBoard kb(t);

        QVERIFY(sameIds(kb.advancedKeyList(), board));
        QCOMPARE(t.written.size(), std::size_t(2));
        QCOMPARE(sent(t, 1)[3], std::uint8_t(0x02));
        QCOMPARE(sent(t, 1)[4], std::uint8_t(0x01));

        t.written.clear();
        const auto got = kb.readAdvancedKeys();
        QCOMPARE(got.size(), want.size());
        for (const auto &a : want)
            QVERIFY(std::find(got.begin(), got.end(), a) != got.end());
        QCOMPARE(t.written.size(), std::size_t(2 + want.size()));  // the pair is read once

        // Saving and removing past the 28th key work (they used to report "kept another").
        AdvancedKey last = makeAdvanced(AdvancedType::Release, keyReadOrder()[60]);
        last.action = Action{0x00, 0x00, 0x00, 0x05};
        auto after = kb.setAdvanced(last);
        QVERIFY(std::find(after.begin(), after.end(), last) != after.end());
        after = kb.clearAdvanced(keyReadOrder()[39]);
        QCOMPARE(after.size(), want.size());
        QVERIFY(!board.advanced.contains(keyReadOrder()[39]));
    }

    void advancedListPast28WithoutPacketsReadsEachKey()
    {
        // If the further packets don't carry the rest (they repeat the first IDs), every key the
        // first packet didn't show is read on its own.
        FakeTransport t;
        FakeKeyboard board;
        board.listPacketsRepeat = true;
        t.respond = std::ref(board);
        const auto want = fillPast28(board);
        ByTechBoard kb(t);

        QVERIFY(sameIds(kb.advancedKeyList(), board));
        QCOMPARE(t.written.size(), std::size_t(2 + keyReadOrder().size() - 28));

        t.written.clear();
        const auto got = kb.readAdvancedKeys();
        QCOMPARE(got.size(), want.size());
        for (const auto &a : want)
            QVERIFY(std::find(got.begin(), got.end(), a) != got.end());
    }

    void advancedListThatDoesntAddUpThrows()
    {
        // A list that counts more keys than the per-key reads find is an error, not a short list.
        FakeTransport t;
        FakeKeyboard board;
        board.listPacketsRepeat = true;
        fillPast28(board);
        t.respond = [&](const Bytes &w) {
            auto out = board(w);
            if (w[1] == 0x92 && w[5] == 0 && w[6] == 0)
                out[0][6] += 2;
            return out;
        };
        ByTechBoard kb(t);
        QVERIFY_THROWS_EXCEPTION(Error, kb.advancedKeyList());
        QVERIFY_THROWS_EXCEPTION(Error, kb.readAdvancedKeys());
    }

    // ---- device discovery and lock ---------------------------------------
    void findHidrawPicksVendorInterface()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        addHidraw(root, "hidraw0", "HID_ID=0003:0000046D:0000C52B\n", kVendorRdesc);  // other device
        addHidraw(root, "hidraw1", kAkkoUevent, kKeyboardRdesc);                     // Akko, keys interface
        addHidraw(root, "hidraw2", kAkkoUevent, kVendorRdesc);                       // Akko, vendor interface
        QCOMPARE(QString::fromStdString(findHidraw(root.toStdString())), QString("/dev/hidraw2"));
    }

    void findHidrawUsesNameOrder()
    {
        QTemporaryDir dir;
        addHidraw(dir.path(), "hidraw2", kAkkoUevent, kVendorRdesc);
        addHidraw(dir.path(), "hidraw10", kAkkoUevent, kVendorRdesc);
        QCOMPARE(QString::fromStdString(findHidraw(dir.path().toStdString())), QString("/dev/hidraw10"));
    }

    void findConsumerHidrawPicksConsumerInterface()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        addHidraw(root, "hidraw0", kAkkoUevent, kKeyboardRdesc);
        addHidraw(root, "hidraw1", kAkkoUevent, QByteArray::fromHex("050c0901a1018504"));  // media keys
        addHidraw(root, "hidraw2", kAkkoUevent, kVendorRdesc);
        QCOMPARE(QString::fromStdString(findConsumerHidraw(root.toStdString())), QString("/dev/hidraw1"));
        QVERIFY_THROWS_EXCEPTION(Error, findConsumerHidraw((root + "/missing").toStdString()));
    }

    void effectKeysAndConsumerReports()
    {
        QCOMPARE(effectKeyAction(0), (Action{0x02, 0x00, 0x00, 0x07}));
        QCOMPARE(effectKeyAction(kEffectKeyCount - 1), (Action{0x02, 0x00, 0x00, 0x1b}));
        QVERIFY_THROWS_EXCEPTION(Error, effectKeyAction(kEffectKeyCount));
        QVERIFY_THROWS_EXCEPTION(Error, effectKeyAction(-1));
        for (int e = 0; e < kEffectKeyCount; ++e) {
            QCOMPARE(effectKeyEffect(effectKeyAction(e)), std::optional<int>(e));
            QVERIFY(capturedActionForm(effectKeyAction(e)));  // kept by profile backup
        }
        QCOMPARE(effectKeyEffect(consumerAction(0xe9)), std::nullopt);
        QCOMPARE(effectKeyEffect(consumerAction(0x06)), std::nullopt);
        QCOMPARE(effectKeyEffect(consumerAction(0x1c)), std::nullopt);
        QCOMPARE(effectKeyEffect(keyAction(0x09)), std::nullopt);
        const std::uint8_t held[] = {0x04, 0x0a, 0x00}, wide[] = {0x04, 0x83, 0x01}, other[] = {0x07, 0x0a, 0x00};
        QCOMPARE(consumerUsage(held), std::optional<std::uint16_t>(0x0a));
        QCOMPARE(consumerUsage(wide), std::optional<std::uint16_t>(0x183));
        QCOMPARE(consumerUsage(other), std::nullopt);
        QCOMPARE(consumerUsage(std::span(held, 2)), std::nullopt);
    }

    void findHidrawReportsMissingKeyboard()
    {
        QTemporaryDir dir;
        addHidraw(dir.path(), "hidraw0", kAkkoUevent, kKeyboardRdesc);
        try {
            findHidraw(dir.path().toStdString());
            QFAIL("expected an error");
        } catch (const Error &e) {
            QCOMPARE(QString(e.what()), QString("keyboard not found (is it plugged in?)"));
        }
        QVERIFY_THROWS_EXCEPTION(Error, findHidraw((dir.path() + "/missing").toStdString()));
    }

    // ---- several boards: registry, discovery, selection --------------------
    void modelRegistry()
    {
        const auto all = models();
        QVERIFY(all.size() >= 2);
        for (std::size_t i = 0; i < all.size(); ++i) {
            const Model &m = all[i];
            QVERIFY(!m.id.empty() && !m.name.empty());
            QCOMPARE(findModel(m.id), &m);
            QCOMPARE(findModel(m.vendorId, m.productId), &m);
            for (std::size_t j = i + 1; j < all.size(); ++j)
                QVERIFY(all[j].id != m.id && (all[j].vendorId != m.vendorId || all[j].productId != m.productId));
            QVERIFY(!m.configDescriptor.empty() && !m.layerNames.empty() && !m.effects.empty());
            QVERIFY(m.profileCountFallback >= 1 && m.profileCountFallback <= m.maxProfiles);
            QVERIFY(m.customEffect < 0 || m.effect(m.customEffect));
            std::set<int> ids;
            for (const auto &e : m.effects)
                QVERIFY(ids.insert(e.id).second && !e.name.empty());
            for (int code = 0; code < int(m.pollingRates.size()); ++code)
                QCOMPARE(m.pollingRateCode(m.pollingRateHz(code)), code);
        }
        QCOMPARE(findModel("nope"), nullptr);
        QCOMPARE(findModel(0x3151, 0x502A), nullptr);  // the RongYuan bootloader, never a keyboard

        // v2 holds exactly what the BY Tech code has always used.
        const Model &v2 = *findModel(kModelTac75heV2);
        QCOMPARE(QString::fromStdString(v2.name), QString("Akko TAC75 HE v2"));
        QCOMPARE(v2.vendorId, std::uint16_t(0x38EE));
        QCOMPARE(v2.productId, std::uint16_t(0x0016));
        QCOMPARE(v2.transport, TransportKind::Reports);
        QCOMPARE(v2.consumerReportId, kConsumerReportId);
        QCOMPARE(v2.layerCount(), kLayerCount);
        QCOMPARE(v2.keyCount, kKeyCount);
        QCOMPARE(v2.maxBrightness, kMaxBrightness);
        QCOMPARE(v2.maxSpeed, kMaxSpeed);
        QCOMPARE(v2.customEffect, kEffectCustom);
        QCOMPARE(int(v2.effects.size()), kEffectCustom + 1);
        QCOMPARE(v2.maxProfileName, kMaxProfileName);
        QCOMPARE(v2.profileCountFallback, 3);
        for (int code = -1; code < 8; ++code)
            QCOMPARE(v2.pollingRateHz(code), pollingRateHz(code));
        QVERIFY(v2.has(BaseSetting::WinKeyLock) && v2.has(AdvancedType::Release) && v2.has(ActionKind::Lighting));
        QVERIFY(v2.mural && v2.calibration && v2.layerReset && v2.macros && v2.perKeyColors && !v2.provisional);
        QVERIFY(v2.open);

        const Model &v1 = *findModel(kModelTac75heV1);
        QCOMPARE(QString::fromStdString(v1.name), QString("Akko TAC75 HE v1"));
        QCOMPARE(v1.vendorId, std::uint16_t(0x3151));
        QCOMPARE(v1.productId, std::uint16_t(0x502D));
        QCOMPARE(v1.transport, TransportKind::Feature);
        QCOMPARE(v1.configReportId, std::uint8_t(0));
        QCOMPARE(v1.consumerReportId, std::uint8_t(0x03));
        QCOMPARE(v1.visualiserBands, 16);
        QVERIFY(v1.provisional && !v1.profileNames() && !v1.mural);
        QCOMPARE(&all[0], &v2);  // automatic selection prefers today's board
    }

    void openBoardPerModel()
    {
        FakeKeyboard fake;
        fake.profile = 1;
        FakeTransport t;
        t.respond = std::ref(fake);
        const auto board = openBoard(*findModel(kModelTac75heV2), t);
        QVERIFY(dynamic_cast<ByTechBoard *>(board.get()));
        QCOMPARE(QString::fromStdString(board->model().id), QString("tac75he-v2"));
        QCOMPARE(board->profile(), 1);

        FakeFeatureTransport ft;
        QCOMPARE(QString::fromStdString(openBoard(*findModel(kModelTac75heV1), ft)->model().id), QString("tac75he-v1"));
        QVERIFY(ft.sent.empty());
    }

    // Both revisions plugged in at once, with their real report descriptors (the v1's read from
    // sysfs on our board, akko-protocol-3151.md), plus the v1's bootloader and another device.
    void findBoardsFindsEveryModel()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        const QByteArray v1 = "DRIVER=hid-generic\nHID_ID=0003:00003151:0000502D\nHID_NAME=       Akko Keyboard\n"
                              "HID_PHYS=usb-0000:04:00.3-2/input";
        const QByteArray v2 = "DRIVER=hid-generic\nHID_ID=0003:000038EE:00000016\nHID_NAME=TAC75 HE\n"
                              "HID_PHYS=usb-0000:04:00.3-1/input";
        const QByteArray v1Config = QByteArray::fromHex("06ffff0902a10109021580257f95407508b102c0");
        const QByteArray v1Consumer =
            QByteArray::fromHex("050c0901a101850319002a3c031500263c03950175108100c005010980a1018502");
        addHidraw(root, "hidraw0", v1 + "0\n", kKeyboardRdesc);
        addHidraw(root, "hidraw1", v1 + "1\n", v1Consumer + QByteArray::fromHex("06ffff0901a1018505"));
        addHidraw(root, "hidraw2", v1 + "2\n", v1Config);
        addHidraw(root, "hidraw3", "HID_ID=0003:00003151:0000502A\nHID_PHYS=usb-0000:04:00.3-3/input2\n", v1Config);
        addHidraw(root, "hidraw4", "HID_ID=0018:0000048D:00008353\nHID_PHYS=i2c-ITE8353:00\n", kVendorRdesc);
        addHidraw(root, "hidraw5", v2 + "0\n", kKeyboardRdesc);
        addHidraw(root, "hidraw6", v2 + "1\n", QByteArray::fromHex("050c0901a1018504"));
        addHidraw(root, "hidraw7", v2 + "2\n", kVendorRdesc);

        const auto boards = findBoards(root.toStdString());
        QCOMPARE(boards.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(boards[0].model->id), QString("tac75he-v2"));  // registry order
        QCOMPARE(QString::fromStdString(boards[0].configNode), QString("/dev/hidraw7"));
        QCOMPARE(QString::fromStdString(boards[0].consumerNode), QString("/dev/hidraw6"));
        QCOMPARE(QString::fromStdString(boards[0].identity), QString("usb-0000:04:00.3-1"));
        QCOMPARE(QString::fromStdString(boards[1].model->id), QString("tac75he-v1"));
        QCOMPARE(QString::fromStdString(boards[1].configNode), QString("/dev/hidraw2"));
        QCOMPARE(QString::fromStdString(boards[1].consumerNode), QString("/dev/hidraw1"));
        QCOMPARE(QString::fromStdString(boards[1].identity), QString("usb-0000:04:00.3-2"));
        // The v2-only helpers still find the v2's nodes.
        QCOMPARE(QString::fromStdString(findHidraw(root.toStdString())), QString("/dev/hidraw7"));
        QCOMPARE(QString::fromStdString(findConsumerHidraw(root.toStdString())), QString("/dev/hidraw6"));
    }

    void findBoardsGroupsAndOrdersNodes()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        const QByteArray v1 = "HID_ID=0003:00003151:0000502D\nHID_PHYS=usb-0000:00:14.0-";
        const QByteArray v1Config = QByteArray::fromHex("06ffff0902a101");
        // Two v1 boards: ports 9 and 4, nodes listed in name order (hidraw10 before hidraw2).
        addHidraw(root, "hidraw10", v1 + "9/input2\n", v1Config);
        addHidraw(root, "hidraw2", v1 + "4/input2\n", v1Config);
        addHidraw(root, "hidraw3", v1 + "4/input1\n", QByteArray::fromHex("050c0901a1018503"));
        // The v1's config signature somewhere other than the start isn't its config node.
        addHidraw(root, "hidraw4", v1 + "7/input1\n", QByteArray::fromHex("050c0901a10106ffff0902a101"));
        // A v2 without HID_PHYS: known by its node, and its consumer node can't be matched to it.
        addHidraw(root, "hidraw5", kAkkoUevent, kVendorRdesc);
        addHidraw(root, "hidraw6", kAkkoUevent, QByteArray::fromHex("050c0901a1018504"));

        const auto boards = findBoards(root.toStdString());
        QCOMPARE(boards.size(), std::size_t(3));
        QCOMPARE(QString::fromStdString(boards[0].identity), QString("/dev/hidraw5"));
        QCOMPARE(QString::fromStdString(boards[0].consumerNode), QString());
        QCOMPARE(QString::fromStdString(boards[1].identity), QString("usb-0000:00:14.0-4"));
        QCOMPARE(QString::fromStdString(boards[1].configNode), QString("/dev/hidraw2"));
        QCOMPARE(QString::fromStdString(boards[1].consumerNode), QString("/dev/hidraw3"));
        QCOMPARE(QString::fromStdString(boards[2].identity), QString("usb-0000:00:14.0-9"));
        QCOMPARE(QString::fromStdString(boards[2].configNode), QString("/dev/hidraw10"));
        QCOMPARE(findBoards(root.toStdString()), boards);  // stable

        QVERIFY(findBoards((root + "/missing").toStdString()).empty());
    }

    void chooseBoardRules()
    {
        const Model *v1 = findModel(kModelTac75heV1), *v2 = findModel(kModelTac75heV2);
        const std::vector<FoundBoard> boards{{v2, "/dev/hidraw7", "/dev/hidraw6", "usb-a-1"},
                                             {v1, "/dev/hidraw2", "/dev/hidraw1", "usb-a-2"},
                                             {v1, "/dev/hidraw9", "", "usb-a-3"}};
        QCOMPARE(chooseBoard(boards), &boards[0]);                // automatic: the v2
        QCOMPARE(chooseBoard(boards, ""), &boards[0]);
        QCOMPARE(chooseBoard(boards, "tac75he-v1"), &boards[1]);  // by model: its first board
        QCOMPARE(chooseBoard(boards, "usb-a-3"), &boards[2]);     // by identity
        QCOMPARE(chooseBoard(boards, "tac75he-v9"), &boards[0]);  // not plugged in: automatic
        QCOMPARE(chooseBoard(std::span(boards).subspan(1), "tac75he-v2"), &boards[1]);
        QCOMPARE(chooseBoard({}, "tac75he-v2"), nullptr);
        QCOMPARE(chooseBoard({}), nullptr);

        // Automatic prefers the v2 whatever the discovery order; a named choice is kept.
        const std::vector<FoundBoard> v1First{{v1, "/dev/hidraw2", "/dev/hidraw1", "usb-b-1"},
                                              {v2, "/dev/hidraw7", "/dev/hidraw6", "usb-b-2"},
                                              {v1, "/dev/hidraw9", "", "usb-b-3"}};
        QCOMPARE(chooseBoard(v1First), &v1First[1]);
        QCOMPARE(chooseBoard(v1First, "tac75he-v9"), &v1First[1]);
        QCOMPARE(chooseBoard(v1First, kModelTac75heV1), &v1First[0]);
        QCOMPARE(chooseBoard(v1First, "usb-b-3"), &v1First[2]);
        QCOMPARE(chooseBoard(std::span(v1First).first(1)), &v1First[0]);  // only the v1
        const std::vector<FoundBoard> twoV1{{v1, "/dev/hidraw2", "", "usb-c-2"}, {v1, "/dev/hidraw4", "", "usb-c-1"}};
        QCOMPARE(chooseBoard(twoV1), &twoV1[0]);  // one model: the first found

        QTemporaryDir dir;
        addHidraw(dir.path(), "hidraw0", kAkkoUevent, kKeyboardRdesc);
        try {
            findBoard({}, dir.path().toStdString());
            QFAIL("expected an error");
        } catch (const Error &e) {
            QCOMPARE(QString(e.what()), QString("keyboard not found (is it plugged in?)"));
        }
        addHidraw(dir.path(), "hidraw1", kAkkoUevent, kVendorRdesc);
        const FoundBoard b = findBoard("tac75he-v1", dir.path().toStdString());
        QCOMPARE(b.model, v2);
        QCOMPARE(QString::fromStdString(b.configNode), QString("/dev/hidraw1"));
    }

    void consumerReportIds()
    {
        const std::uint8_t v1[] = {0x03, 0x0a, 0x00}, v2[] = {0x04, 0x0a, 0x00};
        QCOMPARE(consumerUsage(v1, 0x03), std::optional<std::uint16_t>(0x0a));
        QCOMPARE(consumerUsage(v1), std::nullopt);
        QCOMPARE(consumerUsage(v2, findModel(kModelTac75heV2)->consumerReportId), std::optional<std::uint16_t>(0x0a));
    }

    // ---- feature-report transport ----------------------------------------
    void featureTransactPadsAndMatches()
    {
        FakeFeatureTransport t;
        t.staleReads = 1;  // the first read after each request still holds the previous answer
        t.respond = [](std::uint8_t, const Bytes &req) {
            Bytes answer(64, 0);
            answer[0] = req[0];
            answer[1] = 0xaa;
            return std::vector<Bytes>{answer};
        };
        const auto isAnswerTo = [](std::uint8_t cmd) {
            return [cmd](std::span<const std::uint8_t> a) { return a[0] == cmd; };
        };
        const std::uint8_t first[] = {0x80}, second[] = {0x84, 0x01};
        auto a = featureTransact(t, 0, first, 64, isAnswerTo(0x80), "80", 0, 3, 0);
        QCOMPARE(a.size(), std::size_t(64));
        QCOMPARE(a[0], std::uint8_t(0x80));
        QCOMPARE(t.sent.size(), std::size_t(1));
        QCOMPARE(t.sent[0].first, std::uint8_t(0));         // report ID 0: none on the wire
        QCOMPARE(t.sent[0].second.size(), std::size_t(64));  // padded with zeros
        QCOMPARE(t.sent[0].second[0], std::uint8_t(0x80));
        QVERIFY(std::all_of(t.sent[0].second.begin() + 1, t.sent[0].second.end(), [](auto b) { return b == 0; }));
        QCOMPARE(t.gets, 2);  // the stale read, then the answer
        a = featureTransact(t, 0, second, 64, isAnswerTo(0x84), "84", 0, 3, 0);
        QCOMPARE(a[0], std::uint8_t(0x84));
        QCOMPARE(t.gets, 4);  // the first read saw 80's answer again and was skipped
    }

    void featureTransactGivesUp()
    {
        FakeFeatureTransport t;  // never answers
        const std::uint8_t req[] = {0x8f};
        try {
            featureTransact(t, 0, req, 64, [](std::span<const std::uint8_t> a) { return a[0] == 0x8f; },
                            "8f", 0, 3, 2);
            QFAIL("expected an error");
        } catch (const Error &e) {
            QCOMPARE(QString(e.what()), QString("no response to 8f"));
        }
        QCOMPARE(t.sent.size(), std::size_t(3));  // 1 + retries
        QCOMPARE(t.gets, 9);                      // reads per request
        const Bytes tooLong(65, 0);
        QVERIFY_THROWS_EXCEPTION(Error, featureTransact(t, 0, tooLong, 64, [](auto) { return true; }, "x", 0, 1, 0));
        QCOMPARE(t.sent.size(), std::size_t(3));  // nothing sent
    }

    void transportsWithoutFeatureReports()
    {
        FakeTransport t;  // the BY Tech fake: reports only
        const std::uint8_t data[] = {0x80};
        QVERIFY_THROWS_EXCEPTION(Error, t.setFeature(0, data));
        QVERIFY_THROWS_EXCEPTION(Error, t.getFeature(0, 64));
        // A node that isn't hidraw refuses the ioctls with an Error, not a crash.
        HidrawTransport notHid("/dev/null");
        QVERIFY_THROWS_EXCEPTION(Error, notHid.setFeature(0, data));
        QVERIFY_THROWS_EXCEPTION(Error, notHid.getFeature(0, 64));
    }

    // ---- profile backup --------------------------------------------------
    // A profile read from one board and restored to a factory one: the writes go in
    // planRestore's order, only where the boards differ, and the board ends up the same.
    void profileRestoreOrder()
    {
        FakeKeyboard source;
        FakeTransport st;
        st.respond = std::ref(source);
        ByTechBoard skb(st);
        makeDistinctProfile(skb);
        const ProfileData want = readProfile(skb, 0);

        FakeKeyboard target;
        FakeTransport t;
        t.respond = std::ref(target);
        ByTechBoard kb(t);
        AdvancedKey extra = makeAdvanced(AdvancedType::Release, 0x2d);  // the file doesn't have it
        extra.action = keyAction(0x06);
        kb.setAdvanced(extra);
        const ProfileData now = readProfile(kb, 0);

        using K = RestoreStep::Kind;
        const auto steps = planRestore(want, now);
        std::vector<K> kinds;
        for (const auto &s : steps)
            kinds.push_back(s.kind);
        const std::vector<K> expected{K::Name, K::Macros, K::Key, K::Key, K::Key, K::ClearAdvanced, K::Advanced,
                                      K::Travel, K::Travel, K::Travel, K::Colors, K::WinKeyLock, K::Effect,
                                      K::Lighting};
        QCOMPARE(kinds, expected);
        QCOMPARE(steps[2].layer, 0);
        QCOMPARE(steps[4].layer, 2);
        QCOMPARE(steps[10].colors.size(), std::size_t(2));

        t.written.clear();
        applyRestore(kb, 0, want, steps);
        // The writes (reads have bit 7 set), in order, each kind once in a row.
        std::vector<std::pair<int, int>> writes;
        for (const auto &w : t.written)
            if (!(w[1] & 0x80) && (writes.empty() || writes.back() != std::pair<int, int>{w[1], w[2]}))
                writes.push_back({w[1], w[2]});
        const std::vector<std::pair<int, int>> order{{0x1a, 0x00}, {0x05, 0x00}, {0x03, 0x00}, {0x03, 0x01},
                                                     {0x03, 0x02}, {0x12, 0x00}, {0x13, 0x00}, {0x19, 0x00},
                                                     {0x16, 0x00}, {0x06, 0x00}, {0x04, 0x15}, {0x04, 0x02},
                                                     {0x04, 0x01}};
        QCOMPARE(writes, order);
        // Advanced keys: the extra one cleared, then the file's keys cleared and written.
        std::vector<std::uint16_t> cleared;
        for (const auto &w : t.written)
            if (w[1] == 0x12 && w[3] == 0x00)
                cleared.push_back(std::uint16_t(w[7] << 8 | w[8]));
        QCOMPARE(cleared.front(), std::uint16_t(0x2d));

        QVERIFY(readProfile(kb, 0) == want);
        // Restoring the same file again sends nothing.
        QVERIFY(planRestore(want, readProfile(kb, 0)).empty());
    }

    void profileRestoreRefusesWhatTheBoardCantTake()
    {
        FakeKeyboard board;
        FakeTransport t;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const ProfileData now = readProfile(kb, 0);
        auto refused = [&](const ProfileData &want, const QString &why) {
            try {
                planRestore(want, now);
                QFAIL("expected a refusal");
            } catch (const Error &e) {
                QVERIFY2(QString(e.what()).contains(why), e.what());
            }
        };

        ProfileData guess = now;
        guess.keymap[0][0].second = Action{0x07, 0x00, 0x00, 0x05};  // a system action, never captured
        refused(guess, "not a form captured");
        ProfileData far = now;
        far.travel[0].actuation = 900;  // 4.5 mm, past the 3.5 mm the board takes
        refused(far, "travel");
        ProfileData missing = now;
        missing.colors.pop_back();
        refused(missing, "1 keys missing");
        ProfileData twice = now;
        twice.keymap[2][1].first = twice.keymap[2][0].first;
        refused(twice, "twice");
        ProfileData bright = now;
        bright.lighting[Lighting::Brightness] = 21;
        refused(bright, "lighting");
        ProfileData name = now;
        name.name = std::string("Café");
        refused(name, "profile name");
        ProfileData macro = now;
        macro.macros = {Macro{"a", {}}};  // names need 2 characters
        refused(macro, "macros");

        // A GUESS form is fine as the key's own factory action (the factory Fn layer has some).
        std::uint16_t guessKey = 0;
        for (const auto &k : layout())
            if (!guessKey && !capturedActionForm(factoryAction(1, k.id)))
                guessKey = k.id;
        QVERIFY(guessKey);
        kb.setKey(1, guessKey, keyAction(0x04));
        QCOMPARE(planRestore(now, readProfile(kb, 0)).size(), std::size_t(1));
        // Lighting on/off is offered by the app, so it is restored on any key.
        ProfileData toggle = now;
        toggle.keymap[0][0].second = kLightingToggle;
        QCOMPARE(planRestore(toggle, now).size(), std::size_t(1));

        // A value the board already holds isn't written, so it isn't checked either.
        board.travel[0x01].actuation = 900;
        const ProfileData odd = readProfile(kb, 0);
        QVERIFY(planRestore(odd, odd).empty());
    }

    // ---- whole keyboard ---------------------------------------------------
    // Every profile is read in turn, then the one active before is active again.
    void keyboardReadVisitsEveryProfile()
    {
        FakeKeyboard board;
        board.profile = 1;
        FakeTransport t;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        kb.setProfileName(2, "Third");
        t.written.clear();
        const KeyboardData d = readKeyboard(kb);
        QCOMPARE(d.profiles.size(), std::size_t(3));
        QCOMPARE(d.active, 1);
        QCOMPARE(d.profiles[2].name, std::optional<std::string>("Third"));
        std::vector<int> switches;
        for (const auto &w : t.written)
            if (w[1] == 0x10 && w[2] == 0x00)
                switches.push_back(w[7]);
        QCOMPARE(switches, (std::vector<int>{0, 2, 1}));  // the active one is read first
        QCOMPARE(int(board.profile), 1);
    }

    // The v1's macros are one set for every profile: the offline copy keeps them so, and a
    // deletion rebinds the keys of every profile, each change naming its profile.
    void memoryBoardSharesV1Macros()
    {
        FakeKeyboard board;
        FakeTransport t;
        t.respond = std::ref(board);
        ByTechBoard real(t);
        KeyboardData d = readKeyboard(real);
        d.profiles.resize(4, d.profiles[0]);
        const Model &v1 = *findModel(kModelTac75heV1);
        QVERIFY(v1.macrosShared);
        const Macro a{"Ma", {{true, 10, 0x04, kMacroKey}, {false, 10, 0x04, kMacroKey}}};
        const Macro b{"Mb", {{true, 10, 0x05, kMacroKey}, {false, 10, 0x05, kMacroKey}}};
        for (auto &p : d.profiles)
            p.macros = {a};
        for (auto &[id, action] : d.profiles[2].keymap[0])
            if (id == 0x62)
                action = macroAction({1, MacroLoop::WhileHeld, 0});
        d.active = 0;
        MemoryBoard kb(v1, d);
        kb.writeMacros(std::vector<Macro>{a, b});
        for (const auto &p : kb.data().profiles)
            QCOMPARE(p.macros.size(), std::size_t(2));

        const auto gone = kb.deleteMacro(0);
        QCOMPARE(gone.macros.size(), std::size_t(1));
        for (const auto &p : kb.data().profiles)
            QCOMPARE(p.macros.size(), std::size_t(1));
        const auto moved = std::find_if(gone.keys.begin(), gone.keys.end(), [](const auto &k) { return k.key == 0x62; });
        QVERIFY(moved != gone.keys.end());
        QCOMPARE(moved->profile, 2);
        QCOMPARE(moved->action, macroAction({0, MacroLoop::WhileHeld, 0}));
        kb.setProfile(2);
        QCOMPARE(kb.readKey(0, 0x62), macroAction({0, MacroLoop::WhileHeld, 0}));
    }

    // The v1 keeps no macro names (the app's names file does): its offline copy and a restore
    // take a macro without one, as the board does. The v2 stores them: a name is still needed.
    void v1MacrosMayHaveNoName()
    {
        FakeKeyboard board;
        FakeTransport t;
        t.respond = std::ref(board);
        ByTechBoard real(t);
        KeyboardData d = readKeyboard(real);
        d.profiles.resize(4, d.profiles[0]);
        d.active = 0;
        const Model &v1 = *findModel(kModelTac75heV1);
        const Model &v2 = *findModel(kModelTac75heV2);
        QVERIFY(v1.macroNamesOptional);
        QVERIFY(!v2.macroNamesOptional);
        const Macro unnamed{"", {{true, 10, 0x04, kMacroKey}, {false, 10, 0x04, kMacroKey}}};
        const Macro named{"Mb", {{true, 10, 0x05, kMacroKey}, {false, 10, 0x05, kMacroKey}}};
        const std::vector<Macro> both{unnamed, named};

        MemoryBoard kb(v1, d);
        QCOMPARE(kb.writeMacros(both).size(), std::size_t(2));
        QVERIFY(kb.readMacros()[0].name.empty());
        Macro bad = named;
        bad.name = "x";  // a name given is still checked
        QVERIFY_THROWS_EXCEPTION(Error, kb.writeMacros(std::vector<Macro>{bad}));

        ProfileData want = d.profiles[0];
        want.macros = both;
        QVERIFY(!planRestore(want, d.profiles[0], v1).empty());

        KeyboardData d2 = d;
        d2.profiles.resize(3);
        MemoryBoard kb2(v2, d2);
        QVERIFY_THROWS_EXCEPTION(Error, kb2.writeMacros(both));
        QVERIFY_THROWS_EXCEPTION(Error, planRestore(want, d.profiles[0], v2));
    }

    // The app's offline copy: edits land on the active profile only, the checks are the board's,
    // and what needs the hardware is refused.
    void memoryBoardEditsLikeTheBoard()
    {
        FakeKeyboard board;
        FakeTransport t;
        t.respond = std::ref(board);
        ByTechBoard real(t);
        makeDistinctProfile(real);
        const KeyboardData start = readKeyboard(real);
        const Model &v2 = *findModel(kModelTac75heV2);
        MemoryBoard kb(v2, start);
        QVERIFY(sameKeyboard(kb.data(), start, v2));

        kb.setProfile(2);
        const unsigned before = kb.revision();
        kb.setKey(0, 0x62, keyAction(0x0b));
        QVERIFY(kb.revision() > before);
        QCOMPARE(kb.readKey(0, 0x62), keyAction(0x0b));
        QCOMPARE(kb.data().profiles[0].keymap[0], start.profiles[0].keymap[0]);  // profile 1 untouched
        QVERIFY(!sameKeyboard(kb.data(), start, v2));

        // A SOCD pair replaces whatever its keys held, and is listed once.
        AdvancedKey socd = makeAdvanced(AdvancedType::Socd, 0x64);
        socd.key2 = 0x66;
        kb.setAdvanced(socd);
        const auto adv = kb.readAdvancedKeys();
        QCOMPARE(std::count_if(adv.begin(), adv.end(), [](const AdvancedKey &a) { return a.key == 0x64 || a.key == 0x66; }), 1L);
        QVERIFY(kb.readAdvanced(0x67).type == AdvancedType::None);  // the old pair's other key is free
        kb.clearAdvanced(0x66);
        QVERIFY(kb.readAdvanced(0x64).type == AdvancedType::None);

        // Deleting macro 1 unbinds its keys; travel and colours are kept per part.
        kb.setProfile(0);
        const auto gone = kb.deleteMacro(0);
        QVERIFY(gone.macros.empty());
        QCOMPARE(kb.readKey(1, 0x62), kUnbound);
        KeyTravel far = kb.readTravel(std::vector<std::uint16_t>{0x0d})[0];
        far.actuation = 900;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setTravel(TravelPart::Actuation, std::vector<KeyTravel>{far}));
        far.actuation = 300;
        far.deadTop = 0;  // another part: not written by an Actuation change
        QCOMPARE(kb.setTravel(TravelPart::Actuation, std::vector<KeyTravel>{far})[0].deadTop, std::uint16_t(37));
        Lighting l = kb.lighting();
        l[Lighting::Brightness] = 21;
        QVERIFY_THROWS_EXCEPTION(Error, kb.setLighting(l));
        QVERIFY_THROWS_EXCEPTION(Error, kb.setProfileName(0, "Café"));
        QCOMPARE(kb.setBaseSetting(BaseSetting::PollingRate, 2), 2);
        QCOMPARE(kb.data().base.pollingRate, std::uint8_t(2));
        QVERIFY_THROWS_EXCEPTION(Error, kb.readCalibration());
        BandsHold hold;
        QVERIFY_THROWS_EXCEPTION(Error, kb.streamMural([] { return false; }, [](std::vector<KeyColor> &) { return false; }));

        // The active profile and the order of advanced keys don't make another configuration.
        KeyboardData moved = start;
        moved.active = 2;
        std::reverse(moved.profiles[0].advanced.begin(), moved.profiles[0].advanced.end());
        QVERIFY(sameKeyboard(moved, start, v2));

        // The lighting left out: effect, colour, brightness, speed and per-key colours don't count
        // there, and withLightingOf() takes them from the other side; a key still does.
        KeyboardData lit = start;
        lit.profiles[1].lighting[Lighting::Brightness] ^= 1;
        lit.profiles[1].lighting[Lighting::Effect] ^= 1;
        QVERIFY(!lit.profiles[1].colors.empty());
        lit.profiles[1].colors[0].rgb[0] ^= 0xff;
        QVERIFY(!sameKeyboard(lit, start, v2));
        QVERIFY(sameKeyboardExceptLighting(lit, start, v2));
        QVERIFY(withLightingOf(start, lit) == lit);
        auto &key = lit.profiles[1].keymap[0][0].second;
        key = key == keyAction(0x0b) ? keyAction(0x0c) : keyAction(0x0b);
        QVERIFY(!sameKeyboardExceptLighting(lit, start, v2));
    }

    // A whole keyboard written back: only the profiles that differ are visited, the active one is
    // active again, and the settings come last, the polling rate after the others.
    void keyboardApplyOrder()
    {
        FakeKeyboard board;
        FakeTransport t;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        const Model &v2 = kb.model();
        const KeyboardData now = readKeyboard(kb);
        MemoryBoard edit(v2, now);
        edit.setProfile(1);
        edit.setKey(0, 0x62, keyAction(0x0a));
        edit.setBaseSetting(BaseSetting::PollingRate, 1);
        edit.setBaseSetting(BaseSetting::ComboOptimization, 0);
        edit.setProfile(0);
        const auto plan = planKeyboard(edit.data(), now, v2);
        QCOMPARE(plan.size(), std::size_t(3));
        QVERIFY(plan.profiles[0].empty() && plan.profiles[2].empty());
        t.written.clear();
        QVERIFY(applyKeyboard(kb, edit.data(), plan, 0));
        std::vector<std::pair<int, int>> writes;
        for (const auto &w : t.written)
            if (!(w[1] & 0x80))
                writes.push_back({w[1], w[1] == 0x10 ? w[7] : w[2]});
        const std::vector<std::pair<int, int>> order{{0x10, 1}, {0x03, 0x00}, {0x10, 0}, {0x04, 0x18}, {0x04, 0x17}};
        QCOMPARE(writes, order);

        // Profile counts that differ are refused before anything is sent.
        KeyboardData fewer = now;
        fewer.profiles.pop_back();
        QVERIFY_THROWS_EXCEPTION(Error, planKeyboard(fewer, now, v2));
    }

    void lockIsExclusive()
    {
        QTemporaryDir dir;
        const std::string path = (dir.path() + "/magctl.lock").toStdString();
        {
            SessionLock first(path, 0);
            try {
                SessionLock second(path, 100);
                QFAIL("second lock should not be granted");
            } catch (const Error &e) {
                QCOMPARE(QString(e.what()), QString("keyboard busy (another magctl is running)"));
            }
        }
        SessionLock again(path, 0);  // released when the first one went away
    }
};

int runCoreTests(int argc, char **argv)
{
    CoreTests t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_core.moc"
