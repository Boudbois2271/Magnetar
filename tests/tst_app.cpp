// SPDX-License-Identifier: GPL-3.0-or-later
// Magnetar tests: the real Backend and DeviceWorker against the pretend keyboard, the theme
// and translator, and the whole QML window loaded offscreen.
#include "backend.h"
#include "hotplug_watch.h"
#include "keyboard_layout.h"
#include "report_listener.h"
#include "effect_key_listener.h"

#include <fcntl.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>
#include "color_palette.h"
#include "desktop_size.h"
#include "fake_transport.h"
#include "theme.h"
#include "translator.h"
#include "mural.h"
#include "mural_controller.h"
#include "profile_file.h"
#include "single_instance.h"
#include "visualiser.h"

#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QColor>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QSettings>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>

// QtTest's QTRY_* re-check their condition every 50 ms, so a condition the worker thread meets
// in 1 ms still costs 50: with ~470 of them that was most of this suite's run time. Same
// macros, same timeouts and conditions, re-checked every 2 ms.
#undef QTRY_IMPL
#define QTRY_IMPL(expr, timeoutAsGiven) \
    const auto qt_test_timeoutAsMs = std::chrono::milliseconds{timeoutAsGiven}; \
    const auto qt_test_step = std::chrono::milliseconds(2); \
    { QTRY_LOOP_IMPL(expr, qt_test_timeoutAsMs, qt_test_step) } \
    QTRY_TIMEOUT_DEBUG_IMPL(expr, qt_test_timeoutAsMs, qt_test_step)

using namespace akko;
using namespace akko::test;

namespace {

// One pretend keyboard shared by every session the backend opens, like the real board.
struct FakeBoard {
    std::mutex mutex;
    FakeKeyboard keyboard;
    std::vector<Bytes> written;       // every report sent, across sessions
    std::string failWith;             // when set, opening a session throws this
    bool gated = false;               // when set, opening a session waits for release()
    const Model *model = nullptr;     // what the board says it is; nullptr = the v2 (ByTechBoard)
    std::string path = "/dev/hidraw-test";
    std::vector<std::string> wanted;  // what each session was asked for (DeviceWorker::setWanted)
    std::vector<std::array<std::uint8_t, 16>> bands;  // every band frame streamed (streamBands)
    std::vector<char> bandEvents;  // streamBands: 's' started the music effect, 'c' went on held, 'e' ended it
    std::condition_variable gate;
    std::atomic<int> sessions{0};
    bool dropsMacroNames = false;  // reads its macros back without names, like the v1
    std::string macroNamesFile;    // the last Board::setMacroNamesFile

    void release()
    {
        {
            std::lock_guard lock(mutex);
            gated = false;
        }
        gate.notify_all();
    }

    int writesOf(std::uint8_t cmd, std::uint8_t sub)
    {
        std::lock_guard lock(mutex);
        return int(std::count_if(written.begin(), written.end(),
                                 [&](const Bytes &w) { return w[1] == cmd && w[2] == sub; }));
    }
};

// The v2 backend over the fake, saying it is another model: a board with that model's limits
// and features, for what the app shows and refuses (the v1's backend isn't merged here).
class ModelBoard : public ByTechBoard {
public:
    ModelBoard(Transport &t, const Model *model) : ByTechBoard(t), model_(model) {}
    const Model &model() const override { return model_ ? *model_ : ByTechBoard::model(); }

    std::function<void(const std::array<std::uint8_t, 16> &)> onBands;  // each frame streamBands sends
    std::function<void(char)> onBandEvent;
    bool dropNames = false;
    std::function<void(const std::string &)> onNamesFile;
    void setMacroNamesFile(std::string file) override
    {
        if (onNamesFile)
            onNamesFile(file);
    }
    std::vector<Macro> readMacros() override { return unnamed(ByTechBoard::readMacros()); }
    std::vector<Macro> writeMacros(std::span<const Macro> macros) override
    {
        if (!dropNames)
            return ByTechBoard::writeMacros(macros);
        std::vector<Macro> named(macros.begin(), macros.end());  // the v2 blob needs names
        for (auto &m : named)
            if (m.name.empty())
                m.name = "--";
        return unnamed(ByTechBoard::writeMacros(named));
    }
    MacroDeletion deleteMacro(int index) override
    {
        auto d = ByTechBoard::deleteMacro(index);
        d.macros = unnamed(std::move(d.macros));
        return d;
    }
    std::vector<Macro> unnamed(std::vector<Macro> macros) const
    {
        if (dropNames)
            for (auto &m : macros)
                m.name.clear();
        return macros;
    }
    void streamBands(const std::function<bool()> &keepGoing,
                     const std::function<bool(std::array<std::uint8_t, 16> &)> &nextBands,
                     BandsHold *hold = nullptr) override
    {
        if (!model().visualiserBands)
            return Board::streamBands(keepGoing, nextBands, hold);
        if (onBandEvent)
            onBandEvent(hold && hold->held ? 'c' : 's');
        if (hold)
            hold->held = true;
        std::array<std::uint8_t, 16> b{};
        while (keepGoing()) {
            if (nextBands(b) && onBands)
                onBands(b);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!hold && onBandEvent)
            onBandEvent('e');
    }
    void endBands(BandsHold &hold) override
    {
        if (hold.held && onBandEvent)
            onBandEvent('e');
        hold = {};
    }

private:
    const Model *model_;
};

class FakeSession : public Session {
public:
    explicit FakeSession(FakeBoard &board) : board_(board), kb_(transport_, board.model)
    {
        transport_.respond = [this](const Bytes &w) {
            std::lock_guard lock(board_.mutex);
            board_.written.push_back(w);
            return board_.keyboard(w);
        };
        kb_.onBands = [this](const std::array<std::uint8_t, 16> &b) {
            std::lock_guard lock(board_.mutex);
            board_.bands.push_back(b);
        };
        kb_.onBandEvent = [this](char e) {
            std::lock_guard lock(board_.mutex);
            board_.bandEvents.push_back(e);
        };
        kb_.dropNames = board.dropsMacroNames;
        kb_.onNamesFile = [this](const std::string &file) {
            std::lock_guard lock(board_.mutex);
            board_.macroNamesFile = file;
        };
    }
    akko::Board &board() override { return kb_; }
    std::string path() const override { return board_.path; }

private:
    FakeBoard &board_;
    FakeTransport transport_;

public:
    ModelBoard kb_;
};

SessionFactory fakeSessions(FakeBoard &board)
{
    return [&board](const std::string &wanted) -> std::unique_ptr<Session> {
        std::unique_lock lock(board.mutex);
        board.gate.wait(lock, [&] { return !board.gated; });
        board.wanted.push_back(wanted);
        if (!board.failWith.empty())
            throw Error(board.failWith);
        ++board.sessions;
        return std::make_unique<FakeSession>(board);
    };
}

// Two keyboards plugged in at once, as akko::chooseBoard picks: the one `wanted` names (a model
// id), else the first in the registry's order (the v2).
SessionFactory twoBoards(FakeBoard &v2, FakeBoard &v1)
{
    return [&v2, &v1](const std::string &wanted) -> std::unique_ptr<Session> {
        FakeBoard &board = wanted == kModelTac75heV1 ? v1 : v2;
        std::lock_guard lock(board.mutex);
        board.wanted.push_back(wanted);
        ++board.sessions;
        return std::make_unique<FakeSession>(board);
    };
}

QString readText(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

// Finds an item by objectName in the visual tree (Repeater delegates aren't QObject children).
QQuickItem *findItem(QQuickItem *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (auto *child : root->childItems())
        if (auto *found = findItem(child, name))
            return found;
    return nullptr;
}


// What spills out of the window, or scrolls, in the shown page: one line per problem. Only the
// boxes named in `scrolls` may scroll (lists that grow); everything else must fit as it is.
QStringList overflows(QQuickItem *item, QQuickItem *root, const QStringList &scrolls)
{
    QStringList found;
    if (!item || !item->isVisible() || item->opacity() == 0)
        return found;
    const QString cls = item->metaObject()->className();
    if (cls.contains("Overlay") || cls.contains("Popup") || cls.contains("ElevationEffect"))
        return found;  // drawn over the page, or a button's (invisible) shadow source
    if (cls.contains("Flickable")) {
        const QString box = item->parentItem() ? item->parentItem()->objectName() : QString();
        if (!scrolls.contains(box) && (item->property("contentHeight").toDouble() > item->height() + 1
                                       || item->property("contentWidth").toDouble() > item->width() + 1))
            found << QString("%1 scrolls: content %2 in %3").arg(box.isEmpty() ? cls : box)
                         .arg(item->property("contentHeight").toDouble()).arg(item->height());
        return found;  // what is inside scrolls with it
    }
    if (item->width() > 0 && item->height() > 0) {
        const QRectF r = item->mapRectToItem(root, QRectF(0, 0, item->width(), item->height()));
        if (r.bottom() > root->height() + 1 || r.right() > root->width() + 1)
            found << QString("%1 '%2' outside the window: %3,%4 %5x%6").arg(cls, item->objectName())
                         .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
    }
    for (auto *child : item->childItems())
        found << overflows(child, root, scrolls);
    return found;
}

// docs/ui-rules.md, "Spacing": the least room between two filled buttons, side by side or
// stacked, in ui units.
constexpr qreal kButtonGap = 6;

// A control the pointer can act on: buttons (switches, tabs, segments too), boxes, sliders, fields.
bool interactiveControl(const QQuickItem *item)
{
    return item->inherits("QQuickAbstractButton") || item->inherits("QQuickComboBox")
           || item->inherits("QQuickSlider") || item->inherits("QQuickRangeSlider")
           || item->inherits("QQuickSpinBox") || item->inherits("QQuickTextField");
}

struct PlacedControl {
    QQuickItem *item;
    QRectF rect;  // in the window, cut to what the clipping boxes around it show
};

// The visible interactive controls in the shown page, popups left out. A control's own insides
// (a box's field, a spin box's buttons) count as the control.
void placedControls(QQuickItem *item, QQuickItem *root, QRectF clip, QList<PlacedControl> &out)
{
    if (!item || !item->isVisible() || item->opacity() == 0)
        return;
    const QString cls = item->metaObject()->className();
    if (cls.contains("Overlay") || cls.contains("Popup"))
        return;
    const QRectF r = item->mapRectToItem(root, QRectF(0, 0, item->width(), item->height()));
    if (interactiveControl(item)) {
        // What is drawn, not the box: a switch's box has padding around its track.
        QRectF drawn;
        for (const char *part : {"background", "indicator", "contentItem"}) {
            auto *p = item->property(part).value<QQuickItem *>();
            if (!p || !p->isVisible() || p->opacity() == 0 || p->width() <= 0 || p->height() <= 0)
                continue;
            if (qstrcmp(part, "contentItem") == 0 && item->inherits("QQuickAbstractButton") && item->property("text").toString().isEmpty())
                continue;  // an empty label takes room but shows nothing
            drawn |= p->mapRectToItem(root, QRectF(0, 0, p->width(), p->height()));
        }
        const QRectF shown = (drawn.isEmpty() ? r : drawn).intersected(clip);
        if (shown.width() > 0 && shown.height() > 0)
            out.append({item, shown});
        return;
    }
    if (item->clip())
        clip = clip.intersected(r);
    for (auto *child : item->childItems())
        placedControls(child, root, clip, out);
}

QString controlName(const PlacedControl &c)
{
    QString cls = c.item->metaObject()->className();
    cls = cls.left(cls.indexOf("_QML"));
    const QString text = c.item->property("text").toString();
    return QString("%1 '%2'%3").arg(cls, c.item->objectName(), text.isEmpty() ? QString() : " \"" + text + "\"");
}

// Two visible controls on top of each other, or two filled buttons (AppButton, not "quiet")
// closer than the rules' gap (docs/ui-rules.md): one line per problem.
QStringList controlProblems(QQuickItem *root, qreal unit)
{
    QList<PlacedControl> controls;
    placedControls(root, root, QRectF(0, 0, root->width(), root->height()), controls);
    QStringList found;
    if (controls.size() < 2)
        found << QString("only %1 interactive control(s) found: the walk missed the page").arg(controls.size());
    auto filledButton = [](const PlacedControl &c) {
        return QString(c.item->metaObject()->className()).startsWith("AppButton_QML")
               && c.item->property("kind").toString() != "quiet";
    };
    for (int i = 0; i < controls.size(); ++i)
        for (int j = i + 1; j < controls.size(); ++j) {
            const QRectF a = controls[i].rect, b = controls[j].rect;
            const QRectF both = a.intersected(b);
            if (both.width() > 1 && both.height() > 1) {
                found << QString("%1 overlaps %2 (%3 x %4)").arg(controlName(controls[i]), controlName(controls[j]))
                             .arg(both.width()).arg(both.height());
                continue;
            }
            if (!filledButton(controls[i]) || !filledButton(controls[j]))
                continue;
            const bool sameRow = a.top() < b.bottom() - 1 && b.top() < a.bottom() - 1;
            const bool sameColumn = a.left() < b.right() - 1 && b.left() < a.right() - 1;
            if (sameRow) {
                const qreal gap = std::max(b.left() - a.right(), a.left() - b.right());
                if (gap < kButtonGap * unit - 0.5)
                    found << QString("%1 and %2 are %3 px apart side by side (at least %4)")
                                 .arg(controlName(controls[i]), controlName(controls[j])).arg(gap).arg(kButtonGap * unit);
            } else if (sameColumn) {
                const qreal gap = std::max(b.top() - a.bottom(), a.top() - b.bottom());
                if (gap < kButtonGap * unit - 0.5)
                    found << QString("%1 and %2 are %3 px apart stacked (at least %4)")
                                 .arg(controlName(controls[i]), controlName(controls[j])).arg(gap).arg(kButtonGap * unit);
            }
        }
    return found;
}

// Stands in for the desktop's audio: the test feeds the sink itself.
struct FakeAudio {
    std::mutex mutex;
    AudioCapture::Sink sink;
    AudioCapture::Status status;
    AudioCapture::Listing listing;
    AudioTarget target;
    int open = 0;

    struct Handle : AudioCapture {
        explicit Handle(FakeAudio &a) : audio(a) {}
        ~Handle() override
        {
            std::lock_guard lock(audio.mutex);
            audio.sink = {};
            --audio.open;
        }
        FakeAudio &audio;
    };
    AudioCaptureFactory factory()
    {
        return [this](AudioTarget target, AudioCapture::Sink sink, AudioCapture::Status status,
                      AudioCapture::Listing listing) -> std::unique_ptr<AudioCapture> {
            std::lock_guard lock(mutex);
            this->target = std::move(target);
            this->sink = std::move(sink);
            this->status = std::move(status);
            this->listing = std::move(listing);
            ++open;
            return std::make_unique<Handle>(*this);
        };
    }
    void list(AudioLists lists)
    {
        std::lock_guard lock(mutex);
        if (listing)
            listing(std::move(lists));
    }
    void play(std::span<const float> samples)
    {
        std::lock_guard lock(mutex);
        if (sink)
            sink(samples);
    }
};

std::vector<float> sineWave(double hz, double seconds, double amplitude = 0.5)
{
    std::vector<float> s(std::size_t(seconds * Visualiser::kRate));
    for (std::size_t i = 0; i < s.size(); ++i)
        s[i] = float(amplitude * std::sin(2 * M_PI * hz * double(i) / Visualiser::kRate));
    return s;
}

// The last whole Mural frame the board got, LED → RGB565; empty if none.
std::map<std::uint8_t, std::uint16_t> lastMuralFrame(FakeBoard &board)
{
    std::lock_guard lock(board.mutex);
    const auto &m = board.keyboard.mural;
    for (std::size_t end = m.size(); end > 0; --end) {
        const std::size_t count = m[end - 1][4], index = m[end - 1][5];
        if (index + 1 != count || end < count)
            continue;
        std::vector<Frame> packets;
        for (std::size_t i = end - count; i < end; ++i) {
            Frame f{};
            std::copy(m[i].begin() + 1, m[i].end(), f.begin());
            packets.push_back(f);
        }
        return muralDecode(packets);
    }
    return {};
}

}  // namespace

// Sidebar order; pages are told apart by these, never by bare numbers.
// PageMural has no sidebar entry: it is shown by index only.
enum Page { PageKeys, PageLighting, PageMacros, PageSettings, PageMural };

// The window on the Keys page with a fake keyboard, read and ready.
struct KeysWindow {
    FakeBoard board;
    QTemporaryDir dir;
    Backend backend{fakeSessions(board), dir.filePath("state.json")};
    Theme theme{dir.path(), nullptr, "/nonexistent-hyprctl"};
    Translator translator{dir.filePath("language"), ":/i18n"};
    DesktopSize ui{"/nonexistent-gsettings"};
    ColorPalette colorPalette{dir.filePath("settings.ini")};
    FakeAudio audio;
    MuralController mural{backend, dir.filePath("settings.ini"), audio.factory()};
    KeyboardLayout keyLayout;  // no keymap: US names
    QQmlApplicationEngine engine;
    QList<QQmlError> warnings;
    QQuickWindow *window = nullptr;
    QQuickItem *page = nullptr, *view = nullptr;

    bool open()
    {
        QObject::connect(&engine, &QQmlEngine::warnings, [this](const QList<QQmlError> &w) { warnings += w; });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("ui", &ui);
        engine.rootContext()->setContextProperty("colorPalette", &colorPalette);
        engine.rootContext()->setContextProperty("mural", &mural);
        engine.rootContext()->setContextProperty("keyLayout", &keyLayout);
        engine.load(QUrl("qrc:/Main.qml"));
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window)
            return false;
        window->setProperty("page", PageKeys);
        page = window->findChild<QQuickItem *>("keysPage");
        view = window->findChild<QQuickItem *>("keysKeyboard");
        return page && view;
    }
    QQuickItem *item(const char *name) const { return window->findChild<QQuickItem *>(name); }
    // Shows a page found by name: the sidebar order may change.
    void show(const char *name) const
    {
        auto *p = item(name);
        window->setProperty("page", p->parentItem()->childItems().indexOf(p));
    }
    void click(int key, Qt::KeyboardModifiers mods = Qt::NoModifier) const
    {
        QMetaObject::invokeMethod(view, "keyClicked", Q_ARG(int, key), Q_ARG(int, int(mods)));
    }
    QString cap(int key) const { return findItem(view, "key_" + QByteArray::number(key))->findChild<QQuickItem *>()->property("text").toString(); }
    QString capValue(int key) const { return findItem(findItem(view, "key_" + QByteArray::number(key)), "value")->property("text").toString(); }
    QString badge(int key) const { return findItem(findItem(view, "key_" + QByteArray::number(key)), "badge")->property("text").toString(); }
    QString warningText() const
    {
        QString text;
        for (const auto &w : warnings)
            text += w.toString() + "\n";
        return text;
    }
};

class AppTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QQuickStyle::setStyle("Material");
    }

    // ---- backend -----------------------------------------------------------
    void startsByReadingTheKeyboard()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        QVERIFY(b.connected());
        QCOMPARE(b.profile(), 1);
        QCOMPARE(b.profileCount(), 3);
        QCOMPARE(b.effect(), 2);
        QCOMPARE(b.color(), QString("#00ff00"));
        QCOMPARE(b.brightness(), 20);
        QCOMPARE(b.speed(), 4);
        QCOMPARE(b.firmware(), QString("v1.08"));
        QCOMPARE(b.devicePath(), QString("/dev/hidraw-test"));
        QCOMPARE(board.writesOf(0x04, 0x01), 0);  // reading never writes
    }

    void changesAreReadBack()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());

        QVERIFY(b.setColor("#ff0000"));
        QTRY_COMPARE(b.color(), QString("#ff0000"));
        b.setRainbow(true);
        QTRY_VERIFY(b.rainbow());
        QVERIFY(b.setColor("0af"));  // a colour also leaves rainbow, like the CLI
        QTRY_COMPARE(b.color(), QString("#00aaff"));
        QVERIFY(!b.rainbow());
        b.setEffect(5);
        QTRY_COMPARE(b.effect(), 5);
        b.setSpeed(1);
        QTRY_COMPARE(b.speed(), 1);
        b.setProfile(2);
        QTRY_COMPARE(b.profile(), 2);

        const int writes = int(board.written.size());
        QVERIFY(!b.setColor("not a colour"));
        b.setProfile(9);   // out of range: ignored
        b.setEffect(0x14); // unknown effect: ignored
        b.refresh();
        QTRY_VERIFY(int(board.written.size()) > writes);
        QCOMPARE(board.writesOf(0x10, 0x00), 1);
        QCOMPARE(board.writesOf(0x04, 0x02), 1);
    }

    void lightsRememberTheirBrightness()
    {
        FakeBoard board;
        QTemporaryDir dir;
        const QString state = dir.filePath("magctl/state.json");
        Backend b(fakeSessions(board), state);
        QTRY_VERIFY(b.ready());

        b.setBrightness(7);
        QTRY_COMPARE(b.brightness(), 7);
        QCOMPARE(readText(state), QString("{\"lastBrightness\": 7}"));  // shared with magctl
        b.setLightsOn(false);
        QTRY_VERIFY(!b.lightsOn());
        b.setLightsOn(true);
        QTRY_COMPARE(b.brightness(), 7);
        b.toggleLights();
        b.toggleLights();  // two quick toggles both happen
        QTRY_COMPARE(board.writesOf(0x04, 0x01), 5);
        QTRY_COMPARE(b.brightness(), 7);
    }

    void sliderDragsSendOnlyTheLastValue()
    {
        FakeBoard board;
        board.gated = true;  // hold the first session open while the "drag" happens
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        for (int v = 1; v <= 15; ++v)
            b.setBrightness(v);
        board.release();
        QTRY_COMPARE(b.brightness(), 15);
        QCOMPARE(board.writesOf(0x04, 0x01), 1);
    }

    void errorsAreShownThenRecovered()
    {
        FakeBoard board;
        board.failWith = "keyboard busy (another magctl is running)";
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_COMPARE(b.errorKind(), QString("busy"));
        QVERIFY(!b.connected());
        QCOMPARE(b.errorDetail(), QString("keyboard busy (another magctl is running)"));
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();
        }
        b.refresh();
        QTRY_VERIFY(b.connected());
        QVERIFY(b.errorKind().isEmpty());
        QVERIFY(b.ready());
    }

    void retriesOnItsOwn()
    {
        FakeBoard board;
        board.failWith = "keyboard not found (is it plugged in?)";
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_COMPARE(b.errorKind(), QString("notFound"));
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();  // "plugged in"
        }
        QTRY_VERIFY_WITH_TIMEOUT(b.connected(), 5000);  // the 3 s retry, no refresh() call
    }

    // With a udev watch, "not found" is retried only every 10 s; the watch's signal reconnects.
    void hotplugReconnects()
    {
        FakeBoard board;
        board.failWith = "keyboard not found (is it plugged in?)";
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setHotplugWatched(true);
        QTRY_COMPARE(b.errorKind(), QString("notFound"));
        b.refresh();  // the error that follows is seen with the watch on
        QTest::qWait(200);
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();  // "plugged in"
        }
        QTest::qWait(3500);
        QVERIFY(!b.connected());  // no 3 s retry
        b.keyboardAdded();
        QTRY_VERIFY(b.connected());
        b.keyboardAdded();  // connected: nothing to do
        QVERIFY(b.connected());
    }

    // Plugged in, the board's first node is announced before udev gave the seat user its other
    // nodes: the first open is refused. That used to flash the udev-rule banner for 3 s.
    void plugInDoesNotFlashThePermissionBanner()
    {
        FakeBoard board;
        board.failWith = "keyboard not found (is it plugged in?)";
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setHotplugWatched(true);
        QTRY_COMPARE(b.errorKind(), QString("notFound"));
        QStringList kinds;
        connect(&b, &Backend::connectionChanged, &b, [&] { kinds << b.errorKind(); });
        {
            std::lock_guard lock(board.mutex);
            board.failWith = "no permission for /dev/hidraw-test (udev rule missing?)";  // ACL not set yet
        }
        b.keyboardAdded();
        QTest::qWait(600);
        QVERIFY(!b.connected());
        QVERIFY2(!kinds.contains("permission"), qPrintable(kinds.join(",")));
        QCOMPARE(b.errorKind(), QString());  // "Connecting to the keyboard…"
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();  // udev is done
        }
        QTRY_VERIFY_WITH_TIMEOUT(b.connected(), 1000);  // retried soon, not after 3 s
        QVERIFY2(!kinds.contains("permission"), qPrintable(kinds.join(",")));
    }

    // A real lack of permission still says so: at once without a plug-in, after the grace with one.
    void missingUdevRuleIsStillShown()
    {
        FakeBoard board;
        board.failWith = "no permission for /dev/hidraw-test (udev rule missing?)";
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setHotplugWatched(true);
        QTRY_COMPARE(b.errorKind(), QString("permission"));
        QVERIFY(b.errorDetail().startsWith("no permission"));
        {
            std::lock_guard lock(board.mutex);
            board.failWith = "keyboard not found (is it plugged in?)";  // unplugged
        }
        b.refresh();
        QTRY_COMPARE(b.errorKind(), QString("notFound"));
        {
            std::lock_guard lock(board.mutex);
            board.failWith = "no permission for /dev/hidraw-test (udev rule missing?)";  // for good
        }
        QElapsedTimer clock;
        clock.start();
        b.keyboardAdded();
        QTRY_COMPARE(b.errorKind(), QString());
        QTRY_COMPARE_WITH_TIMEOUT(b.errorKind(), QString("permission"), 5000);
        QVERIFY(clock.elapsed() >= 2500);  // after the grace, not before
        QVERIFY(!b.connected());
    }

    void hotplugMatchesTheKeyboardOnly()
    {
        QVERIFY(HotplugWatch::isKeyboard("38ee", "0016"));
        QVERIFY(!HotplugWatch::isKeyboard("38ee", "0017"));
        QVERIFY(!HotplugWatch::isKeyboard("046d", "0016"));
        QVERIFY(!HotplugWatch::isKeyboard(nullptr, "0016"));
        HotplugWatch watch;  // opens and closes cleanly, whether udev is reachable or not
        Q_UNUSED(watch.active());
    }

    // An Fn brightness change on the board (fe 0b) shows without a read.
    void brightnessReportsAreShown()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        const int before = b.brightness();
        const int value = before == 5 ? 10 : 5;
        int fds[2];
        QCOMPARE(::pipe2(fds, O_NONBLOCK | O_CLOEXEC), 0);
        ReportListener listener;
        connect(&listener, &ReportListener::brightnessReported, &b, &Backend::brightnessReported);
        listener.listen(fds[0]);
        QVERIFY(listener.listening());
        QSignalSpy changed(&b, &Backend::stateChanged);
        const auto sentBefore = [&] { std::lock_guard lock(board.mutex); return board.written.size(); }();
        std::vector<std::uint8_t> r(akko::kReportLen, 0);
        r[0] = akko::kReportId;
        r[1] = 0xfe, r[2] = 0x0b, r[3] = 0x02, r[4] = std::uint8_t(value);
        r[akko::kReportLen - 1] = akko::checksum(std::span(r).subspan(1));
        std::vector<std::uint8_t> other = r;
        other[1] = 0x98;  // another unsolicited report: ignored
        QCOMPARE(::write(fds[1], other.data(), other.size()), ssize_t(other.size()));
        QCOMPARE(::write(fds[1], r.data(), r.size()), ssize_t(r.size()));
        QTRY_COMPARE(b.brightness(), value);
        QCOMPARE(changed.count(), 1);
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.written.size(), sentBefore);  // nothing sent, nothing read
        }
        ::close(fds[1]);  // like an unplug: the listener lets go
        QTRY_VERIFY(!listener.listening());
    }

    // The other Fn reports: the value shows at once; after an effect, colour or profile change
    // the board is read again (reads only), since those change more than the report carries.
    void fnReportsAreShownThenReadBack()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        int writeEnd = -1;
        auto cleanup = qScopeGuard([&] { if (writeEnd >= 0) ::close(writeEnd); });
        ReportListener listener;
        listener.setOpener([&] {
            int fds[2];
            if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0)
                return -1;
            writeEnd = fds[1];
            return fds[0];
        });
        b.setReportListener(&listener);
        QTRY_VERIFY(b.ready());
        QTRY_VERIFY(listener.listening());
        auto send = [&](std::initializer_list<std::uint8_t> bytes) {
            std::vector<std::uint8_t> r(akko::kReportLen, 0);
            r[0] = akko::kReportId;
            std::copy(bytes.begin(), bytes.end(), r.begin() + 1);
            r[akko::kReportLen - 1] = akko::checksum(std::span(r).subspan(1));
            QCOMPARE(::write(writeEnd, r.data(), r.size()), ssize_t(r.size()));
        };
        auto writes = [&] { std::lock_guard lock(board.mutex); return board.written.size(); };

        // Speed: shown, nothing read.
        int sessions = board.sessions;
        auto sent = writes();
        send({0xfe, 0x0b, 0x03, 0x01});
        QTRY_COMPARE(b.speed(), 1);
        QTest::qWait(Backend::kReportReadMs + 200);
        QCOMPARE(board.sessions.load(), sessions);
        QCOMPARE(writes(), sent);

        // Effect: shown, then the board's own colour/brightness/speed for it come with a read.
        {
            std::lock_guard lock(board.mutex);
            board.keyboard.lighting = {0x04, 0x07, 0xff, 0x00, 0x00, 12, 0x02};
        }
        send({0xfe, 0x0b, 0x01, 0x04});
        QTRY_COMPARE(b.effect(), 0x04);
        QTRY_COMPARE(b.brightness(), 12);
        QVERIFY(b.rainbow());
        QCOMPARE(b.speed(), 2);
        QVERIFY(board.sessions > sessions);

        // Colour (Fn+backslash): mode and colour shown.
        {
            std::lock_guard lock(board.mutex);
            board.keyboard.lighting = {0x04, 0x03, 0xff, 0x61, 0x00, 12, 0x02};
        }
        send({0xfe, 0x0b, 0x04, 0x03, 0xff, 0x61, 0x00});
        QTRY_COMPARE(b.color(), QString("#ff6100"));
        QVERIFY(!b.rainbow());

        // Profile (Fn+F10): read with its keymap.
        sessions = board.sessions;
        {
            std::lock_guard lock(board.mutex);
            board.keyboard.profile = 1;
        }
        send({0xfe, 0x09, 0x01});
        QTRY_COMPARE(b.profile(), 2);
        QVERIFY(board.sessions > sessions);
        {
            std::lock_guard lock(board.mutex);
            for (const auto &w : board.written)  // reads only
                QVERIFY2(w[1] & 0x80, qPrintable(QString("wrote %1 %2").arg(w[1], 2, 16, QChar('0')).arg(w[2], 2, 16, QChar('0'))));
        }
    }

    // Win lock (Fn+Win) sends no report: showing a page reads the board again.
    void showingAPageReadsTheBoard()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        {
            std::lock_guard lock(w.board.mutex);
            w.board.keyboard.base[0x15] = 1;
        }
        w.window->setProperty("page", PageSettings);
        QTRY_VERIFY(w.backend.winKeyLock());
        QTRY_COMPARE(w.item("winKeyLockSwitch")->property("checked").toBool(), true);
    }

    // Fn+Win pressed while Settings is already shown: read again every 2 s while it's shown.
    void settingsKeepsReadingWinLock()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w.window));
        w.window->setProperty("page", PageSettings);
        auto *winLock = w.item("winKeyLockSwitch");
        QTRY_COMPARE(w.board.sessions.load() > 0, true);
        QTest::qWait(300);  // the page change's own read is done
        {
            std::lock_guard lock(w.board.mutex);
            w.board.keyboard.base[0x15] = 1;
        }
        QTRY_COMPARE_WITH_TIMEOUT(winLock->property("checked").toBool(), true, 4000);
        // Another page: no more reads.
        w.window->setProperty("page", PageKeys);
        QTest::qWait(300);
        const int sessions = w.board.sessions;
        QTest::qWait(2500);
        QCOMPARE(w.board.sessions.load(), sessions);
    }

    void settingsAreWrittenAndReadBack()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        QVERIFY(!b.winKeyLock());
        QVERIFY(b.comboOptimization());
        QVERIFY(b.adaptiveCalibration());
        QCOMPARE(b.pollingRate(), 1000);
        QCOMPARE(b.pollingRates(), (QVariantList{125, 250, 500, 1000, 2000, 4000, 8000}));

        b.setWinKeyLock(true);
        QTRY_VERIFY(b.winKeyLock());
        b.setComboOptimization(false);
        QTRY_VERIFY(!b.comboOptimization());
        b.setAdaptiveCalibration(false);
        QTRY_VERIFY(!b.adaptiveCalibration());
        QCOMPARE(board.writesOf(0x04, 0x15), 1);
        QCOMPARE(board.writesOf(0x04, 0x18), 1);
        QCOMPARE(board.writesOf(0x04, 0x19), 1);

        QVERIFY(!b.setPollingRate(300));  // not a rate the board has
        b.refresh();
        QTRY_VERIFY(board.writesOf(0x84, 0x17) >= 3);
        QCOMPARE(board.writesOf(0x04, 0x17), 0);
    }

    void pollingRateWaitsForTheRestart()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.keymapReady());
        const int keymapReads = board.writesOf(0x83, 0x00);

        QVERIFY(b.setPollingRate(500));
        QTRY_VERIFY(b.restarting());
        QCOMPARE(b.pollingRate(), 500);  // the read-back, before the board goes away
        QCOMPARE(board.writesOf(0x04, 0x17), 1);
        {
            std::lock_guard lock(board.mutex);
            board.failWith = "keyboard not found (is it plugged in?)";  // off USB for a moment
        }
        QTest::qWait(Backend::kRestartWaitMs + 500);  // at least one failed attempt
        QVERIFY(b.restarting());
        QVERIFY(b.connected());
        QVERIFY(b.errorKind().isEmpty());  // no error banner while it restarts
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();  // back
        }
        QTRY_VERIFY(!b.restarting());
        QVERIFY(b.connected());
        QCOMPARE(b.pollingRate(), 500);
        QVERIFY(board.writesOf(0x83, 0x00) > keymapReads);  // everything read again
    }

    // ---- profile backup --------------------------------------------------
    void profileFileJsonRoundTrip()
    {
        FakeKeyboard board;
        FakeTransport t;
        t.respond = std::ref(board);
        ByTechBoard kb(t);
        makeDistinctProfile(kb);
        const ProfileData d = readProfile(kb, 0);
        const Model &v2 = *findModel(kModelTac75heV2);
        const QByteArray json = profileFileJson(d, 0, 0x0108, v2);
        const auto doc = QJsonDocument::fromJson(json).object();
        QCOMPARE(doc.value("format").toString(), QString("magnetar-profile"));
        QCOMPARE(doc.value("version").toInt(), 1);
        QCOMPARE(doc.value("device").toString(), QString("38ee:0016"));
        QCOMPARE(doc.value("model").toString(), QString("tac75he-v2"));
        QCOMPARE(doc.value("firmware").toString(), QString("v1.08"));
        QCOMPARE(doc.value("keymap").toObject().value("default").toObject().value("62").toString(),
                 QString("00 00 00 0a"));
        const auto read = parseProfileFile(json, v2);
        QVERIFY2(read.data, qPrintable(read.detail));
        QVERIFY(*read.data == d);
    }

    void profileFileSaveRestoreAndUndo()
    {
        FakeBoard board;
        {
            FakeTransport t;
            t.respond = std::ref(board.keyboard);
            ByTechBoard kb(t);
            makeDistinctProfile(kb);
        }
        const FakeKeyboard distinct = board.keyboard;
        // The fake adds a black entry for each key it is asked about: compare the lit keys.
        auto lit = [](const std::map<std::uint16_t, std::array<std::uint8_t, 3>> &colors) {
            std::map<std::uint16_t, std::array<std::uint8_t, 3>> out;
            for (const auto &[k, c] : colors)
                if (c != std::array<std::uint8_t, 3>{})
                    out[k] = c;
            return out;
        };
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setProfileBackupDir(dir.filePath("backups"));
        QTRY_VERIFY(b.ready());
        QCOMPARE(b.profileFileName(), QString("magnetar-Backup-test-%1.json").arg(QDate::currentDate().toString(Qt::ISODate)));

        const QString file = dir.filePath("saved.json");
        b.saveProfileFile(QUrl::fromLocalFile(file));
        QVERIFY(b.profileFileBusy());
        QTRY_VERIFY(!b.profileFileBusy());
        QVERIFY2(b.profileFileResult().value("ok").toBool(), qPrintable(b.profileFileResult().value("detail").toString()));
        QVERIFY(QFile::exists(file));

        // The board goes back to factory (the 2026-11-26 kind of accident), then the file comes back.
        {
            std::lock_guard lock(board.mutex);
            board.keyboard = FakeKeyboard{};
        }
        b.reload();
        QTRY_COMPARE(b.winKeyLock(), false);
        b.restoreProfileFile(QUrl::fromLocalFile(file));
        QTRY_VERIFY(!b.profileFileBusy());
        auto r = b.profileFileResult();
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("detail").toString()));
        QCOMPARE(r.value("action").toString(), QString("restore"));
        QVERIFY(r.value("matches").toBool());
        QVERIFY(r.value("changes").toInt() >= 10);
        QVERIFY(QFile::exists(r.value("backup").toString()));
        QVERIFY(b.canUndoRestore());
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.keyboard.keymap[0], distinct.keymap[0]);
            QCOMPARE(board.keyboard.keymap[2], distinct.keymap[2]);
            QCOMPARE(board.keyboard.advanced, distinct.advanced);
            QCOMPARE(lit(board.keyboard.colors), lit(distinct.colors));
            QCOMPARE(board.keyboard.macros, distinct.macros);
            QCOMPARE(board.keyboard.lighting, distinct.lighting);
            QCOMPARE(board.keyboard.base, distinct.base);
            QCOMPARE(board.keyboard.profileNames[0], distinct.profileNames[0]);
        }
        // The app shows the read-back.
        QTRY_VERIFY(b.winKeyLock());
        QCOMPARE(b.profileNames().value(0), QString("Backup test"));
        QCOMPARE(b.keyColors().value("1").toString(), QString("#ff0000"));
        QCOMPARE(b.effect(), int(kEffectCustom));

        // Undo puts back the profile as it was before the restore (factory here, name aside:
        // a stock name can't be written back).
        b.undoRestore();
        QTRY_VERIFY(!b.profileFileBusy());
        r = b.profileFileResult();
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("detail").toString()));
        QCOMPARE(r.value("action").toString(), QString("undo"));
        QVERIFY(!b.canUndoRestore());
        std::lock_guard lock(board.mutex);
        const FakeKeyboard factory;
        QCOMPARE(board.keyboard.keymap[0], factory.keymap[0]);
        QCOMPARE(board.keyboard.advanced, factory.advanced);
        QCOMPARE(lit(board.keyboard.colors), lit(factory.colors));
        QCOMPARE(board.keyboard.macros, factory.macros);
        QCOMPARE(board.keyboard.base, factory.base);
    }

    void profileFileRefused()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setProfileBackupDir(dir.filePath("backups"));
        QTRY_VERIFY(b.ready());
        const QString file = dir.filePath("p.json");
        b.saveProfileFile(QUrl::fromLocalFile(file));
        QTRY_VERIFY(!b.profileFileBusy());
        const QJsonObject good = QJsonDocument::fromJson(readText(file).toUtf8()).object();

        auto writesToBoard = [&] {
            std::lock_guard lock(board.mutex);
            return int(std::count_if(board.written.begin(), board.written.end(), [](const Bytes &w) {
                return !(w[1] & 0x80) && w[1] != 0x10;
            }));
        };
        auto refusal = [&](const QByteArray &bytes) -> QString {
            QFile f(file);
            f.open(QIODevice::WriteOnly | QIODevice::Truncate);
            f.write(bytes);
            f.close();
            b.restoreProfileFile(QUrl::fromLocalFile(file));
            if (!QTest::qWaitFor([&] { return !b.profileFileBusy(); }) || b.profileFileResult().value("ok").toBool())
                return "not refused";
            return b.profileFileResult().value("refusal").toString();
        };
        auto with = [&](const char *key, const QJsonValue &v) {
            QJsonObject o = good;
            o[key] = v;
            return QJsonDocument(o).toJson();
        };
        const int before = writesToBoard();

        QCOMPARE(refusal("not json"), QString("notProfile"));
        QCOMPARE(refusal(with("format", "something-else")), QString("notProfile"));
        QCOMPARE(refusal(with("device", "1234:5678")), QString("otherDevice"));
        QCOMPARE(refusal(with("version", 2)), QString("newerVersion"));
        QJsonObject travel = good.value("travel").toObject();
        QJsonObject key = travel.value("0d").toObject();
        key["actuation"] = 900;  // 4.5 mm: the board can't take it
        travel["0d"] = key;
        QCOMPARE(refusal(with("travel", travel)), QString("badValue"));
        QVERIFY(b.profileFileResult().value("detail").toString().contains("travel"));
        QJsonObject lighting = good.value("lighting").toObject();
        lighting["brightness"] = "high";
        QCOMPARE(refusal(with("lighting", lighting)), QString("badValue"));

        QCOMPARE(writesToBoard(), before);  // nothing was sent
        QVERIFY(!QDir(dir.filePath("backups")).exists());  // no backup for a refused file
        QVERIFY(!b.canUndoRestore());

        // Without a folder for the automatic backup, nothing is restored.
        Backend noBackups(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(noBackups.ready());
        QFile f(file);
        f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        f.write(QJsonDocument(good).toJson());
        f.close();
        noBackups.restoreProfileFile(QUrl::fromLocalFile(file));
        QCOMPARE(noBackups.profileFileResult().value("refusal").toString(), QString("backupFailed"));
    }

    void calibrationShowsDepthAndSavesOnFinish()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        QCOMPARE(b.calibrationSaved(), -1);
        {
            // F12 (0d) pressed to 2204, then 2219: 10500 → 2204 of a stored 10500 → 1800 is 95 %.
            std::lock_guard lock(board.mutex);
            board.keyboard.calibrationReports.push_back(reply(0x94, 0x02, {0x00, 0x0d, 0xac, 0x41, 0x08, 0x9c}));
            board.keyboard.calibrationReports.push_back(reply(0x94, 0x02, {0x00, 0x0d, 0x2c, 0x40, 0x08, 0xab}));
            board.keyboard.calibrationReports.push_back(reply(0x94, 0x02, {0x00, 0x0c, 0xa0, 0x00, 0x20, 0x00}));
        }
        b.startCalibration();
        QVERIFY(b.calibrating());
        QTRY_COMPARE(b.calibrationDepth().value("13").toInt(), 95);
        QTRY_COMPARE(b.calibrationDepth().value("12").toInt(), 26);  // 0x2000 = 8192: a quarter of the way
        QCOMPARE(b.calibrationFull(), 1);
        QCOMPARE(board.writesOf(0x94, 0x05), 10);

        b.finishCalibration();
        QVERIFY(!b.calibrating());
        QTRY_COMPARE(b.calibrationSaved(), 2);
        QCOMPARE(board.writesOf(0x94, 0x04), 1);
        QCOMPARE(board.writesOf(0x94, 0x05), 20);  // read again after Finish
        std::lock_guard lock(board.mutex);
        QCOMPARE(board.keyboard.calibration[0x0d].second, std::uint16_t(0x089c));
        QCOMPARE(board.keyboard.calibration[0x0c].second, std::uint16_t(0x2000));
    }

    void calibrationFinishesWhenTheAppCloses()
    {
        FakeBoard board;
        QTemporaryDir dir;
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            QTRY_VERIFY(b.ready());
            b.startCalibration();
            QTRY_VERIFY(board.writesOf(0x94, 0x00) >= 1);
        }
        QCOMPARE(board.writesOf(0x94, 0x04), 1);
    }

    void keymapIsReadOnceAndKeptUpToDate()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.keymapReady());
        QCOMPARE(b.keymap().size(), 3);
        QCOMPARE(b.keymap()[0].toMap().value("1").toMap().value("code").toString(), QString("00 00 00 29"));
        QCOMPARE(board.writesOf(0x83, 0x00), 10);

        // A plain refresh (window focus) doesn't read the keymap again; Ctrl+R does.
        b.refresh();
        QTRY_VERIFY(board.writesOf(0x84, 0x01) >= 2);
        QCOMPARE(board.writesOf(0x83, 0x00), 10);
        b.reload();
        QTRY_COMPARE(board.writesOf(0x83, 0x00), 20);

        // A write sends 03 LL, reads the key back and shows the read-back.
        QVERIFY(b.setKeyAction(2, 0x62, b.comboCode(0x01, {0x19})));
        QTRY_COMPARE(b.keymap()[2].toMap().value(QString::number(0x62)).toMap().value("code").toString(),
                     QString("00 01 19 00"));
        QCOMPARE(board.writesOf(0x03, 0x02), 1);
        {
            std::lock_guard lock(board.mutex);
            QVERIFY(board.keyboard.keymap[2][0x62] == comboAction(0x01, std::vector<std::uint8_t>{0x19}));
        }
        QVERIFY(b.restoreKeyDefault(2, 0x62));
        QTRY_COMPARE(b.keymap()[2].toMap().value(QString::number(0x62)).toMap().value("code").toString(),
                     QString("00 00 00 49"));

        // The same action on several keys: one 03 LL per key.
        QVERIFY(b.setKeyActions(1, {0x62, 0x63, 0x64}, b.keyCode(0x04)));
        QTRY_VERIFY([&] {
            for (int key : {0x62, 0x63, 0x64})
                if (b.keymap()[1].toMap().value(QString::number(key)).toMap().value("code").toString() != "00 00 00 04")
                    return false;
            return true;
        }());
        QCOMPARE(board.writesOf(0x03, 0x01), 3);
        QVERIFY(!b.setKeyActions(1, {0x62, 0x7f}, b.keyCode(0x04)));  // one bad key: nothing
        QVERIFY(!b.setKeyActions(1, {}, b.keyCode(0x04)));

        // Switching profile reads the new profile's keymap.
        const int reads = board.writesOf(0x83, 0x00);
        b.setProfile(2);
        QTRY_COMPARE(board.writesOf(0x83, 0x00), reads + 10);

        // Bad input sends nothing.
        QVERIFY(!b.setKeyAction(3, 0x62, "00 00 00 04"));
        QVERIFY(!b.setKeyAction(0, 0x7f, "00 00 00 04"));
        QVERIFY(!b.setKeyAction(0, 0x62, "nonsense"));
        QCOMPARE(b.comboCode(0, {0x04, 0x05}), QString());
        QCOMPARE(b.mouseCode(6), QString());
        QCOMPARE(b.mouseCode(5), QString("01 05 01 00"));
        QCOMPARE(b.lightingCode(1, 2), QString("08 01 02 00"));
        QCOMPARE(b.lightingCode(5, 0), QString());
        QCOMPARE(b.actionInfo("11 00 00 00").value("kind").toString(), QString("special"));
    }

    void keyColorsAreSetAndReadBack()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.colorsReady());
        QCOMPARE(b.keyColors().size(), kKeyCount);
        QCOMPARE(b.keyColors().value("13").toString(), QString("#000000"));
        QCOMPARE(board.writesOf(0x86, 0x00), 8);

        // Nine keys, one colour: two 06 00 frames (8 keys at most each), then the read-back shows.
        const QVariantList keys{0x0d, 0x0c, 0x0b, 0x0a, 0x09, 0x08, 0x07, 0x06, 0x05};
        QVERIFY(b.setKeyColors(keys, "#0080ff"));
        QTRY_COMPARE(b.keyColors().value("13").toString(), QString("#0080ff"));
        QCOMPARE(board.writesOf(0x06, 0x00), 2);
        QCOMPARE(b.keyColors().value("5").toString(), QString("#0080ff"));
        QCOMPARE(b.keyColors().value("1").toString(), QString("#000000"));
        {
            std::lock_guard lock(board.mutex);
            QVERIFY((board.keyboard.colors[0x0d] == std::array<std::uint8_t, 3>{0x00, 0x80, 0xff}));
        }
        QCOMPARE(board.writesOf(0x04, 0x01), 0);  // the effect is left alone

        // Bad input sends nothing.
        const int writes = int(board.written.size());
        QVERIFY(!b.setKeyColors({0x0d}, "blue"));
        QVERIFY(!b.setKeyColors({0x7f}, "#ffffff"));
        QVERIFY(!b.setKeyColors({}, "#ffffff"));
        QCOMPARE(int(board.written.size()), writes);
        QCOMPARE(b.customEffect(), 0x13);
    }

    void keyColorsAreUndoneAndRedone()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.colorsReady());
        auto f12 = [&] { return b.keyColors().value("13").toString(); };
        auto hex = [](int i) { return QString::asprintf("#%02x0000", i); };
        QVERIFY(!b.canUndoColors());

        // One change more than the history holds: undoing all the way leaves the first colour.
        const int depth = int(Snapshot::kColorUndoDepth);
        for (int i = 1; i <= depth + 1; ++i)
            QVERIFY(b.setKeyColors({0x0d}, hex(i)));
        QTRY_COMPARE(f12(), hex(depth + 1));
        QVERIFY(b.canUndoColors());
        QVERIFY(!b.canRedoColors());
        for (int i = 0; i < depth; ++i)
            b.undoColors();  // queued in a row, each one builds on the one before
        QTRY_VERIFY(!b.canUndoColors());
        QCOMPARE(f12(), hex(1));
        {
            std::lock_guard lock(board.mutex);
            QVERIFY((board.keyboard.colors[0x0d] == std::array<std::uint8_t, 3>{0x01, 0x00, 0x00}));
        }
        const int writes = board.writesOf(0x06, 0x00);
        b.undoColors();  // nothing left: nothing sent
        QTest::qWait(50);
        QCOMPARE(board.writesOf(0x06, 0x00), writes);

        // Redo walks forward again, in order.
        QVERIFY(b.canRedoColors());
        b.redoColors();
        QTRY_COMPARE(f12(), hex(2));
        b.redoColors();
        QTRY_COMPARE(f12(), hex(3));

        // A new change drops what was left to redo; Undo puts back what it replaced, on its keys only.
        QVERIFY(b.setKeyColors({0x0d, 0x0c}, "#00ff00"));
        QTRY_VERIFY(!b.canRedoColors());
        QCOMPARE(f12(), QString("#00ff00"));
        b.undoColors();
        QTRY_COMPARE(f12(), hex(3));
        QCOMPARE(b.keyColors().value("12").toString(), QString("#000000"));
    }

    void keyColorsAreSavedAndRestored()
    {
        FakeBoard board;
        QTemporaryDir dir;
        const QString file = dir.filePath("key-colors.ini");
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setColorBackupFile(file);
        QTRY_VERIFY(b.colorsReady());
        QVERIFY(!b.savedColorsDiffer());

        // The first full read makes the copy; the app's own writes follow it.
        QVERIFY(b.setKeyColors({0x0d, 0x0c}, "#0080ff"));
        QTRY_COMPARE(b.keyColors().value("13").toString(), QString("#0080ff"));
        QVERIFY(!b.savedColorsDiffer());
        QVERIFY(QSettings(file, QSettings::IniFormat).value("profile1/colors").toString().contains("0d:0080ff"));

        // The board loses its colours on its own: the read doesn't replace the copy.
        {
            std::lock_guard lock(board.mutex);
            for (auto &[key, rgb] : board.keyboard.colors)
                rgb = {0xff, 0xff, 0xff};
        }
        b.reload();
        QTRY_COMPARE(b.keyColors().value("13").toString(), QString("#ffffff"));
        QVERIFY(b.savedColorsDiffer());
        QVERIFY(QSettings(file, QSettings::IniFormat).value("profile1/colors").toString().contains("0d:0080ff"));

        // A new Backend (the app started again) finds the copy and sees the difference too.
        {
            Backend again(fakeSessions(board), dir.filePath("state.json"));
            again.setColorBackupFile(file);
            QTRY_VERIFY(again.colorsReady());
            QVERIFY(again.savedColorsDiffer());
        }

        // Restore writes the copy back, through the same path as a change: undoable.
        const int writes = board.writesOf(0x06, 0x00);
        b.restoreSavedColors();
        QTRY_VERIFY(!b.savedColorsDiffer());
        QCOMPARE(b.keyColors().value("13").toString(), QString("#0080ff"));
        QCOMPARE(b.keyColors().value("1").toString(), QString("#000000"));
        QVERIFY(board.writesOf(0x06, 0x00) > writes);
        {
            std::lock_guard lock(board.mutex);
            QVERIFY((board.keyboard.colors[0x0d] == std::array<std::uint8_t, 3>{0x00, 0x80, 0xff}));
            QVERIFY((board.keyboard.colors[0x01] == std::array<std::uint8_t, 3>{0x00, 0x00, 0x00}));
        }
        QVERIFY(b.canUndoColors());

        // Keep takes the board's colours as the copy instead.
        {
            std::lock_guard lock(board.mutex);
            board.keyboard.colors[0x01] = {0x12, 0x34, 0x56};
        }
        b.reload();
        QTRY_VERIFY(b.savedColorsDiffer());
        const int before = board.writesOf(0x06, 0x00);
        b.keepBoardColors();
        QVERIFY(!b.savedColorsDiffer());
        QVERIFY(QSettings(file, QSettings::IniFormat).value("profile1/colors").toString().contains("01:123456"));
        QTest::qWait(50);
        QCOMPARE(board.writesOf(0x06, 0x00), before);  // nothing sent
    }

    void travelIsChangedAndUndone()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.travelReady());
        QCOMPARE(b.travel().size(), kKeyCount);
        auto f12 = [&] { return b.travel().value(QString::number(0x0d)).toMap(); };
        QCOMPARE(f12().value("actuation").toDouble(), 0.6);
        QCOMPARE(board.writesOf(0x93, 0x00), 8);

        // One change on two keys: 13 00 once (one packet), then the read-back shows.
        QVERIFY(b.changeTravel({0x0d, 0x0c}, {{"actuation", 0.42}}));
        QTRY_COMPARE(f12().value("actuation").toDouble(), 0.42);
        QCOMPARE(board.writesOf(0x13, 0x00), 1);
        QVERIFY(b.canUndoTravel());
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.keyboard.travel[0x0c].actuation, std::uint16_t(84));
            QCOMPARE(board.keyboard.travel[0x01].actuation, std::uint16_t(120));
        }

        // Rapid Trigger on from 0 / 0 gets 0.005 / 0.005; a later sensitivity change keeps it on.
        QVERIFY(b.changeTravel({0x0d}, {{"rapidTrigger", true}}));
        QVERIFY(b.changeTravel({0x0d}, {{"press", 0.17}, {"release", 0.285}}));
        QTRY_COMPARE(f12().value("release").toDouble(), 0.285);
        QVERIFY(f12().value("rapidTrigger").toBool());
        QCOMPARE(f12().value("press").toDouble(), 0.17);

        // Undo puts back the values from before the last change only; Redo sends it again.
        b.undoTravel();
        QTRY_COMPARE(f12().value("release").toDouble(), 0.005);
        QVERIFY(f12().value("rapidTrigger").toBool());
        QVERIFY(b.canUndoTravel());
        QVERIFY(b.canRedoTravel());
        b.redoTravel();
        QTRY_COMPARE(f12().value("release").toDouble(), 0.285);
        QVERIFY(!b.canRedoTravel());

        // Dead zones: up to 7 keys per 16 00 frame.
        const int before = board.writesOf(0x16, 0x00);
        QVERIFY(b.changeTravel({0x01, 0x02, 0x03}, {{"deadZones", true}, {"deadTop", 0.185}}));
        QTRY_COMPARE(board.writesOf(0x16, 0x00), before + 1);
        QTRY_COMPARE(b.travel().value("2").toMap().value("deadTop").toDouble(), 0.185);

        // Bad input sends nothing.
        QVERIFY(!b.changeTravel({0x0d}, {{"actuation", 0.05}}));              // under 0.1 mm
        QVERIFY(!b.changeTravel({0x0d}, {{"actuation", 4.0}}));               // over 3.5 mm
        QVERIFY(!b.changeTravel({0x0d}, {{"press", 3.6}}));                   // over 3.5 mm
        QVERIFY(!b.changeTravel({0x0d}, {{"actuation", 1.0}, {"press", 0.1}}));  // two parts
        QVERIFY(!b.changeTravel({0x7f}, {{"actuation", 1.0}}));               // no such key
        QVERIFY(!b.changeTravel({}, {{"actuation", 1.0}}));
        QVERIFY(!b.changeTravel({0x0d}, {{"colour", 1.0}}));
    }

    void travelUndoHistory()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.travelReady());
        QVERIFY(!b.canUndoTravel());
        QVERIFY(!b.canRedoTravel());
        auto act = [&](int key) { return b.travel().value(QString::number(key)).toMap().value("actuation").toDouble(); };
        auto mm = [](int i) { return (1000 + 100 * i) / 1000.0; };  // as the page rounds them

        // One more change than the history holds: undoing all the way back stops at the oldest
        // change's value, not at the value from before it.
        const int depth = int(Snapshot::kTravelUndoDepth);
        for (int i = 0; i <= depth; ++i)
            QVERIFY(b.changeTravel({0x0d}, {{"actuation", mm(i)}}));
        QTRY_COMPARE(act(0x0d), mm(depth));
        for (int i = 0; i < depth; ++i)
            b.undoTravel();  // queued in a row, each one builds on the one before
        QTRY_VERIFY(!b.canUndoTravel());
        QCOMPARE(act(0x0d), mm(0));
        const int writes = board.writesOf(0x13, 0x00);
        b.undoTravel();
        QTest::qWait(50);
        QCOMPARE(board.writesOf(0x13, 0x00), writes);

        // Redo walks forward again, in order, up to the last change.
        QVERIFY(b.canRedoTravel());
        b.redoTravel();
        QTRY_COMPARE(act(0x0d), mm(1));
        for (int i = 1; i < depth; ++i)
            b.redoTravel();
        QTRY_VERIFY(!b.canRedoTravel());
        QCOMPARE(act(0x0d), mm(depth));

        // Each step puts back only the part it changed, on its own keys.
        QVERIFY(b.changeTravel({0x0d, 0x0c}, {{"rapidTrigger", true}}));
        QTRY_VERIFY(b.travel().value("12").toMap().value("rapidTrigger").toBool());
        b.undoTravel();
        QTRY_VERIFY(!b.travel().value("12").toMap().value("rapidTrigger").toBool());
        QCOMPARE(act(0x0d), mm(depth));

        // A new change after an undo drops what was left to redo.
        QVERIFY(b.canRedoTravel());
        QVERIFY(b.changeTravel({0x0c}, {{"actuation", 2.0}}));
        QTRY_COMPARE(act(0x0c), 2.0);
        QVERIFY(!b.canRedoTravel());

        // A profile switch empties both lists.
        b.undoTravel();
        QTRY_VERIFY(b.canRedoTravel());
        b.setProfile(2);
        QTRY_VERIFY(!b.canUndoTravel());
        QTRY_VERIFY(!b.canRedoTravel());
    }

    void advancedKeysPast28AreAllShown()
    {
        // The board's list answer holds 28 IDs; the rest come from per-key reads.
        FakeBoard board;
        for (std::size_t i = 0; i < 40; ++i) {
            AdvancedKey a = makeAdvanced(AdvancedType::Release, keyReadOrder()[i]);
            a.action = Action{0x00, 0x00, 0x00, 0x04};
            board.keyboard.advanced[a.key] = {0x06, encodeAdvanced(a)};
        }
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.advancedReady());
        QCOMPARE(b.advancedKeys().size(), 40);
    }

    void advancedKeysAreSavedAndRemoved()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.advancedReady());
        QVERIFY(b.advancedKeys().isEmpty());
        QCOMPARE(b.advancedLimits().value("maxHoldMs").toInt(), 1000);

        // Mod-Tap on P: hold R, tap T, 322 ms, as in akko-capture2.txt.
        const QVariantMap mt{{"type", "modTap"}, {"key", 0x26}, {"action", "00 00 00 15"},
                             {"tap", "00 00 00 17"}, {"holdMs", 322}};
        QVERIFY(b.advancedValid(mt));
        QVERIFY(b.saveAdvanced({mt}));
        QTRY_COMPARE(b.advancedKeys().size(), 1);
        QCOMPARE(b.advancedKeys()[0].toMap(), mt);
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.keyboard.advanced.at(0x26).first, std::uint8_t(0x02));
        }

        // DKS on Space: depths in mm, rows by stage; an unused row is empty.
        // Patterns: 8 = held from the 2nd to the 3rd point, 4 = once at the 4th, 11+ = several.
        const QVariantList patterns = b.advancedLimits().value("dksPatterns").toList();
        QCOMPARE(patterns.size(), 34);
        int twoTaps = -1;  // once at the 1st point, then once at the 3rd
        for (int i = 0; i < patterns.size(); ++i) {
            const auto p = patterns[i].toList();
            if (p.size() == 2 && p[0].toMap().value("from") == 0 && p[0].toMap().value("to") == 0
                && p[1].toMap().value("from") == 2 && p[1].toMap().value("to") == 2)
                twoTaps = i;
        }
        QVERIFY(twoTaps > 10);
        const QVariantList rows{QVariantMap{{"action", "00 00 00 05"}, {"pattern", 8}},
                                QVariantMap{{"action", "00 00 00 06"}, {"pattern", 4}},
                                QVariantMap{{"action", "00 00 00 07"}, {"pattern", twoTaps}},
                                QVariantMap{{"action", ""}, {"pattern", 0}}};
        const QVariantMap dks{{"type", "dks"}, {"key", 0x46}, {"depths", QVariantList{1.0, 3.0, 3.0, 1.0}}, {"rows", rows}};
        QVERIFY(b.saveAdvanced({dks}));
        QTRY_COMPARE(b.advancedKeys().size(), 2);
        QVariantMap read;
        for (const auto &v : b.advancedKeys())
            if (v.toMap().value("key").toInt() == 0x46)
                read = v.toMap();
        QCOMPARE(read.value("depths").toList().at(1).toDouble(), 3.0);
        const auto row0 = read.value("rows").toList().at(0).toMap();
        QCOMPARE(row0.value("pattern").toInt(), 8);
        QCOMPARE(row0.value("stages").toString(), QString("00 0e 00 00"));
        const auto row2 = read.value("rows").toList().at(2).toMap();
        QCOMPARE(row2.value("pattern").toInt(), twoTaps);
        QCOMPARE(row2.value("stages").toString(), QString("0a 00 0a 00"));
        QCOMPARE(read.value("rows").toList().at(3).toMap().value("action").toString(), QString());

        // SOCD A + D, then Release on D: the pair goes, D gets the new key.
        QVERIFY(b.saveAdvanced({QVariantMap{{"type", "socd"}, {"key", 0x2b}, {"key2", 0x2d}, {"mode", "lastInput"}}}));
        QTRY_COMPARE(b.advancedKeys().size(), 3);
        QVERIFY(b.saveAdvanced({QVariantMap{{"type", "release"}, {"key", 0x2d}, {"action", "00 00 00 22"}}}));
        QTRY_VERIFY([&] {
            for (const auto &v : b.advancedKeys())
                if (v.toMap().value("type") == "release")
                    return true;
            return false;
        }());
        QCOMPARE(b.advancedKeys().size(), 3);

        // Removing clears the key on the board.
        QVERIFY(b.removeAdvanced({0x26}));
        QTRY_COMPARE(b.advancedKeys().size(), 2);
        {
            std::lock_guard lock(board.mutex);
            QVERIFY(!board.keyboard.advanced.contains(0x26));
        }

        // Bad records send nothing.
        const int writes = board.writesOf(0x12, 0x00);
        QVERIFY(!b.saveAdvanced({QVariantMap{{"type", "modTap"}, {"key", 0x26}, {"action", "00 00 00 15"}, {"tap", ""}, {"holdMs", 322}}}));
        QVERIFY(!b.saveAdvanced({QVariantMap{{"type", "toggle"}, {"key", 0x31}, {"action", "00 00 00 0e"}, {"holdMs", 5000}}}));
        QVERIFY(!b.saveAdvanced({QVariantMap{{"type", "socd"}, {"key", 0x2b}, {"key2", 0x2b}, {"mode", "neutral"}}}));
        QVERIFY(!b.saveAdvanced({QVariantMap{{"type", "teleport"}, {"key", 0x26}}}));
        QVERIFY(!b.saveAdvanced({QVariantMap{{"type", "release"}, {"key", 0x7f}, {"action", "00 00 00 22"}}}));
        QVERIFY(!b.removeAdvanced({0x7f}));
        QVERIFY(!b.saveAdvanced({}));
        QVERIFY(!b.saveAdvanced({mt, mt}));  // two records on one key
        QVERIFY(!b.removeAdvanced({}));
        QTest::qWait(50);
        QCOMPARE(board.writesOf(0x12, 0x00), writes);

        // The same Mod-Tap on three keys in one save, then two of them removed in one go.
        QVariantList three;
        for (int key : {0x26, 0x31, 0x38}) {
            QVariantMap r = mt;
            r["key"] = key;
            three.append(r);
        }
        QVERIFY(b.saveAdvanced(three));
        QTRY_COMPARE(b.advancedKeys().size(), 5);
        QVERIFY(b.removeAdvanced({0x26, 0x31}));
        QTRY_COMPARE(b.advancedKeys().size(), 3);
    }

    void advancedChangesAreUndone()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.advancedReady());
        QVERIFY(!b.canUndoAdvanced());

        // A save on an empty key: Undo clears it again.
        const QVariantMap mt{{"type", "modTap"}, {"key", 0x26}, {"action", "00 00 00 15"},
                             {"tap", "00 00 00 17"}, {"holdMs", 322}};
        QVERIFY(b.saveAdvanced({mt}));
        QTRY_COMPARE(b.advancedKeys().size(), 1);
        QVERIFY(b.canUndoAdvanced());
        b.undoAdvanced();
        QTRY_VERIFY(b.advancedKeys().isEmpty());
        QVERIFY(!b.canUndoAdvanced());
        {
            std::lock_guard lock(board.mutex);
            QVERIFY(!board.keyboard.advanced.contains(0x26));
        }

        // Release on D replaces the SOCD pair A + D: Undo clears D, then saves the pair back.
        const QVariantMap socd{{"type", "socd"}, {"key", 0x2b}, {"key2", 0x2d}, {"mode", "lastInput"}};
        QVERIFY(b.saveAdvanced({socd}));
        QTRY_COMPARE(b.advancedKeys().size(), 1);
        QVERIFY(b.saveAdvanced({QVariantMap{{"type", "release"}, {"key", 0x2d}, {"action", "00 00 00 22"}}}));
        QTRY_COMPARE(b.advancedKeys().value(0).toMap().value("type").toString(), QString("release"));
        const int writes = board.writesOf(0x12, 0x00);
        b.undoAdvanced();
        QTRY_COMPARE(b.advancedKeys().value(0).toMap().value("type").toString(), QString("socd"));
        QCOMPARE(b.advancedKeys().size(), 1);
        QCOMPARE(b.advancedKeys()[0].toMap(), socd);
        QCOMPARE(board.writesOf(0x12, 0x00), writes + 2);  // type 00 on D, then the pair

        // Redo saves the Release back, clearing the pair first; Undo then brings the pair again.
        QVERIFY(b.canRedoAdvanced());
        b.redoAdvanced();
        QTRY_COMPARE(b.advancedKeys().value(0).toMap().value("type").toString(), QString("release"));
        QCOMPARE(b.advancedKeys().size(), 1);
        QVERIFY(!b.canRedoAdvanced());
        b.undoAdvanced();
        QTRY_COMPARE(b.advancedKeys().value(0).toMap(), socd);
        QCOMPARE(b.advancedKeys().size(), 1);

        // Remove is undone by saving the old record back.
        QVERIFY(b.removeAdvanced({0x2d}));
        QTRY_VERIFY(b.advancedKeys().isEmpty());
        b.undoAdvanced();
        QTRY_COMPARE(b.advancedKeys().size(), 1);
        QCOMPARE(b.advancedKeys()[0].toMap(), socd);

        // Undo again walks further back: the pair's own save goes, and the history is empty.
        QVERIFY(b.canUndoAdvanced());
        b.undoAdvanced();
        QTRY_VERIFY(b.advancedKeys().isEmpty());
        QTRY_VERIFY(!b.canUndoAdvanced());
        const int after = board.writesOf(0x12, 0x00);
        b.undoAdvanced();
        QTest::qWait(50);
        QCOMPARE(board.writesOf(0x12, 0x00), after);

        // The same key changed one more time than the history holds: undoing all the way back
        // leaves the oldest change, the first hold time.
        auto toggle = [](int holdMs) {
            return QVariantMap{{"type", "toggle"}, {"key", 0x31}, {"action", "00 00 00 0e"}, {"holdMs", holdMs}};
        };
        const int depth = int(Snapshot::kAdvancedUndoDepth);
        for (int i = 0; i <= depth; ++i)
            QVERIFY(b.saveAdvanced({toggle(100 + 10 * i)}));
        QTRY_COMPARE(b.advancedKeys().value(0).toMap(), toggle(100 + 10 * depth));
        for (int i = 0; i < depth; ++i)
            b.undoAdvanced();  // queued in a row, each one builds on the one before
        QTRY_VERIFY(!b.canUndoAdvanced());
        QCOMPARE(b.advancedKeys().size(), 1);
        QCOMPARE(b.advancedKeys()[0].toMap(), toggle(100));

        // Redo walks forward again, in order, up to the last change.
        QVERIFY(b.canRedoAdvanced());
        b.redoAdvanced();
        QTRY_COMPARE(b.advancedKeys().value(0).toMap(), toggle(110));
        for (int i = 1; i < depth; ++i)
            b.redoAdvanced();
        QTRY_VERIFY(!b.canRedoAdvanced());
        QCOMPARE(b.advancedKeys().size(), 1);
        QCOMPARE(b.advancedKeys()[0].toMap(), toggle(100 + 10 * depth));
        QVERIFY(b.canUndoAdvanced());

        // A new save after an undo drops what was left to redo.
        b.undoAdvanced();
        QTRY_COMPARE(b.advancedKeys().value(0).toMap(), toggle(100 + 10 * (depth - 1)));
        QVERIFY(b.canRedoAdvanced());
        QVERIFY(b.saveAdvanced({toggle(700)}));
        QTRY_COMPARE(b.advancedKeys().value(0).toMap(), toggle(700));
        QVERIFY(!b.canRedoAdvanced());
        const int saved = board.writesOf(0x12, 0x00);
        b.redoAdvanced();
        QTest::qWait(50);
        QCOMPARE(board.writesOf(0x12, 0x00), saved);
        QCOMPARE(b.advancedKeys()[0].toMap(), toggle(700));
    }

    void macrosAreSavedAndDeleted()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.macrosReady());
        QCOMPARE(b.macros().size(), 0);
        QCOMPARE(b.macroStorage().value("used").toInt(), 0);
        QCOMPARE(b.macroStorage().value("max").toInt(), 4096);

        auto step = [](bool press, int usage, int delay) {
            return QVariantMap{{"press", press}, {"usage", usage}, {"delay", delay}};
        };
        auto record = [&](const QString &name, int usage) {
            return QVariantMap{{"name", name},
                               {"steps", QVariantList{step(true, 0xe1, 50), step(true, usage, 30),
                                                      step(false, usage, 20), step(false, 0xe1, 50)}}};
        };

        // Added one after the other; the board keeps 1 ms on the last step.
        QVERIFY(b.macroValid(record("ab", 0x04)));
        QVERIFY(b.saveMacro(-1, record("ab", 0x04)));
        QTRY_COMPARE(b.macros().size(), 1);
        QTRY_VERIFY(!b.macroBusy());
        QVERIFY(b.saveMacro(-1, record("cd", 0x05)));
        QTRY_VERIFY(!b.macroBusy());
        QVERIFY(b.saveMacro(-1, record("ef", 0x06)));
        QTRY_COMPARE(b.macros().size(), 3);
        const auto first = b.macros()[0].toMap();
        QCOMPARE(first.value("name").toString(), QString("ab"));
        const auto steps = first.value("steps").toList();
        QCOMPARE(steps.size(), 4);
        QCOMPARE(steps[0].toMap().value("usage").toInt(), 0xe1);
        QCOMPARE(steps[1].toMap().value("delay").toInt(), 30);
        QCOMPARE(steps[2].toMap().value("press").toBool(), false);
        QCOMPARE(steps[3].toMap().value("delay").toInt(), 1);
        Macro ab{"ab", {{true, 50, 0xe1}, {true, 30, 0x04}, {false, 20, 0x04}, {false, 1, 0xe1}}};
        QCOMPARE(first.value("size").toInt(), int(macroSize(ab)));
        std::vector<Macro> onBoard;
        {
            std::lock_guard lock(board.mutex);
            onBoard = parseMacroBlob(board.keyboard.macros);
        }
        QCOMPARE(onBoard.size(), std::size_t(3));
        QVERIFY(onBoard[0] == ab);
        QCOMPARE(b.macroStorage().value("used").toInt(), int(macroStorageUsed(onBoard)));

        // Bound to keys: the code says which macro and how it loops.
        const QString runEf = b.macroCode(2, "times", 3), holdCd = b.macroCode(1, "whileHeld");
        QCOMPARE(runEf, QString("03 01 03 02"));
        QCOMPARE(holdCd, QString("03 04 00 01"));
        const auto info = b.actionInfo(runEf);
        QCOMPARE(info.value("kind").toString(), QString("macro"));
        QCOMPARE(info.value("value").toInt(), 2);
        QCOMPARE(info.value("loop").toString(), QString("times"));
        QCOMPARE(info.value("count").toInt(), 3);
        QVERIFY(b.setKeyAction(0, 0x62, runEf));
        QVERIFY(b.setKeyAction(1, 0x63, holdCd));
        auto keyCode = [&](int layer, int key) {
            return b.keymap()[layer].toMap().value(QString::number(key)).toMap().value("code").toString();
        };
        QTRY_COMPARE(keyCode(1, 0x63), holdCd);

        // Deleting "cd" unbinds its key and moves the key on "ef" down to its new index.
        QVERIFY(b.deleteMacro(1));
        QTRY_COMPARE(b.macros().size(), 2);
        QCOMPARE(b.macros()[1].toMap().value("name").toString(), QString("ef"));
        QTRY_COMPARE(keyCode(0, 0x62), QString("03 01 03 01"));
        QCOMPARE(keyCode(1, 0x63), b.unboundCode());

        // Editing replaces in place.
        QVERIFY(b.saveMacro(0, record("gh", 0x07)));
        QTRY_COMPARE(b.macros()[0].toMap().value("name").toString(), QString("gh"));
        QCOMPARE(b.macros().size(), 2);

        // A macro with a name and no steps is saved as just its name.
        const QVariantMap emptyRecord{{"name", "kl"}, {"steps", QVariantList{}}};
        QVERIFY(b.macroValid(emptyRecord));
        QVERIFY(b.saveMacro(-1, emptyRecord));
        QTRY_COMPARE(b.macros().size(), 3);
        QCOMPARE(b.macros()[2].toMap().value("name").toString(), QString("kl"));
        QCOMPARE(b.macros()[2].toMap().value("steps").toList().size(), 0);
        QVERIFY(b.deleteMacro(2));
        QTRY_COMPARE(b.macros().size(), 2);

        // Refused, nothing sent: bad records, a missing index, more than the storage.
        const int writes = board.writesOf(0x05, 0x00);
        QVERIFY(!b.macroValid(record("a", 0x04)));
        QVERIFY(!b.saveMacro(-1, record("a", 0x04)));
        QVERIFY(!b.saveMacro(-1, QVariantMap{{"name", "ok"}, {"steps", QVariantList{step(true, 0, 50)}}}));
        QVERIFY(!b.saveMacro(-1, QVariantMap{{"name", "ok"}, {"steps", QVariantList{step(true, 0x100, 50)}}}));
        QVERIFY(!b.saveMacro(2, record("ij", 0x04)));
        QVERIFY(!b.saveMacro(-2, record("ij", 0x04)));
        QVariantList many;
        for (int i = 0; i < 2000; ++i)
            many.append(step(i % 2 == 0, 0x04, 50));
        QVERIFY(!b.saveMacro(-1, QVariantMap{{"name", "big"}, {"steps", many}}));
        QVERIFY(!b.deleteMacro(2));
        QVERIFY(!b.deleteMacro(-1));
        QTest::qWait(50);
        QCOMPARE(board.writesOf(0x05, 0x00), writes);

        // Bad binding input gives no code.
        QCOMPARE(b.macroCode(256, "times", 1), QString());
        QCOMPARE(b.macroCode(0, "times", 0), QString());
        QCOMPARE(b.macroCode(0, "times", 256), QString());
        QCOMPARE(b.macroCode(0, "forever"), QString());
        QCOMPARE(b.macroCode(0, "untilKeyPressed"), QString("03 02 00 00"));

        // Macros are per profile: a switch reads them again.
        const int reads = board.writesOf(0x85, 0x00);
        b.setProfile(2);
        QTRY_VERIFY(board.writesOf(0x85, 0x00) > reads);
    }

    // Save pressed again before the first save is read back saves once: the backend refuses a
    // second macro write while one is on its way, and the page's Save and Delete are disabled.
    void macroWritesGoOneAtATime()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.macrosReady());
        QSignalSpy busy(&b, &Backend::macroBusyChanged);
        {
            std::lock_guard lock(board.mutex);
            board.gated = true;  // the next batch waits
        }
        const QVariantMap ab{{"name", "ab"}, {"steps", QVariantList{}}};
        QVERIFY(b.saveMacro(-1, ab));
        QVERIFY(b.macroBusy());
        QVERIFY(!b.saveMacro(-1, ab));
        QVERIFY(!b.deleteMacro(0));
        board.release();
        QTRY_VERIFY(!b.macroBusy());
        QCOMPARE(b.macros().size(), 1);  // shown by the time Save comes back
        QCOMPARE(busy.count(), 2);
        QTest::qWait(50);
        QCOMPARE(b.macros().size(), 1);

        // A failed batch frees it too.
        {
            std::lock_guard lock(board.mutex);
            board.failWith = "keyboard not found (is it plugged in?)";
        }
        QVERIFY(b.deleteMacro(0));
        QTRY_VERIFY(!b.macroBusy());
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();
        }
        QTRY_VERIFY(b.connected());
        QTRY_VERIFY(!b.macroBusy());
        QVERIFY(b.deleteMacro(0));
        QTRY_COMPARE(b.macros().size(), 0);
    }

    // A board that keeps no macro names (the v1) is told where the app's state folder keeps them,
    // and a macro it holds without a name doesn't stop another one being saved.
    void unnamedMacrosDontBlockSaving()
    {
        FakeBoard board;
        board.dropsMacroNames = true;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setOfflineDir(dir.filePath("offline"));
        QTRY_VERIFY(b.macrosReady());
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(QString::fromStdString(board.macroNamesFile),
                     dir.filePath("offline") + "/" + b.modelId() + "-macro-names.txt");
        }
        const QVariantMap first{{"name", "ab"}, {"steps", QVariantList{}}};
        QVERIFY(b.saveMacro(-1, first));
        QTRY_COMPARE(b.macros().size(), 1);
        QCOMPARE(b.macros()[0].toMap().value("name").toString(), QString());
        QTRY_VERIFY(!b.macroBusy());
        QVERIFY(b.saveMacro(-1, QVariantMap{{"name", "cd"}, {"steps", QVariantList{}}}));
        QTRY_COMPARE(b.macros().size(), 2);
        QTRY_VERIFY(!b.macroBusy());
        QVERIFY(b.saveMacro(0, QVariantMap{{"name", "ef"}, {"steps", QVariantList{}}}));
        QVERIFY(!b.saveMacro(0, QVariantMap{{"name", "e"}, {"steps", QVariantList{}}}));  // the one sent is checked
    }

    // The colour picker's arithmetic: hue/saturation/value ↔ "#rrggbb", every 8-bit colour
    // coming back as itself, and a grey or black keeping the hue (and black the saturation)
    // the picker had.
    void colorPaletteConvertsHsv()
    {
        QCOMPARE(ColorPalette::hsvToHex(0, 1, 1), QString("#ff0000"));
        QCOMPARE(ColorPalette::hsvToHex(1.0 / 3, 1, 1), QString("#00ff00"));
        QCOMPARE(ColorPalette::hsvToHex(2.0 / 3, 1, 1), QString("#0000ff"));
        QCOMPARE(ColorPalette::hsvToHex(1, 1, 1), QString("#ff0000"));  // all the way round
        QCOMPARE(ColorPalette::hsvToHex(0.5, 0, 1), QString("#ffffff"));
        QCOMPARE(ColorPalette::hsvToHex(0.5, 1, 0), QString("#000000"));
        QCOMPARE(ColorPalette::hsvToHex(-1, 2, 7), QString("#ff0000"));  // clamped

        const auto hsv = [](const QString &c, double h = 0, double s = 0) {
            const QVariantList l = ColorPalette::hexToHsv(c, h, s);
            return l.size() == 3 ? std::array<double, 3>{l[0].toDouble(), l[1].toDouble(), l[2].toDouble()}
                                 : std::array<double, 3>{-1, -1, -1};
        };
        const auto near = [](std::array<double, 3> a, std::array<double, 3> b) {
            for (int i = 0; i < 3; ++i)
                if (std::abs(a[i] - b[i]) > 0.002)
                    return false;
            return true;
        };
        QVERIFY(near(hsv("#ff0000"), {0, 1, 1}));
        QVERIFY(near(hsv("#0000FF"), {2.0 / 3, 1, 1}));
        QVERIFY(near(hsv("0f0"), {1.0 / 3, 1, 1}));
        QVERIFY(near(hsv("#808080", 0.4, 0.9), {0.4, 0, 128 / 255.0}));  // grey: hue kept
        QVERIFY(near(hsv("#000000", 0.4, 0.9), {0.4, 0.9, 0}));        // black: hue and saturation kept
        QVERIFY(ColorPalette::hexToHsv("#12345").isEmpty());
        QVERIFY(ColorPalette::hexToHsv("red").isEmpty());

        QStringList wrong;
        for (int r = 0; r < 256; r += 5)
            for (int g = 0; g < 256; g += 3)
                for (int b = 0; b < 256; b += 7) {
                    const QString c = QColor(r, g, b).name();
                    const auto v = hsv(c, 0.5, 0.5);
                    if (ColorPalette::hsvToHex(v[0], v[1], v[2]) != c)
                        wrong << c;
                }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.mid(0, 10).join(" ")));

        QCOMPARE(ColorPalette::normalized(" #ABCDEF "), QString("#abcdef"));
        QCOMPARE(ColorPalette::normalized("abc"), QString("#aabbcc"));
        QCOMPARE(ColorPalette::normalized("#ab"), QString());
    }

    // Legends on LED colours read (WCAG ≥ 4.5:1) on both a dark and a light Omarchy theme
    // (tokyo-night, flexoki-light), dark LEDs included: on a cap filled with the colour as Lighting
    // draws it (mixed into the cap by brightness), and lit in the colour on a cap, keeping its hue.
    void ledLegendsRead()
    {
        const QStringList leds{"#00008b", "#0000ff", "#1e1eb4", "#4b0082", "#800080", "#8000ff",
                               "#8b0000", "#ff0000", "#008000", "#ff00ff", "#ffffff", "#ffff00"};
        const QList<QByteArray> themes{
            "mode = \"dark\"\nbackground = \"#1a1b26\"\nforeground = \"#a9b1d6\"\n",
            "mode = \"light\"\nbackground = \"#FFFCF0\"\nforeground = \"#100F0F\"\n"};
        const auto tint = [](const QColor &base, const QColor &over, double a) {
            return QColor::fromRgbF(float(base.redF() * (1 - a) + over.redF() * a),
                                    float(base.greenF() * (1 - a) + over.greenF() * a),
                                    float(base.blueF() * (1 - a) + over.blueF() * a));
        };
        for (const QByteArray &toml : themes) {
            QTemporaryDir dir;
            QVERIFY(QDir().mkpath(dir.filePath("theme")));
            QFile colors(dir.filePath("theme/colors.toml"));
            QVERIFY(colors.open(QIODevice::WriteOnly));
            colors.write(toml);
            colors.close();
            Theme theme(dir.path(), nullptr, "/nonexistent-hyprctl");
            // The face a lit legend sits on (KeyboardView: the theme's cap, dark on a light theme).
            QList<QColor> faces{theme.capTop()};
            if (!theme.dark())
                faces = {tint(theme.foreground(), theme.background(), .16), tint(theme.foreground(), theme.background(), .24)};
            for (const QString &hex : leds) {
                const QColor led(hex);
                for (double level : {1.0, 0.75, 0.5, 0.25, 0.1}) {
                    const QColor fill = tint(theme.capTop(), led, level);
                    const double c = ColorPalette::contrast(ColorPalette::inkOn(fill), fill);
                    QVERIFY2(c >= ColorPalette::kLegible, qPrintable(QString("%1 at %2 on %3: %4").arg(hex).arg(level).arg(fill.name()).arg(c)));
                }
                for (const QColor &face : faces) {
                    const QColor lit = ColorPalette::legibleOn(led, face);
                    const double c = ColorPalette::contrast(lit, face);
                    QVERIFY2(c >= ColorPalette::kLegible - 0.01, qPrintable(QString("%1 lit on %2: %3").arg(hex, face.name()).arg(c)));
                    if (ColorPalette::contrast(led, face) >= ColorPalette::kLegible)
                        QCOMPARE(lit, led);  // a colour that reads is shown as it is
                    else if (led.hsvSaturationF() > 0)  // the same hue (OKLCH), within a few degrees
                        QVERIFY2(std::abs(std::remainder(ColorPalette::oklchHue(lit) - ColorPalette::oklchHue(led), 360.0)) < 3,
                                 qPrintable(QString("%1 lit on %2: %3").arg(hex, face.name(), lit.name())));
                }
            }
        }
        QCOMPARE(ColorPalette::contrast(Qt::black, Qt::white), 21.0);
        QCOMPARE(ColorPalette::contrast(Qt::red, Qt::red), 1.0);
    }

    // Saved colours: two rows of ten slots, kept in the settings file across runs; anything
    // in that file that isn't a colour reads as an empty slot.
    void colorPaletteKeepsSavedColors()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath("settings.ini");
        {
            ColorPalette p(file);
            QCOMPARE(p.saved().size(), ColorPalette::kSlotCount);
            const QStringList empty = p.saved();
            QVERIFY(std::all_of(empty.begin(), empty.end(), [](const QString &c) { return c.isEmpty(); }));
            QSignalSpy changed(&p, &ColorPalette::savedChanged);
            QVERIFY(p.save(0, "#FF6A00"));
            QVERIFY(p.save(19, "00a0ff"));
            QVERIFY(p.save(5, "#123456"));
            QVERIFY(p.save(5, "#654321"));  // replaced
            p.remove(19);
            QVERIFY(!p.save(20, "#ffffff"));
            QVERIFY(!p.save(-1, "#ffffff"));
            QVERIFY(!p.save(1, "not a colour"));
            p.remove(7);  // already empty: nothing to do
            QCOMPARE(changed.count(), 5);
        }
        {
            ColorPalette p(file);
            QCOMPARE(p.saved()[0], QString("#ff6a00"));
            QCOMPARE(p.saved()[5], QString("#654321"));
            QCOMPARE(p.saved()[19], QString());
        }
        {
            QSettings s(file, QSettings::IniFormat);
            s.setValue("colors/saved", QStringList{"#00ff00", "junk"});
        }
        ColorPalette p(file);
        QCOMPARE(p.saved().size(), ColorPalette::kSlotCount);
        QCOMPARE(p.saved()[0], QString("#00ff00"));
        QCOMPARE(p.saved()[1], QString());
    }

    void scanCodesGiveHidUsages()
    {
        Backend b([](const std::string &) -> std::unique_ptr<Session> { throw Error("keyboard not found"); });
        auto usage = [&](int evdev) { return b.usageForScanCode(evdev + 8); };
        QCOMPARE(usage(30), 0x04);   // A
        QCOMPARE(usage(16), 0x14);   // Q
        QCOMPARE(usage(50), 0x10);   // M
        QCOMPARE(usage(2), 0x1e);    // 1
        QCOMPARE(usage(11), 0x27);   // 0
        QCOMPARE(usage(1), 0x29);    // Esc
        QCOMPARE(usage(57), 0x2c);   // Space
        QCOMPARE(usage(88), 0x45);   // F12
        QCOMPARE(usage(86), 0x64);   // ISO key
        QCOMPARE(usage(111), 0x4c);  // Delete
        QCOMPARE(usage(103), 0x52);  // Up
        QCOMPARE(usage(194), 0x73);  // F24
        // Modifiers: e0 LCtrl, e1 LShift, e2 LAlt, e3 LGui, e4 RCtrl, e5 RShift, e6 RAlt, e7 RGui.
        const int mods[] = {29, 42, 56, 125, 97, 54, 100, 126};
        for (int i = 0; i < 8; ++i)
            QCOMPARE(usage(mods[i]), 0xe0 + i);
        QCOMPARE(usage(0), 0);
        QCOMPARE(usage(84), 0);  // no key
        QCOMPARE(b.usageForScanCode(0), 0);
        QCOMPARE(b.usageForScanCode(100000), 0);
    }

    // ---- Mural visualiser --------------------------------------------------
    void muralStreamsBetweenActions()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        const int sessionsBefore = board.sessions;

        // Esc red and Right blue, every other LED dark: decoded from the 08 04 frames sent.
        b.setMural([](std::vector<KeyColor> &colors) {
            colors = {{0x01, {255, 0, 0}}, {0x4d, {0, 0, 255}}};
            return false;  // never changes: the first frame of each session must still carry them
        });
        QTRY_VERIFY(!lastMuralFrame(board).empty());
        auto frame = lastMuralFrame(board);
        QCOMPARE(frame.size(), kMuralLeds);
        for (const auto &[led, colour] : frame)
            QCOMPARE(colour, led == *muralLed(0x01) ? std::uint16_t(0xf800) : led == *muralLed(0x4d) ? std::uint16_t(0x001f) : std::uint16_t(0));

        // An action gets in mid-stream, and is read back as usual.
        b.setBrightness(2);
        QTRY_COMPARE(b.brightness(), 2);
        // Sessions come and go (the lock is let go between slices), still showing the colours.
        QTRY_VERIFY_WITH_TIMEOUT(board.sessions >= sessionsBefore + 4, 5000);
        frame = lastMuralFrame(board);
        QCOMPARE(frame[*muralLed(0x01)], std::uint16_t(0xf800));

        // Off: no more frames.
        b.setMural({});
        QTest::qWait(200);
        std::size_t sent;
        {
            std::lock_guard lock(board.mutex);
            sent = board.keyboard.mural.size();
        }
        QTest::qWait(400);
        std::lock_guard lock(board.mutex);
        QCOMPARE(board.keyboard.mural.size(), sent);
        for (const auto &w : board.keyboard.mural)
            QVERIFY(w[1] == 0x08 && w[2] == 0x04);
    }

    void muralControllerFollowsTheSound()
    {
        FakeBoard board;
        FakeAudio audio;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        {
            MuralController m(b, dir.filePath("settings.ini"), audio.factory());
            QVERIFY(!m.on());
            QCOMPARE(audio.open, 0);
            QVERIFY(m.colors().isEmpty());

            m.setOn(true);
            QCOMPARE(audio.open, 1);
            audio.status(true);
            QTRY_VERIFY(m.hearing());
            QTRY_COMPARE(m.colors().size(), qsizetype(layout().size()));
            // Silence: the background, white at 10 / 20 by default.
            QVERIFY(m.background());
            QCOMPARE(m.backgroundColor(), QString("#ffffff"));
            QCOMPARE(m.backgroundBrightness(), 10);
            QCOMPARE(m.colors().value("67").toString(), QString("#808080"));  // LCtrl
            m.setBackgroundColor("#0000ff");
            m.setBackgroundBrightness(20);
            QCOMPARE(m.colors().value("67").toString(), QString("#0000ff"));
            QTRY_COMPARE(lastMuralFrame(board)[*muralLed(0x43)], rgb565(0, 0, 0xff));
            m.setBackgroundBrightness(99);
            QCOMPARE(m.backgroundBrightness(), 20);
            m.setBackgroundColor("not a colour");
            QCOMPARE(m.backgroundColor(), QString("#0000ff"));
            m.setBackground(false);
            QCOMPARE(m.colors().value("67").toString(), QString("#000000"));

            // A low note: the bottom-left key lights, on the page and on the board.
            audio.play(sineWave(100, 0.3));
            QTRY_VERIFY(m.colors().value("67").toString() != "#000000");
            QTRY_VERIFY(lastMuralFrame(board)[*muralLed(0x43)] != 0);

            // One colour: lit keys are red only.
            m.setRainbow(false);
            m.setColor("#ff0000");
            audio.play(sineWave(100, 0.1));
            QTRY_COMPARE(m.colors().value("67").toString(), QString("#ff0000"));

            // The colours carry the board's brightness (frames are shown as sent): half at
            // 10 / 20, dark with the lights off.
            b.setBrightness(10);
            QTRY_COMPARE(b.brightness(), 10);
            audio.play(sineWave(100, 0.1));
            QTRY_COMPARE(m.colors().value("67").toString(), QString("#800000"));
            QTRY_COMPARE(lastMuralFrame(board)[*muralLed(0x43)], rgb565(0x80, 0, 0));
            b.setLightsOn(false);
            QTRY_VERIFY(!b.lightsOn());
            audio.play(sineWave(100, 0.1));
            QTRY_COMPARE(m.colors().value("67").toString(), QString("#000000"));
            b.setLightsOn(true);
            QTRY_COMPARE(b.brightness(), 10);
            b.setBrightness(20);
            QTRY_COMPARE(b.brightness(), 20);
            audio.play(sineWave(100, 0.1));
            QTRY_COMPARE(m.colors().value("67").toString(), QString("#ff0000"));
            m.setColor("not a colour");
            QCOMPARE(m.color(), QString("#ff0000"));

            // No samples (a suspended output): that is silence, the bars fall.
            QTRY_COMPARE_WITH_TIMEOUT(m.colors().value("67").toString(), QString("#000000"), 3000);

            m.setOn(false);
            QCOMPARE(audio.open, 0);
            QVERIFY(m.colors().isEmpty());
            QVERIFY(!m.hearing());
            m.setOn(true);
        }
        QCOMPARE(audio.open, 0);  // the app quits: capture stops

        // Everything comes back with the app, on included.
        MuralController again(b, dir.filePath("settings.ini"), audio.factory());
        QVERIFY(again.on());
        QCOMPARE(audio.open, 1);
        QVERIFY(!again.rainbow());
        QCOMPARE(again.color(), QString("#ff0000"));
        QVERIFY(!again.background());
        QCOMPARE(again.backgroundColor(), QString("#0000ff"));
        QCOMPARE(again.backgroundBrightness(), 20);
    }

    // Where the capture records, for each target, as the sound server's state changes.
    void captureFollowsItsTarget()
    {
        AudioSnapshot snap;
        snap.defaultSink = "speakers";
        snap.sinks = {{1, "speakers", "Speakers", "speakers.monitor"}, {2, "headset", "Headset", "headset.monitor"}};
        snap.sources = {{"speakers.monitor", "Monitor of Speakers", true}, {"headset.monitor", "Monitor of Headset", true},
                        {"mic", "Microphone", false}};
        snap.streams = {{10, 1, "firefox", "Firefox", false}, {11, 2, "game", "Game", false},
                        {12, 1, "firefox", "Firefox", true}};
        const auto at = [](std::string source, std::uint32_t stream = AudioChoice::kNoStream) {
            return std::optional(AudioChoice{std::move(source), stream});
        };

        // The default output, through its monitor; it follows the default.
        QCOMPARE(chooseCapture({}, snap), at("speakers.monitor"));
        snap.defaultSink = "headset";
        QCOMPARE(chooseCapture({}, snap), at("headset.monitor"));
        snap.defaultSink = "";  // a moment without a default: keep recording where it was
        QCOMPARE(chooseCapture({}, snap), std::nullopt);
        snap.defaultSink = "gone";
        QCOMPARE(chooseCapture({}, snap), std::nullopt);

        // A named output, an input, a device that isn't there.
        QCOMPARE(chooseCapture({AudioTarget::Device, "headset"}, snap), at("headset.monitor"));
        QCOMPARE(chooseCapture({AudioTarget::Device, "mic"}, snap), at("mic"));
        QCOMPARE(chooseCapture({AudioTarget::Device, "usb-dac"}, snap), at(""));

        // An app: its stream on its sink's monitor; the newest one playing; none chosen or none
        // playing records nothing.
        QCOMPARE(chooseCapture({AudioTarget::App, "game"}, snap), at("headset.monitor", 11));
        QCOMPARE(chooseCapture({AudioTarget::App, "firefox"}, snap), at("speakers.monitor", 10));
        snap.streams[0].corked = true;
        QCOMPARE(chooseCapture({AudioTarget::App, "firefox"}, snap), at("speakers.monitor", 12));
        snap.streams[2].sink = 2;  // moved to the headset
        QCOMPARE(chooseCapture({AudioTarget::App, "firefox"}, snap), at("headset.monitor", 12));
        QCOMPARE(chooseCapture({AudioTarget::App, "spotify"}, snap), at(""));
        QCOMPARE(chooseCapture({AudioTarget::App, ""}, snap), at(""));

        // The lists: outputs then inputs, no monitors; one entry per app, by name.
        const AudioLists lists = audioLists(snap);
        QCOMPARE(lists.devices, (std::vector<AudioSource>{{"speakers", "Speakers"}, {"headset", "Headset"},
                                                          {"mic", "Microphone", true}}));
        QCOMPARE(lists.apps, (std::vector<AudioSource>{{"firefox", "Firefox"}, {"game", "Game"}}));
    }

    // The source choice: per kind, saved, listed even while missing, and handed to the capture.
    void muralControllerChoosesTheSource()
    {
        FakeBoard board;
        FakeAudio audio;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        const auto keys = [](const MuralController &m) {
            QStringList k;
            for (const auto &s : m.sources())
                k << s.toMap()["key"].toString();
            return k;
        };
        {
            MuralController m(b, dir.filePath("settings.ini"), audio.factory());
            QVERIFY(!m.followApp());
            QCOMPARE(keys(m), QStringList{""});  // the default output, before anything is listed
            QCOMPARE(m.sourceIndex(), 0);
            m.setOn(true);
            QCOMPARE(audio.target, AudioTarget{});
            audio.list({{{"speakers", "Speakers"}, {"mic", "Microphone", true}}, {{"Firefox", "Firefox"}}});
            QTRY_COMPARE(keys(m), (QStringList{"", "speakers", "mic"}));

            m.chooseSource(2);
            QCOMPARE(m.sourceIndex(), 2);
            QVERIFY(m.sources()[2].toMap()["input"].toBool());
            QCOMPARE(audio.target, (AudioTarget{AudioTarget::Device, "mic"}));
            QCOMPARE(audio.open, 1);  // the old capture went first

            m.setFollowApp(true);
            QCOMPARE(audio.target, (AudioTarget{AudioTarget::App, ""}));
            QCOMPARE(m.sourceIndex(), -1);  // no app chosen yet
            audio.list({{{"speakers", "Speakers"}, {"mic", "Microphone", true}}, {{"Firefox", "Firefox"}}});
            QTRY_COMPARE(keys(m), QStringList{"Firefox"});
            m.chooseSource(0);
            QCOMPARE(audio.target, (AudioTarget{AudioTarget::App, "Firefox"}));

            // Firefox stops playing: still listed, still the choice.
            audio.list({{{"speakers", "Speakers"}}, {}});
            QTRY_COMPARE(m.sources().size(), qsizetype(1));
            QCOMPARE(m.sources()[0].toMap()["label"].toString(), QString("Firefox"));
            QCOMPARE(m.sourceIndex(), 0);

            m.setFollowApp(false);  // back to the device, its own choice kept
            QCOMPARE(audio.target, (AudioTarget{AudioTarget::Device, "mic"}));
        }
        // Saved: the kind and both choices, the missing mic listed under its label.
        MuralController again(b, dir.filePath("settings.ini"), audio.factory());
        QVERIFY(!again.followApp());
        QCOMPARE(keys(again), (QStringList{"", "mic"}));
        QCOMPARE(again.sources()[1].toMap()["label"].toString(), QString("Microphone"));
        QVERIFY(again.sources()[1].toMap()["input"].toBool());
        QCOMPARE(again.sourceIndex(), 1);
        again.setFollowApp(true);
        QCOMPARE(keys(again), QStringList{"Firefox"});
        QCOMPARE(again.sourceIndex(), 0);
    }

    void muralControllerSharesTheSpectrum()
    {
        FakeBoard board;
        FakeAudio audio;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        {
            MuralController m(b, dir.filePath("settings.ini"), audio.factory());
            QSignalSpy changed(&m, &MuralController::levelsChanged);
            QVERIFY(m.levels().isEmpty());
            QVERIFY(m.curve());

            // On: one height per band, nothing in silence.
            m.setOn(true);
            QTRY_COMPARE(m.levels().size(), qsizetype(Visualiser::kBands));
            for (const auto &level : m.levels())
                QCOMPARE(level.toDouble(), 0.0);

            // A low note: the low bands rise, the high ones stay down.
            audio.play(sineWave(100, 0.3));
            QTRY_VERIFY(m.levels().value(2).toDouble() > 0.5);
            QVERIFY(m.levels().value(Visualiser::kBands - 1).toDouble() < 0.1);
            QVERIFY(changed.size() >= 2);

            // The board's brightness dims the colours, not the spectrum.
            b.setBrightness(10);
            QTRY_COMPARE(b.brightness(), 10);
            audio.play(sineWave(100, 0.3));
            QTRY_VERIFY(m.levels().value(2).toDouble() > 0.5);

            m.setCurve(false);
            QVERIFY(!m.curve());
            QCOMPARE(m.levels().size(), qsizetype(Visualiser::kBands));  // the curve is the page's to hide

            m.setOn(false);
            QVERIFY(m.levels().isEmpty());
        }
        MuralController again(b, dir.filePath("settings.ini"), audio.factory());
        QVERIFY(!again.curve());
    }

    void visualiserBarsFollowThePitch()
    {
        const auto sine = [](double hz, double seconds, double amplitude = 0.5) {
            std::vector<float> s(std::size_t(seconds * Visualiser::kRate));
            for (std::size_t i = 0; i < s.size(); ++i)
                s[i] = float(amplitude * std::sin(2 * M_PI * hz * double(i) / Visualiser::kRate));
            return s;
        };
        const auto brightness = [](const std::vector<KeyColor> &colors, std::uint16_t key) {
            const auto it = std::find_if(colors.begin(), colors.end(), [&](const KeyColor &c) { return c.key == key; });
            return it == colors.end() ? -1 : int(*std::max_element(it->rgb.begin(), it->rgb.end()));
        };
        const std::uint16_t leftCtrl = 0x43, right = 0x4d;

        Visualiser v;
        v.setSettings({.background = false});
        // Every key gets a colour, once; silence leaves them all dark (no background).
        QVERIFY(!v.feed(std::vector<float>(Visualiser::kHop - 1)));
        QVERIFY(v.feed(std::vector<float>(Visualiser::kRate)));
        auto colors = v.colors();
        QCOMPARE(colors.size(), layout().size());
        for (const auto &k : layout())
            QCOMPARE(brightness(colors, k.id), 0);

        // A low note lights the left, a high one the right, from the bottom row up to the top.
        const auto litSide = [&](const std::vector<KeyColor> &c, bool left, bool topRow) {
            for (const auto &k : layout())
                if ((k.x + k.w / 2.0 < 33) == left && (!topRow || k.y == 0) && brightness(c, k.id) > 0)
                    return true;
            return false;
        };
        v.feed(sine(100, 0.5));
        colors = v.colors();
        QVERIFY(brightness(colors, leftCtrl) >= 250);  // near full: the fixed gain is under 1
        QVERIFY(litSide(colors, true, true));
        QVERIFY(!litSide(colors, false, false));

        v.feed(sine(8000, 1.0));  // long enough for the low bars to fall
        colors = v.colors();
        QVERIFY(brightness(colors, right) >= 250);
        QVERIFY(litSide(colors, false, false));
        QVERIFY(!litSide(colors, true, false));

        // The bars drop back once the sound stops.
        v.feed(std::vector<float>(Visualiser::kRate));
        for (const auto &c : v.colors())
            QCOMPARE(int(*std::max_element(c.rgb.begin(), c.rgb.end())), 0);
    }

    void visualiserColours()
    {
        std::vector<float> noise(Visualiser::kRate / 2);
        std::uint32_t seed = 1;
        for (auto &s : noise) {
            seed = seed * 1664525 + 1013904223;
            s = float(int(seed >> 8) % 2001 - 1000) / 4000.0f;
        }
        const auto total = [](const Visualiser &v) {
            double sum = 0;
            for (double l : v.levels())
                sum += l;
            return sum;
        };

        Visualiser rainbow;
        rainbow.feed(noise);
        QVERIFY(total(rainbow) > 0);
        std::set<std::array<std::uint8_t, 3>> hues;
        for (const auto &c : rainbow.colors())
            if (c.rgb == std::array<std::uint8_t, 3>{} || *std::max_element(c.rgb.begin(), c.rgb.end()) == 255)
                hues.insert(c.rgb);
        QVERIFY2(hues.size() > 5, "a rainbow across the board");

        Visualiser red;
        red.setSettings({false, {255, 0, 0}, false});
        red.feed(noise);
        bool lit = false;
        for (const auto &c : red.colors()) {
            QCOMPARE(int(c.rgb[1]), 0);
            QCOMPARE(int(c.rgb[2]), 0);
            lit = lit || c.rgb[0] > 0;
        }
        QVERIFY(lit);

        rainbow.reset();
        QCOMPARE(total(rainbow), 0.0);
    }

    // Keys without a bar show the background; a bar replaces it; the board's brightness sets the
    // bars only, but the lights off darken everything.
    void visualiserBackground()
    {
        std::vector<float> low(Visualiser::kRate / 2);
        for (std::size_t i = 0; i < low.size(); ++i)
            low[i] = float(0.5 * std::sin(2 * M_PI * 100 * double(i) / Visualiser::kRate));
        const auto colorOf = [](const Visualiser &v, std::uint16_t key) {
            for (const auto &c : v.colors())
                if (c.key == key)
                    return c.rgb;
            return std::array<std::uint8_t, 3>{1, 2, 3};
        };
        using Rgb = std::array<std::uint8_t, 3>;
        const std::uint16_t leftCtrl = 0x43, insert = 0x62;

        // Silence (or muted): the whole board is the background, white at half by default.
        Visualiser v;
        QVERIFY(v.settings().background);
        for (const auto &c : v.colors())
            QCOMPARE(c.rgb, (Rgb{128, 128, 128}));

        // A low note: its bar replaces the background; the high keys keep it.
        v.setSettings({false, {255, 0, 0}, true, {0, 0, 255}, 0.2});
        v.feed(low);
        const Rgb lit = colorOf(v, leftCtrl);
        QVERIFY(lit[0] >= 240);  // near full: the fixed gain is under 1
        QCOMPARE(int(lit[1]), 0);
        QCOMPARE(int(lit[2]), int(std::lround(51 * (1 - lit[0] / 255.0))));  // what the bar leaves
        QCOMPARE(colorOf(v, insert), (Rgb{0, 0, 51}));

        // The board's brightness: the bars at half, the background as it was.
        v.setBrightness(0.5);
        QVERIFY(std::abs(colorOf(v, leftCtrl)[0] - lit[0] / 2.0) <= 1);
        QCOMPARE(colorOf(v, leftCtrl)[2], lit[2]);
        QCOMPARE(colorOf(v, insert), (Rgb{0, 0, 51}));
        // The lights off: all dark.
        v.setBrightness(0);
        for (const auto &c : v.colors())
            QCOMPARE(c.rgb, (Rgb{}));
        v.setBrightness(1);

        // The top key of a bar mixes the bar and the background, never brighter than either.
        bool mixed = false;
        for (const auto &c : v.colors()) {
            QVERIFY(c.rgb[1] == 0);
            QVERIFY(c.rgb[2] <= 51);
            mixed = mixed || (c.rgb[0] > 0 && c.rgb[0] < 255 && c.rgb[2] > 0);
        }
        QVERIFY(mixed);

        // Background off: keys without a bar are black.
        v.setSettings({false, {255, 0, 0}, false, {0, 0, 255}, 0.2});
        QCOMPARE(colorOf(v, insert), (Rgb{}));
        QCOMPARE(colorOf(v, leftCtrl), (Rgb{lit[0], 0, 0}));
    }

    void actionInfoDescribesEveryKind()
    {
        FakeBoard board;
        Backend b(fakeSessions(board), QTemporaryDir().filePath("state.json"));
        const auto combo = b.actionInfo("00 03 05 04");
        QCOMPARE(combo.value("kind").toString(), QString("key"));
        QCOMPARE(combo.value("modifiers").toInt(), 3);
        QCOMPARE(combo.value("keys").toList(), (QVariantList{4, 5}));
        QCOMPARE(b.actionInfo("02 00 00 e9").value("value").toInt(), 0xe9);
        QCOMPARE(b.actionInfo("0d 01 00 00").value("kind").toString(), QString("layer"));
        QCOMPARE(b.actionInfo("ff ff ff ff").value("kind").toString(), QString("unbound"));
        QCOMPARE(b.actionInfo("09 00 00 02").value("value").toInt(), 2);
        QVERIFY(b.actionInfo("zz").isEmpty());
        QCOMPARE(b.factoryAction(1, 0x40).value("code").toString(), QString("02 00 00 e9"));
        QCOMPARE(b.layout().size(), 83);
    }

    void errorKinds()
    {
        QCOMPARE(Backend::classifyError("keyboard not found (is it plugged in?)"), QString("notFound"));
        QCOMPARE(Backend::classifyError("no permission for /dev/hidraw3 (udev rule missing?)"), QString("permission"));
        QCOMPARE(Backend::classifyError("keyboard busy (another magctl is running)"), QString("busy"));
        QCOMPARE(Backend::classifyError("no response to command 84 01"), QString("noResponse"));
        QCOMPARE(Backend::classifyError("keyboard disconnected"), QString("noResponse"));
        QCOMPARE(Backend::classifyError("cannot open /dev/hidraw3: No such device"), QString("other"));
    }

    // ---- theme and language --------------------------------------------------
    void desktopSizeFollowsTextScaling()
    {
        // Omarchy's minimum-ish text size: Adwaita Sans 11 pt at a factor of 9/11 is 12 px.
        QFont adwaita;
        adwaita.setPointSizeF(11);
        QCOMPARE(DesktopSize::pixelSize(adwaita, 0.8182, 96), 12);
        QCOMPARE(DesktopSize::parseScaling("0.81820000000000004\n"), 0.8182);
        QCOMPARE(DesktopSize::parseScaling("No such schema\n"), 1.0);
        QCOMPARE(DesktopSize::parseScaling("40"), 1.0);

        // The factor comes from gsettings.
        QTemporaryDir dir;
        const auto script = dir.filePath("gsettings");
        QFile file(script);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("#!/bin/sh\n[ \"$3\" = text-scaling-factor ] && echo 0.5\n");
        file.close();
        file.setPermissions(file.permissions() | QFileDevice::ExeOwner);
        DesktopSize halved(script);
        QCOMPARE(halved.fontSize(), DesktopSize::pixelSize(QGuiApplication::font(), 0.5,
                                                           QGuiApplication::primaryScreen()->logicalDotsPerInch()));
        DesktopSize missing("/nonexistent-gsettings");
        QCOMPARE(missing.fontSize(), DesktopSize::pixelSize(QGuiApplication::font(), 1,
                                                            QGuiApplication::primaryScreen()->logicalDotsPerInch()));

        // QML gets the font (family and size only) and one layout pixel.
        QSignalSpy spy(&missing, &DesktopSize::changed);
        QFont base("Sans");
        base.setPixelSize(20);
        missing.setBase(base, 0.7);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(missing.fontSize(), 14);
        QCOMPARE(missing.unit(), 1.0);
        QCOMPARE(missing.font().pixelSize(), 14);
        // The type scale follows: title 22, section 15, body 14, small 12 at 14 px body text.
        QCOMPARE(missing.titleSize(), 22);
        QCOMPARE(missing.sectionSize(), 15);
        QCOMPARE(missing.smallSize(), 12);
        base.setPixelSize(12);
        missing.setBase(base, 1);
        QCOMPARE(missing.titleSize(), 19);
        QCOMPARE(missing.sectionSize(), 13);
        QCOMPARE(missing.smallSize(), 10);
        QCOMPARE(missing.font().family(), QString("Sans"));
        QVERIFY(!(missing.font().resolveMask() & QFont::WeightResolved));
    }

    void themeFollowsOmarchyAccent()
    {
        QTemporaryDir dir;
        QVERIFY(QDir().mkpath(dir.filePath("theme")));
        QFile colors(dir.filePath("theme/colors.toml"));
        QVERIFY(colors.open(QIODevice::WriteOnly));
        colors.write("background = \"#000000\"\naccent = \"#7aa2f7\"\n");
        colors.close();
        Theme theme(dir.path(), nullptr, "/nonexistent-hyprctl");
        QCOMPARE(theme.accent(), QString("#7aa2f7"));
        QCOMPARE(Theme::readAccent(dir.filePath("missing.toml")), QString("#FFD60A"));
    }

    void themeFollowsWholeOmarchyPalette()
    {
        QTemporaryDir dir;
        // No colors.toml: today's dark greys.
        Theme theme(dir.path(), nullptr, "/nonexistent-hyprctl");
        QVERIFY(theme.dark());
        QCOMPARE(theme.background(), QColor("#0e0e10"));
        QCOMPARE(theme.foreground(), QColor("#ffffff"));
        QCOMPARE(theme.sidebar(), QColor("#141417"));
        QCOMPARE(theme.card(), QColor("#17171b"));
        QCOMPARE(theme.plate(), QColor("#1a1a1c"));
        QCOMPARE(theme.capSkirt(), QColor("#262628"));
        QCOMPARE(theme.capTop(), QColor("#3e3e40"));
        QCOMPARE(theme.error(), QColor("#ff8a80"));
        // Secondary text: a solid colour between background and foreground, nearer foreground.
        QCOMPARE(theme.secondary(), QColor::fromRgbF(.65 + .35 * 0x0e / 255., .65 + .35 * 0x0e / 255.,
                                                     .65 + .35 * 0x10 / 255.));

        // A dark theme appears: keys parsed, surfaces between background and foreground.
        QSignalSpy spy(&theme, &Theme::changed);
        QVERIFY(QDir().mkpath(dir.filePath("theme")));
        auto write = [&](const QByteArray &text) {
            QFile colors(dir.filePath("theme/colors.toml"));
            QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Truncate));
            colors.write(text);
        };
        write("mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\n"
              "foreground = \"#a9b1d6\"\nred = \"#f7768e\"\ngreen = \"#9ece6a\"\n");
        QTRY_COMPARE(theme.background(), QColor("#1a1b26"));
        QVERIFY(spy.count() >= 1);
        QVERIFY(theme.dark());
        QCOMPARE(theme.foreground(), QColor("#a9b1d6"));
        QCOMPARE(theme.error(), QColor("#f7768e"));
        QCOMPARE(theme.success(), QColor("#9ece6a"));
        QCOMPARE(theme.warning(), QColor("#8a6a1c"));  // missing key: fallback
        auto lightness = [](const QColor &c) { return c.lightnessF(); };
        QVERIFY(lightness(theme.background()) < lightness(theme.card()));
        QVERIFY(lightness(theme.background()) < lightness(theme.plate()));
        QVERIFY(lightness(theme.plate()) < lightness(theme.capSkirt()));
        QVERIFY(lightness(theme.capSkirt()) < lightness(theme.capTop()));
        QVERIFY(lightness(theme.capTop()) < lightness(theme.foreground()));

        // Live switch to a light theme: Material goes light, surfaces darken toward the text.
        write("mode = \"light\"\naccent = \"#1e66f5\"\nbackground = \"#eff1f5\"\nforeground = \"#4c4f69\"\n");
        QTRY_VERIFY(!theme.dark());
        QCOMPARE(theme.accent(), QString("#1e66f5"));
        QCOMPARE(theme.background(), QColor("#eff1f5"));
        QVERIFY(lightness(theme.card()) < lightness(theme.background()));
        QVERIFY(lightness(theme.capSkirt()) < lightness(theme.plate()));
        QVERIFY(lightness(theme.plate()) < lightness(theme.background()));
        QVERIFY(lightness(theme.background()) < lightness(theme.capTop()));
        // Light themes need bigger steps: plate and chips stand apart from the page and each other.
        QVERIFY(lightness(theme.background()) - lightness(theme.plate()) >= .04);
        QVERIFY(lightness(theme.plate()) - lightness(theme.chip()) >= .02);
        QCOMPARE(theme.error(), QColor("#ff8a80"));  // red gone: fallback

        // No mode key: judged by the background.
        write("background = \"#ffffff\"\nforeground = \"#000000\"\n");
        QTRY_COMPARE(theme.background(), QColor("#ffffff"));
        QVERIFY(!theme.dark());
        QCOMPARE(Theme::readValues(dir.filePath("theme/colors.toml")).value("foreground"), QString("#000000"));
    }

    void translatorFollowsOmarchyLanguage()
    {
        QTemporaryDir dir;
        QFile language(dir.filePath("language"));
        QVERIFY(language.open(QIODevice::WriteOnly));
        language.write("fr\n");
        language.close();
        Translator t(dir.filePath("language"), ":/i18n");
        QCOMPARE(t.language(), QString("fr"));
        QCOMPARE(Translator::readLanguage(dir.filePath("nothing")), QString("en"));
    }

    void everyStringIsTranslatedToFrench()
    {
        // Every qsTr("…") in the QML has a French entry, and French has no leftovers.
        QSet<QString> used;
        const QRegularExpression call("qsTr\\(\"((?:[^\"\\\\]|\\\\.)*)\"");  // qsTr("…"), escapes allowed
        QDirIterator it(APP_SRC_DIR, {"*.qml"});
        while (it.hasNext()) {
            const QString source = readText(it.next());
            for (auto m = call.globalMatch(source); m.hasNext();)
                used.insert(m.next().captured(1).replace("\\\"", "\""));
        }
        QVERIFY(used.size() > 50);
        const QJsonObject fr = QJsonDocument::fromJson(readText(":/i18n/fr.json").toUtf8()).object();
        QStringList missing, stale;
        for (const auto &s : used)
            if (fr.value(s).toString().isEmpty())
                missing << s;
        for (const auto &k : fr.keys())
            if (!used.contains(k))
                stale << k;
        QVERIFY2(missing.isEmpty(), qPrintable("missing in fr.json: " + missing.join(" | ")));
        QVERIFY2(stale.isEmpty(), qPrintable("unused in fr.json: " + stale.join(" | ")));
    }

    // Controls follow the Omarchy theme: no Material switch (its off track is a fixed lilac) and
    // no slider tick dots (Material draws one per step).
    void controlsFollowTheTheme()
    {
        QDirIterator it(APP_SRC_DIR, {"*.qml"});
        while (it.hasNext()) {
            const QString path = it.next();
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(file.readAll());
            if (!path.endsWith("AppSwitch.qml"))
                QVERIFY2(!QRegularExpression(R"(^\s*Switch\s*\{)", QRegularExpression::MultilineOption).match(text).hasMatch(),
                         qPrintable(path + ": use AppSwitch"));
            QVERIFY2(!text.contains(QRegularExpression(R"(^\s*stepSize:)", QRegularExpression::MultilineOption)),
                     qPrintable(path + ": a slider stepSize draws tick dots"));
        }
    }

    void everyIconLoads()
    {
        int count = 0;
        QDirIterator it(":/icons", {"*.svg"});
        while (it.hasNext()) {
            const QString path = it.next();
            QVERIFY2(!QImage(path).isNull(), qPrintable(path + " does not load"));
            ++count;
        }
        QVERIFY(count >= 12);
    }

    // ---- the window ----------------------------------------------------------
    void windowLoadsWithoutWarnings()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend backend(fakeSessions(board), dir.filePath("state.json"));
        Theme theme(dir.path(), nullptr, "/nonexistent-hyprctl");
        Translator translator(dir.filePath("language"), ":/i18n");
        DesktopSize ui("/nonexistent-gsettings");
        ColorPalette colorPalette(dir.filePath("settings.ini"));
        FakeAudio audio;
        MuralController mural(backend, dir.filePath("settings.ini"), audio.factory());
        KeyboardLayout keyLayout;

        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &w) { warnings += w; });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("ui", &ui);
        engine.rootContext()->setContextProperty("colorPalette", &colorPalette);
        engine.rootContext()->setContextProperty("mural", &mural);
        engine.rootContext()->setContextProperty("keyLayout", &keyLayout);
        engine.load(QUrl("qrc:/Main.qml"));
        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QTRY_VERIFY(backend.ready());

        auto *firmware = window->findChild<QQuickItem *>("firmwareLabel");
        QVERIFY(firmware);
        QTRY_COMPARE(firmware->property("text").toString(), QString("v1.08"));
        auto *banner = window->findChild<QQuickItem *>("connectionBanner");
        QVERIFY(banner);
        QTRY_VERIFY(!banner->isVisible());

        QString text;
        for (const auto &w : warnings)
            text += w.toString() + "\n";
        QVERIFY2(warnings.isEmpty(), qPrintable(text));
    }

    // A segmented control shows its currentIndex and only reports clicks: the page decides.
    void segmentedReportsTheClick()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QQmlComponent component(&w.engine);
        component.setData("import QtQuick\nSegmented { objectName: \"seg\"; model: [\"1\", \"2\", \"3\"]; currentIndex: 0 }",
                          QUrl("qrc:/SegmentedTest.qml"));
        std::unique_ptr<QObject> object(component.create(w.engine.rootContext()));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *seg = qobject_cast<QQuickItem *>(object.get());
        seg->setParentItem(w.window->contentItem());
        QSignalSpy spy(seg, SIGNAL(activated(int)));
        auto *second = findItem(seg, "seg_1");
        QVERIFY(second);
        QCOMPARE(second->height(), findItem(seg, "seg_0")->height());
        QMetaObject::invokeMethod(second, "clicked");
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toInt(), 1);
        QCOMPARE(seg->property("currentIndex").toInt(), 0);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // The sidebar's "1 2 3" switches profile in one click and shows what the board read back.
    void sidebarSwitchesProfile()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        auto *picker = w.item("profilePicker");
        QVERIFY(picker);
        QCOMPARE(picker->property("currentIndex").toInt(), w.backend.profile() - 1);
        QMetaObject::invokeMethod(findItem(w.window->contentItem(), "profilePicker_1"), "clicked");
        QTRY_COMPARE(w.backend.profile(), 2);
        QTRY_COMPARE(picker->property("currentIndex").toInt(), 1);
        QCOMPARE(w.item("connectionStatus")->property("text").toString(), QString("Connected"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // The sidebar shows the active profile's stored name ("Profile N" when stock) and renames
    // it in place; what can't be stored is refused in the field, and the name shown is the read-back.
    void sidebarRenamesProfile()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        QTRY_COMPARE(w.backend.profileNames(), QStringList({"", "", ""}));
        auto *label = w.item("profileName");
        auto *field = w.item("profileNameField");
        auto *button = w.item("renameProfile");
        auto *problem = w.item("profileNameProblem");
        QVERIFY(label && field && button && problem);
        QCOMPARE(label->property("text").toString(), QString("Profile 1"));

        QMetaObject::invokeMethod(button, "clicked");
        QVERIFY(field->isVisible());
        QCOMPARE(field->property("text").toString(), QString("Profile 1"));
        for (const QString &bad : {QString(), QString("Caf\u00e9"), QString(56, 'x')}) {
            field->setProperty("text", bad);
            QVERIFY2(problem->isVisible(), qPrintable(bad));
            QVERIFY(!button->isEnabled());
        }
        field->setProperty("text", "Gaming");
        QVERIFY(!problem->isVisible());
        QMetaObject::invokeMethod(button, "clicked");
        QVERIFY(!field->isVisible());
        QTRY_COMPARE(label->property("text").toString(), QString("Gaming"));
        QCOMPARE(w.board.writesOf(0x1A, 0x00), 1);
        QCOMPARE(w.backend.profileNames(), QStringList({"Gaming", "", ""}));

        // Names come back from the board when everything is read again.
        w.backend.reload();
        QTRY_VERIFY(w.board.writesOf(0x9A, 0x00) >= 3);
        QTRY_COMPARE(label->property("text").toString(), QString("Gaming"));
        w.backend.setProfile(2);
        QTRY_COMPARE(label->property("text").toString(), QString("Profile 2"));
        QVERIFY(!w.backend.renameProfile(2, QString()));
        QVERIFY(!w.backend.renameProfile(4, "Four"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // Tab walks sidebar -> page header -> keyboard -> controls, and whatever has the focus draws
    // its outline. On the drawing, the arrows move the ring and Space clicks the ringed key.
    void tabMovesAVisibleFocus()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady()
                    && w.backend.colorsReady());
        w.window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w.window));
        const auto ringShown = [](QQuickItem *item) {
            std::function<bool(QQuickItem *)> find = [&](QQuickItem *i) {
                for (auto *c : i->childItems())
                    if ((c->objectName() == "focusRing" && c->isVisible()) || find(c))
                        return true;
                return false;
            };
            if (find(item))
                return true;
            auto *background = item->property("background").value<QQuickItem *>();
            auto *border = background ? background->property("border").value<QObject *>() : nullptr;
            return border && border->property("width").toReal() > 0;
        };
        // Every focus stop on the page shown, in Tab order, each checked for its outline.
        const auto walk = [&]() {
            QStringList order;
            QQuickItem *first = nullptr;
            for (int i = 0; i < 400; ++i) {
                QTest::keyClick(w.window, Qt::Key_Tab);
                auto *focused = w.window->activeFocusItem();
                if (!focused || focused == first)
                    break;
                if (!first)
                    first = focused;
                const QString name = focused->objectName().isEmpty() ? focused->metaObject()->className() : focused->objectName();
                if (!ringShown(focused))
                    return QStringList{"no focus outline on " + name};
                order << name;
            }
            return order;
        };
        const QStringList order = walk();
        const QStringList landmarks{"profilePicker_0", "nav_0", "keysTab_0", "keysKeyboard", "layerSwitch_0"};
        qsizetype previous = -1;
        for (const auto &mark : landmarks) {
            const qsizetype at = order.indexOf(mark);
            QVERIFY2(at > previous, qPrintable(mark + " out of order: " + order.join(", ")));
            previous = at;
        }

        // The same on every tab with keys selected, and on the other pages.
        w.click(0x01);
        for (int tab = 0; tab < 3; ++tab) {
            w.page->setProperty("tab", tab);
            const QStringList stops = walk();
            QVERIFY2(!stops.isEmpty() && !stops.first().startsWith("no focus"), qPrintable(stops.join(", ")));
        }
        for (int page = PageLighting; page <= PageSettings; ++page) {
            w.window->setProperty("page", page);
            const QStringList stops = walk();
            QVERIFY2(!stops.isEmpty() && !stops.first().startsWith("no focus"), qPrintable(stops.join(", ")));
        }
        w.window->setProperty("page", PageKeys);
        w.page->setProperty("tab", 0);
        QMetaObject::invokeMethod(w.page, "select", Q_ARG(QVariant, QVariantList{}));

        // On the drawing: the ring starts on the first key, Right moves it, Space selects.
        while (w.window->activeFocusItem() != w.view)
            QTest::keyClick(w.window, Qt::Key_Tab);
        const int start = w.view->property("ringedKey").toInt();
        QCOMPARE(start, w.backend.layout().first().toMap().value("id").toInt());
        QTest::keyClick(w.window, Qt::Key_Right);
        const int next = w.view->property("ringedKey").toInt();
        QVERIFY(next != start);
        QVERIFY(findItem(findItem(w.view, "key_" + QByteArray::number(next)), "focusRing")->isVisible());
        const bool lights = w.backend.property("lightsOn").toBool();
        QTest::keyClick(w.window, Qt::Key_Space);
        QCOMPARE(w.item("actionTab")->property("selection").toList(), QVariantList{next});
        QCOMPARE(w.backend.property("lightsOn").toBool(), lights);  // Space went to the key
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void keysPageRemapsKeys()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        auto *tab = w.item("actionTab");
        QVERIFY(tab);
        QTRY_COMPARE(w.cap(0x01), QString("Esc"));

        // Select Insert and give it F5.
        w.click(0x62);
        QCOMPARE(tab->property("selection").toList().size(), 1);
        QCOMPARE(tab->property("selection").toList().first().toInt(), 0x62);
        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.keyCode(0x3e)));
        QTRY_COMPARE(w.backend.keymap()[0].toMap().value("98").toMap().value("code").toString(), QString("00 00 00 3e"));
        QTRY_COMPARE(w.cap(0x62), QString("F5"));
        QCOMPARE(w.item("currentAction")->property("text").toString(), QString("F5"));

        // A plain click selects only that key; Ctrl and Shift add keys. A on all three.
        w.click(0x63, Qt::ControlModifier);
        w.click(0x64, Qt::ShiftModifier);
        QCOMPARE(tab->property("selection").toList().size(), 3);
        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.keyCode(0x04)));
        QTRY_VERIFY(w.cap(0x62) == "A" && w.cap(0x63) == "A" && w.cap(0x64) == "A");
        QCOMPARE(w.item("currentAction")->property("text").toString(), QString("A"));
        // Ctrl+click again takes a key out.
        w.click(0x64, Qt::ControlModifier);
        QCOMPARE(tab->property("selection").toList().size(), 2);

        // Restore default puts every selected key back.
        auto *restore = w.item("restoreButton");
        QVERIFY(tab->isAncestorOf(restore));  // beside the current action, not in the page header
        QVERIFY(restore->property("enabled").toBool());
        QMetaObject::invokeMethod(restore, "clicked");
        QTRY_VERIFY(w.cap(0x62) == "Ins" && w.cap(0x63) != "A");
        QCOMPARE(w.cap(0x64), QString("A"));

        // The layer switch: Fn shows the Fn layer, and the drawing follows.
        auto *fnSegment = findItem(w.window->contentItem(), "layerSwitch_1");
        QVERIFY(fnSegment && fnSegment->isVisible());
        QMetaObject::invokeMethod(fnSegment, "clicked");
        QCOMPARE(tab->property("activeLayer").toInt(), 1);
        QCOMPARE(w.item("layerSwitch")->property("currentIndex").toInt(), 1);
        tab->setProperty("activeLayer", 0);
        QCOMPARE(w.item("layerSwitch")->property("currentIndex").toInt(), 0);

        // Moving the only Fn key asks first, and sends nothing until confirmed.
        w.click(0x48);
        const int writes = w.board.writesOf(0x03, 0x00);
        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.keyCode(0x04)));
        auto *confirm = w.window->findChild<QObject *>("confirmLayerKey");
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->property("visible").toBool());
        QCOMPARE(w.board.writesOf(0x03, 0x00), writes);

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void actionTabNamesAndOffersTheVendorActions()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady());
        auto *tab = w.item("actionTab");
        tab->setProperty("activeLayer", 1);
        // The factory Fn layer's lighting keys by their names (akko-capture13.txt mark 14).
        QTRY_COMPARE(w.cap(0x4a), QString("Brightness +"));
        QCOMPARE(w.cap(0x4b), QString("Brightness −"));
        QCOMPARE(w.cap(0x29), QString("Color cycle"));
        QCOMPARE(w.cap(0x4c), QString("Direction right"));  // Fn+Left, as the vendor labels it
        QCOMPARE(w.cap(0x19), QString("Speed −"));

        w.click(0x62);
        auto *picker = w.item("actionPicker");
        QVERIFY(picker);
        QStringList offered;
        for (const auto &c : picker->property("categories").toList())
            for (const auto &i : c.toMap().value("items").toList())
                offered << i.toMap().value("code").toString();
        for (const char *code : {"08 00 00 00", "08 01 01 00", "08 04 02 00", "01 04 01 00", "01 05 01 00",
                                 "02 00 00 b7", "02 00 02 2a", "0d 01 00 00"})
            QVERIFY2(offered.contains(code), code);
        QVERIFY(!offered.contains("11 00 00 00"));  // www: shown when read, never offered
        QCOMPARE(offered.removeDuplicates(), 0);

        // "Nothing" is the last of "Modifiers and layers", not a category; a picker without it
        // (the advanced key editors) drops the action only.
        auto modifiersAndLayers = [&] {
            for (const auto &c : picker->property("categories").toList())
                if (c.toMap().value("name").toString() == "Modifiers and layers")
                    return c.toMap().value("items").toList();
            return QVariantList();
        };
        const int categoryCount = picker->property("categories").toList().size();
        QCOMPARE(categoryCount, 8);
        QCOMPARE(modifiersAndLayers().size(), 11);
        QCOMPARE(modifiersAndLayers().last().toMap().value("code").toString(), w.backend.unboundCode());
        picker->setProperty("offerNothing", false);
        QCOMPARE(picker->property("categories").toList().size(), categoryCount);
        QCOMPARE(modifiersAndLayers().size(), 10);
        QCOMPARE(modifiersAndLayers().last().toMap().value("label").toString(), QString("Fn1"));
        picker->setProperty("offerNothing", true);

        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.lightingCode(4, 0)));
        QTRY_COMPARE(w.cap(0x62), QString("Speed cycle"));
        QCOMPARE(w.item("currentAction")->property("text").toString(), QString("Speed cycle"));

        // Lighting on/off (07 00 00 0b, the factory Fn+L) follows the vendor's 15, named as such.
        QVariantList lighting;
        for (const auto &c : picker->property("categories").toList())
            if (c.toMap().value("name").toString() == "Lighting")
                lighting = c.toMap().value("items").toList();
        QCOMPARE(lighting[15].toMap().value("code").toString(), QString("07 00 00 0b"));
        QCOMPARE(lighting[15].toMap().value("label").toString(), QString("Lighting on/off"));
        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.lightingToggleCode()));
        QTRY_COMPARE(w.cap(0x62), QString("Lighting on/off"));
        // Then one effect key per Lighting page effect, named after it.
        QCOMPARE(lighting.size(), 15 + 1 + 21);
        QCOMPARE(lighting[16].toMap().value("label").toString(), QString("Effect: Off"));
        QCOMPARE(lighting.last().toMap().value("code").toString(), w.backend.effectKeyCode(20));
        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.effectKeyCode(2)));
        QTRY_COMPARE(w.cap(0x62), QString("Effect: Breathing"));
        QCOMPARE(w.backend.actionInfo("07 00 00 04").value("kind").toString(), QString("system"));

        // Reset Fn layer: one 11 01, then the layer read again; the Default layer is left alone.
        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.keyCode(0x04)));
        QTRY_COMPARE(w.cap(0x62), QString("A"));
        w.backend.setKeyAction(0, 0x63, w.backend.keyCode(0x05));
        QTRY_COMPARE(w.backend.keymap()[0].toMap().value("99").toMap().value("code").toString(), QString("00 00 00 05"));
        auto *reset = w.item("resetLayer");
        QVERIFY(reset && reset->isVisible() && reset->property("enabled").toBool());
        QCOMPARE(reset->property("text").toString(), QString("Reset layer"));
        const int reads = w.board.writesOf(0x83, 0x01);
        QMetaObject::invokeMethod(reset, "clicked");
        QTRY_COMPARE(w.cap(0x62), QString("Ins"));
        QCOMPARE(w.board.writesOf(0x11, 0x01), 1);
        QCOMPARE(w.board.writesOf(0x11, 0x00), 0);
        QVERIFY(w.board.writesOf(0x83, 0x01) >= reads + 10);
        QTRY_VERIFY(!reset->property("enabled").toBool());
        QCOMPARE(w.backend.keymap()[0].toMap().value("99").toMap().value("code").toString(), QString("00 00 00 05"));
        // Fn1 resets the same way (11 02); no other layer is accepted.
        tab->setProperty("activeLayer", 2);
        QVERIFY(reset->isVisible());
        QMetaObject::invokeMethod(tab, "assign", Q_ARG(QVariant, w.backend.keyCode(0x04)));
        QTRY_VERIFY(reset->property("enabled").toBool());
        QMetaObject::invokeMethod(reset, "clicked");
        QTRY_COMPARE(w.board.writesOf(0x11, 0x02), 1);
        QTRY_VERIFY(!reset->property("enabled").toBool());
        QVERIFY(!w.backend.resetLayer(3));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // In a wide window, every category's actions wrap under the search box and the categories,
    // not past them; and the factory note is never cut (15 px text gives it a fractional width).
    void actionPickerWrapsUnderItsCategories()
    {
        KeysWindow w;
        QFont font("Sans");
        font.setPixelSize(15);
        w.ui.setBase(font, 1);
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady());
        w.window->resize(1818, 833);
        w.click(0x14);
        auto *picker = w.item("actionPicker");
        auto *search = w.item("searchField");
        auto *items = w.item("pickerItems");
        auto right = [](QQuickItem *i) { return i->mapToScene(QPointF(i->width(), 0)).x(); };
        const int count = picker->property("categories").toList().size();
        for (int c = 0; c < count; ++c) {
            picker->setProperty("category", c);
            QTest::qWait(30);
            if (items->isVisible())
                QVERIFY2(right(items) <= right(search) + 1, qPrintable(QString("category %1").arg(c)));
        }
        auto *note = w.item("factoryNote");
        QCOMPARE(note->property("text").toString(), QString("This is the factory setting."));
        QVERIFY(note->width() >= note->implicitWidth());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // At the smallest window (12 px text) the Action tab still shows actions to pick: the
    // categories become a drop-down and the heading goes, so the first rows fit in the window.
    // The default window keeps the row of categories.
    void actionPickerFitsTheSmallestWindow()
    {
        for (const char *language : {"en", "fr"}) {
            KeysWindow w;
            QFont small("Sans");
            small.setPixelSize(12);
            w.ui.setBase(small, 1);
            {
                QFile file(w.dir.filePath("language"));
                QVERIFY(file.open(QIODevice::WriteOnly));
                file.write(language);
            }
            QTRY_COMPARE(w.translator.language(), QString(language));
            qGuiApp->installTranslator(&w.translator);
            auto cleanup = qScopeGuard([&] { qGuiApp->removeTranslator(&w.translator); });
            QVERIFY(w.open());
            QTRY_VERIFY(w.backend.keymapReady());
            w.click(0x14);
            auto *picker = w.item("actionPicker");
            QTRY_VERIFY(picker->isVisible());
            QVERIFY(!picker->property("compact").toBool());

            w.window->resize(w.window->minimumWidth(), w.window->minimumHeight());
            QTRY_VERIFY(picker->property("compact").toBool());
            QTest::qWait(60);
            auto *items = w.item("pickerItems");
            QQuickItem *first = nullptr;
            std::function<void(QQuickItem *)> find = [&](QQuickItem *i) {
                for (auto *c : i->childItems()) {
                    if (!first && c->property("text").toString() == "A" && c->inherits("QQuickAbstractButton"))
                        first = c;
                    find(c);
                }
            };
            find(items);
            QVERIFY2(first, language);
            const QRectF r = first->mapRectToScene(QRectF(0, 0, first->width(), first->height()));
            QVERIFY2(r.bottom() <= w.window->height() && r.right() <= w.window->width(), language);
            // A second row fits too: the list box is at least two chips high.
            QVERIFY2(items->height() >= 2 * first->height(), language);
            QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
        }
    }

    // Every action the picker shows takes a click anywhere on it: the lower part of the last row,
    // and the right end of each row when the list doesn't scroll. A hidden Material scroll bar along the list's bottom
    // edge used to take the clicks on the lower half of the last row.
    void actionPickerChipsTakeClicksEverywhere()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady());
        w.click(0x14);
        auto *picker = w.item("actionPicker");
        QTRY_VERIFY(picker->isVisible());
        auto *items = w.item("pickerItems");
        QSignalSpy picked(picker, SIGNAL(picked(QString)));
        const int count = picker->property("categories").toList().size();
        int tried = 0;
        for (int c = 0; c < count; ++c) {
            picker->setProperty("category", c);
            QTest::qWait(30);
            if (!items->isVisible())
                continue;
            const QRectF box = items->mapRectToScene(QRectF(0, 0, items->width(), items->height()));
            QList<QQuickItem *> chips;
            std::function<void(QQuickItem *)> find = [&](QQuickItem *i) {
                for (auto *ch : i->childItems()) {
                    if (ch->inherits("QQuickAbstractButton") && ch->isVisible())
                        chips << ch;
                    else
                        find(ch);
                }
            };
            find(items);
            QMap<qreal, QQuickItem *> rowEnds;  // the rightmost chip of each row, by row
            qreal lastRow = 0;
            for (auto *ch : chips) {
                const QRectF r = ch->mapRectToScene(QRectF(0, 0, ch->width(), ch->height()));
                if (!rowEnds.contains(r.y()) || rowEnds[r.y()]->x() < ch->x())
                    rowEnds[r.y()] = ch;
                lastRow = qMax(lastRow, r.y());
            }
            for (auto *ch : chips) {
                const QRectF r = ch->mapRectToScene(QRectF(0, 0, ch->width(), ch->height()));
                if (!box.contains(r))  // scrolled out of view
                    continue;
                QList<QPointF> points;
                if (r.y() == lastRow)
                    points << QPointF(r.center().x(), r.top() + 0.85 * r.height());
                // A list that scrolls has its scroll bar along the right edge.
                if (rowEnds.value(r.y()) == ch && items->property("contentHeight").toReal() <= items->height() + 1)
                    points << QPointF(r.right() - 3, r.center().y());
                for (const QPointF &p : points) {
                    picked.clear();
                    QTest::mouseClick(w.window, Qt::LeftButton, {}, p.toPoint());
                    QVERIFY2(picked.size() == 1, qPrintable(QString("category %1, %2").arg(c).arg(ch->property("text").toString())));
                    ++tried;
                    // Picking Fn1 after Fn asks about the last Fn key: answer no.
                    auto *dialog = w.window->findChild<QObject *>("confirmLayerKey");
                    if (dialog->property("visible").toBool()) {
                        QMetaObject::invokeMethod(dialog, "reject");
                        QTRY_VERIFY(!dialog->property("visible").toBool());
                    }
                }
            }
        }
        QVERIFY(tried > 0);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // A Material scroll bar takes clicks even while hidden: on every page, a list that fits has
    // none at all (Keys with a key selected, so the picker and its list show).
    void noIdleScrollBarOverAList()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.advancedReady());
        w.click(0x14);
        for (int page : {PageKeys, PageLighting, PageMacros, PageSettings}) {
            w.window->setProperty("page", page);
            QTest::qWait(50);
            std::function<void(QQuickItem *)> check = [&](QQuickItem *i) {
                for (auto *c : i->childItems()) {
                    if (c->inherits("QQuickScrollBar") && c->isVisible()) {
                        QVERIFY2(c->property("size").toReal() < 1.0,
                                 qPrintable(QString("page %1, %2").arg(page).arg(c->parentItem()->objectName())));
                    }
                    check(c);
                }
            };
            check(w.window->contentItem());
        }
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void keysPageSavesAdvancedKeys()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        w.page->setProperty("tab", 2);
        auto *tab = w.item("advancedTab");
        QVERIFY(tab);
        QTRY_COMPARE(w.cap(0x26), QString("P"));
        QCOMPARE(w.badge(0x26), QString());

        // P, Mod-Tap, hold R, tap T: Save stays off until both actions are there.
        w.click(0x26);
        QMetaObject::invokeMethod(tab, "chooseType", Q_ARG(QVariant, "modTap"));
        auto *save = w.item("saveAdvanced");
        QVERIFY(save);
        QVERIFY(!save->property("enabled").toBool());
        QMetaObject::invokeMethod(tab, "setSlot", Q_ARG(QVariant, 0), Q_ARG(QVariant, w.backend.keyCode(0x15)));
        QVERIFY(!save->property("enabled").toBool());
        QMetaObject::invokeMethod(tab, "setSlot", Q_ARG(QVariant, 1), Q_ARG(QVariant, w.backend.keyCode(0x17)));
        QTRY_VERIFY(save->property("enabled").toBool());
        QMetaObject::invokeMethod(save, "clicked");
        QTRY_COMPARE(w.badge(0x26), QString("MT"));
        QCOMPARE(w.cap(0x26), QString("P"));  // the key keeps its name
        // The read-back becomes the draft: nothing left to save.
        QTRY_VERIFY(!tab->property("dirty").toBool());

        // The same Mod-Tap on P, J and Z: one save, three records.
        w.click(0x31, Qt::ControlModifier);
        w.click(0x38, Qt::ControlModifier);
        QVERIFY(tab->property("saved").isNull());  // P has one, J and Z don't
        QMetaObject::invokeMethod(tab, "chooseType", Q_ARG(QVariant, "modTap"));
        QMetaObject::invokeMethod(tab, "setSlot", Q_ARG(QVariant, 0), Q_ARG(QVariant, w.backend.keyCode(0x15)));
        QMetaObject::invokeMethod(tab, "setSlot", Q_ARG(QVariant, 1), Q_ARG(QVariant, w.backend.keyCode(0x17)));
        QTRY_VERIFY(save->property("enabled").toBool());
        QMetaObject::invokeMethod(save, "clicked");
        QTRY_VERIFY(w.badge(0x31) == "MT" && w.badge(0x38) == "MT");
        QCOMPARE(w.backend.advancedKeys().size(), 3);
        // Now they share one record: the editor shows it, nothing to save.
        QTRY_VERIFY(!tab->property("saved").isNull());
        QTRY_VERIFY(!tab->property("dirty").toBool());

        // SOCD needs exactly two keys.
        auto *socd = findItem(w.window->contentItem(), "type_socd");
        QVERIFY(socd);
        QVERIFY(!socd->property("enabled").toBool());
        w.click(0x2b);
        w.click(0x2d, Qt::ControlModifier);
        QVERIFY(socd->property("enabled").toBool());
        QMetaObject::invokeMethod(tab, "chooseType", Q_ARG(QVariant, "socd"));
        QCOMPARE(tab->property("draft").toMap().value("key2").toInt(), 0x2d);
        QTRY_VERIFY(save->property("enabled").toBool());
        QMetaObject::invokeMethod(save, "clicked");
        QTRY_COMPARE(w.backend.advancedKeys().size(), 4);

        // Remove on several keys: P and J go, Z stays.
        w.click(0x26);
        w.click(0x31, Qt::ControlModifier);
        auto *remove = w.item("removeAdvanced");
        QTRY_VERIFY(remove->property("visible").toBool());
        QMetaObject::invokeMethod(remove, "clicked");
        QTRY_COMPARE(w.backend.advancedKeys().size(), 2);
        QCOMPARE(w.badge(0x38), QString("MT"));
        QCOMPARE(w.badge(0x26), QString());

        // Toggle and Release get their short tags too.
        QVERIFY(w.backend.saveAdvanced({QVariantMap{{"type", "toggle"}, {"key", 0x26}, {"action", "00 00 00 0e"}, {"holdMs", 200}},
                                        QVariantMap{{"type", "release"}, {"key", 0x2d}, {"action", "00 00 00 22"}}}));
        QTRY_COMPARE(w.badge(0x26), QString("TG"));
        QCOMPARE(w.badge(0x2d), QString("RL"));

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // Per-key colours are set on the Lighting page: keys picked on its drawing, a colour for them.
    void lightingPageColoursKeys()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready() && w.backend.colorsReady());
        w.show("lightingPage");
        auto *page = w.item("lightingPage");
        auto *preview = w.item("lightingPreview");
        QVERIFY(page->isVisible() && preview->isVisible());
        const auto click = [&](int key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QMetaObject::invokeMethod(preview, "keyClicked", Q_ARG(int, key), Q_ARG(int, int(mods)));
        };
        const auto shown = [&](int key) { return findItem(preview, "key_" + QByteArray::number(key))->property("color").value<QColor>(); };
        const QString boardColor = w.backend.color();

        // Nothing selected: no hint, the controls set the board's colour.
        auto *hint = w.item("customHint");
        QVERIFY(hint && !hint->isVisible());
        QCOMPARE(page->property("shownColor").toString(), boardColor);

        // F12 and Esc selected, the effect isn't Custom: one line says so with a way to switch.
        click(0x0d);
        click(0x01, Qt::ControlModifier);
        QTRY_VERIFY(hint->isVisible());
        QVERIFY(findItem(page, "swatch_000000"));  // black: the key stays dark

        // Blue goes to those two keys only, not to the board.
        QMetaObject::invokeMethod(page, "apply", Q_ARG(QVariant, "#0000ff"));
        QTRY_COMPARE(page->property("shared").toString(), QString("#0000ff"));
        QCOMPARE(w.backend.color(), boardColor);
        click(0x02, Qt::ControlModifier);
        QCOMPARE(page->property("shared").toString(), QString());  // mixed

        // Switch to Custom: the hint goes and the drawing shows the board's read-back.
        auto *button = w.item("switchToCustom");
        QVERIFY(button && button->isVisible());
        QMetaObject::invokeMethod(button, "clicked");
        QTRY_COMPARE(w.backend.effect(), 0x13);
        QTRY_VERIFY(!hint->isVisible());
        w.backend.setBrightness(w.backend.maxBrightness());
        QTRY_COMPARE(shown(0x0d), QColor("#0000ff"));
        QCOMPARE(shown(0x01), QColor("#0000ff"));

        // Clicking the only selected key again clears the selection: the board's colour again.
        click(0x0d);
        click(0x0d);
        QTRY_COMPARE(page->property("selection").toList().size(), 0);
        QCOMPARE(page->property("shownColor").toString(), w.backend.color());

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // The picker sends one colour when the field is let go, while the drawing shows the colour
    // under the marker during the drag. A saved slot keeps the colour, and gives it back.
    void lightingColorPicker()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready() && w.backend.colorsReady());
        w.backend.setEffect(1);
        w.backend.setRainbow(false);
        w.backend.setLightsOn(true);
        w.backend.setBrightness(w.backend.maxBrightness());
        QTRY_VERIFY(w.backend.effect() == 1 && !w.backend.rainbow() && w.backend.lightsOn()
                    && w.backend.brightness() == w.backend.maxBrightness());
        w.show("lightingPage");
        auto *picker = w.item("colorPicker");
        auto *field = w.item("colorField");
        auto *preview = w.item("lightingPreview");
        QVERIFY(picker && field && preview && field->isVisible());
        QTRY_COMPARE(picker->property("liveColor").toString(), w.backend.color());
        QTest::qWait(60);  // laid out

        const auto at = [&](QQuickItem *item, double fx, double fy) {
            return item->mapToScene(QPointF(fx * item->width(), fy * item->height())).toPoint();
        };
        const auto esc = [&] { return findItem(preview, "key_1")->property("color").value<QColor>(); };
        const int writes = w.board.writesOf(0x04, 0x01);
        QTest::mousePress(w.window, Qt::LeftButton, {}, at(field, 0.2, 0.2));
        QTest::mouseMove(w.window, at(field, 0.5, 0.5));
        QTest::mouseMove(w.window, at(field, 0.9, 0.1));
        QVERIFY(picker->property("dragging").toBool());
        const QString live = picker->property("liveColor").toString();
        QVERIFY(live != w.backend.color());
        QTRY_COMPARE(esc(), QColor(live));  // the drawing follows the marker
        QTest::qWait(100);
        QCOMPARE(w.board.writesOf(0x04, 0x01), writes);  // nothing sent yet
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, at(field, 0.9, 0.1));
        QTRY_COMPARE(w.backend.color(), live);
        QCOMPARE(w.board.writesOf(0x04, 0x01), writes + 1);
        QCOMPARE(picker->property("liveColor").toString(), live);

        // An empty slot saves the colour; a classic colour, then the saved one, set the board.
        auto *slot = findItem(picker, "savedColor_0");  // a Repeater delegate
        QVERIFY(slot);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, at(slot, 0.5, 0.5));
        QCOMPARE(w.colorPalette.saved()[0], live);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, at(findItem(picker, "swatch_00ff00"), 0.5, 0.5));
        QTRY_COMPARE(w.backend.color(), QString("#00ff00"));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, at(slot, 0.5, 0.5));
        QTRY_COMPARE(w.backend.color(), live);
        QCOMPARE(w.colorPalette.saved()[0], live);  // a full slot isn't overwritten by a click

        // Delete on a saved colour empties its slot.
        slot->forceActiveFocus();
        QTest::keyClick(w.window, Qt::Key_Delete);
        QCOMPARE(w.colorPalette.saved()[0], QString());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // Typing keys are named as the desktop's layout types them, from a fixed keymap here, never
    // the test machine's; the other keys, and every key without a keymap, keep their US names.
    void keyboardLayoutLabelsTheTypingKeys()
    {
        KeyboardLayout us;
        QCOMPARE(us.label(0x14), QString());
        QVERIFY(us.loadNames("us"));
        QCOMPARE(us.label(0x14), QString("Q"));
        QCOMPARE(us.label(0x1e), QString("1"));
        QCOMPARE(us.label(0x33), QString(";"));
        QCOMPARE(us.label(0x29), QString());  // Esc: a name, not a character

        KeyboardLayout fr;
        QSignalSpy changed(&fr, &KeyboardLayout::changed);
        QVERIFY(fr.loadNames("fr"));
        QCOMPARE(changed.size(), 1);
        QCOMPARE(fr.name(), QString("French"));
        QCOMPARE(fr.label(0x14), QString("A"));   // Q position
        QCOMPARE(fr.label(0x04), QString("Q"));   // A position
        QCOMPARE(fr.label(0x1a), QString("Z"));   // W position
        QCOMPARE(fr.label(0x33), QString("M"));   // ; position
        QCOMPARE(fr.label(0x10), QString(","));   // M position
        QCOMPARE(fr.label(0x1e), QString("&"));   // what the 1 key types
        QCOMPARE(fr.label(0x1f), QString("é"));   // not a capital: Shift gives 2
        QCOMPARE(fr.label(0x2f), QString("^"));   // dead key: the accent alone
        QCOMPARE(fr.label(0x28), QString());      // Enter keeps its name

        QVERIFY(!fr.loadKeymap({}));
        QVERIFY(!fr.loadKeymap("not a keymap"));
        QCOMPARE(fr.label(0x14), QString("A"));   // a failed load keeps the last layout
    }

    // Switching layouts on the desktop changes the group (wl_keyboard.modifiers): the labels are
    // rebuilt for it, and only when it changes. The same keymap sent again changes nothing.
    void keyboardLayoutFollowsTheActiveGroup()
    {
        KeyboardLayout layout;
        QVERIFY(!layout.follow());  // offscreen: no Wayland connection to follow
        QSignalSpy changed(&layout, &KeyboardLayout::changed);
        QVERIFY(layout.loadNames("us,fr"));
        QCOMPARE(changed.size(), 1);
        QCOMPARE(layout.name(), QString("English (US)"));
        QCOMPARE(layout.label(0x14), QString("Q"));
        layout.setGroup(1);
        QCOMPARE(changed.size(), 2);
        QCOMPARE(layout.name(), QString("French"));
        QCOMPARE(layout.label(0x14), QString("A"));
        QCOMPARE(layout.label(0x1e), QString("&"));
        layout.setGroup(1);
        QCOMPARE(changed.size(), 2);
        layout.setGroup(2);  // wraps, as XKB does
        QCOMPARE(layout.label(0x14), QString("Q"));

        // A new keymap keeps the active group.
        layout.setGroup(1);
        xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
        xkb_rule_names names{};
        names.layout = "de,fr";
        xkb_keymap *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
        const QByteArray keymapText(text);
        free(text);
        xkb_keymap_unref(keymap);
        xkb_context_unref(context);
        changed.clear();
        QVERIFY(layout.loadKeymap(keymapText));
        QCOMPARE(changed.size(), 1);
        QCOMPARE(layout.label(0x14), QString("A"));
        layout.setGroup(0);
        QCOMPARE(layout.label(0x1c), QString("Z"));  // German: Z on the Y position
        QVERIFY(layout.loadKeymap(keymapText));
        QCOMPARE(changed.size(), 2);
    }

    void keycapsFollowTheKeyboardLayout()
    {
        // Board key ids with their factory usages: 0x1d types Q, 0x2b A, 0x34 ;, 0x01 Esc.
        KeysWindow w;
        QVERIFY(w.keyLayout.loadNames("fr"));
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady());
        QTRY_COMPARE(w.cap(0x1d), QString("A"));
        QCOMPARE(w.cap(0x2b), QString("Q"));
        QCOMPARE(w.cap(0x34), QString("M"));
        QCOMPARE(w.cap(0x01), QString("Esc"));
        // The current action names the same character; the stored usage doesn't change.
        w.click(0x1d);
        QTRY_COMPARE(w.item("currentAction")->property("text").toString(), QString("A"));
        QCOMPARE(w.backend.keymap()[0].toMap()[QString::number(0x1d)].toMap()["keys"].toList().value(0).toInt(), 0x14);
        // The Typing list reads A–Z, each letter on the usage that types it.
        const auto typing = w.item("actionPicker")->property("categories").toList().value(0).toMap()["items"].toList();
        QCOMPARE(typing.value(0).toMap()["label"].toString(), QString("A"));
        QCOMPARE(typing.value(0).toMap()["usage"].toInt(), 0x14);
        QCOMPARE(typing.value(25).toMap()["label"].toString(), QString("Z"));
        // Back to US names when the layout changes.
        QVERIFY(w.keyLayout.loadNames("us"));
        QTRY_COMPARE(w.cap(0x1d), QString("Q"));
        // And to French when the desktop switches to its second layout.
        QVERIFY(w.keyLayout.loadNames("us,fr"));
        w.keyLayout.setGroup(1);
        QTRY_COMPARE(w.cap(0x1d), QString("A"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void lightingPreviewShowsTheBoard()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.show("lightingPage");
        auto *preview = w.item("lightingPreview");
        QVERIFY(preview && preview->isVisible());
        auto *esc = findItem(preview, "key_1");
        QVERIFY(esc);
        const auto shown = [&] { return esc->property("color").value<QColor>(); };

        // Full brightness: the read-back colour; half: halfway into the unlit cap.
        w.backend.setEffect(1);
        QTRY_COMPARE(w.backend.effect(), 1);
        QVERIFY(w.backend.setColor("#ff0000"));
        w.backend.setBrightness(w.backend.maxBrightness());
        QTRY_COMPARE(shown(), QColor("#ff0000"));
        w.backend.setBrightness(w.backend.maxBrightness() / 2);
        QTRY_VERIFY(shown() != QColor("#ff0000"));
        QVERIFY(shown().red() > w.theme.capTop().red() && shown().red() < 255);

        // Lights off: plain caps.
        w.backend.setLightsOn(false);
        QTRY_COMPARE(shown(), w.theme.capTop());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // The Lighting drawing is the Keys one (Action tab): one sizing rule, the same size, at the
    // default window, a larger one, and half a 1080p desktop (its options stacked).
    void lightingDrawingMatchesKeys()
    {
        KeysWindow w;
        QFont small("Sans");
        small.setPixelSize(12);
        w.ui.setBase(small, 1);
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready() && w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        w.page->setProperty("tab", 0);
        w.show("lightingPage");
        auto *preview = w.item("lightingPreview");
        for (const QSize size : {QSize(1234, 789), QSize(1600, 1000), QSize(960, 1030)}) {
            w.window->resize(size);
            QVERIFY(QTest::qWaitFor([&] { return w.view->width() > 0 && qFuzzyCompare(preview->width(), w.view->width()); }, 2000));
            QCOMPARE(preview->height(), w.view->height());
        }
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // In the smallest window, in French (the longest names), every keycap legend shows whole on
    // the Keys tabs and the Lighting drawing: none cut short, none broken inside a word. So does
    // the SOCD tag on two 1u keys (Advanced tab). Travel keeps each name to one line over its
    // number, beside the depth gauge: there, the longest names on 1u caps are short of room
    // (limitations.md).
    void keycapLabelsFitTheSmallestWindow()
    {
        KeysWindow w;
        QFont small("Sans");
        small.setPixelSize(12);
        w.ui.setBase(small, 1);
        {
            QFile file(w.dir.filePath("language"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("fr");
        }
        QTRY_COMPARE(w.translator.language(), QString("fr"));
        qGuiApp->installTranslator(&w.translator);
        auto cleanup = qScopeGuard([&] { qGuiApp->removeTranslator(&w.translator); });
        QVERIFY(w.keyLayout.loadNames("fr"));
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready() && w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        QVERIFY(w.backend.saveAdvanced({QVariantMap{{"type", "socd"}, {"key", 0x2b}, {"key2", 0x2d}, {"mode", "lastInput"}}}));
        QTRY_COMPARE(w.backend.advancedKeys().size(), 1);
        w.window->resize(w.window->minimumSize());
        QStringList cut;
        auto check = [&](const QString &where, QQuickItem *view) {
            QTest::qWait(60);
            for (auto *cap : view->childItems()) {
                if (!cap->objectName().startsWith("key_"))
                    continue;
                auto *label = cap->childItems().value(0);
                const QString text = label->property("text").toString();
                if (where == "keys tab 1"
                    && QStringList{"Échap", "Suppr", "Début", "Pg préc", "Pg suiv", "Alt Gr"}.contains(text))
                    continue;
                if (label->property("truncated").toBool()
                    || label->property("lineCount").toInt() > text.split(' ').size())
                    cut << where + ": " + text;
                auto *badge = findItem(cap, "badge");
                if (badge->isVisible() && badge->property("truncated").toBool())
                    cut << where + ", tag: " + badge->property("text").toString();
            }
        };
        for (int tab = 0; tab < 3; ++tab) {
            w.page->setProperty("tab", tab);
            check(QString("keys tab %1").arg(tab), w.view);
        }
        // Travel: the name on one line, the number under it, one size on every cap, wide or 1u.
        // Both stop short of the gauge, and the number stays clear of the name.
        w.page->setProperty("tab", 1);
        QTest::qWait(60);
        std::set<int> sizes;
        for (auto *cap : w.view->childItems()) {
            if (!cap->objectName().startsWith("key_"))
                continue;
            auto *name = cap->childItems().value(0);
            auto *value = findItem(cap, "value");
            auto *gauge = findItem(cap, "depth");
            if (name->property("lineCount").toInt() > 1)
                cut << "travel, name on two lines: " + name->property("text").toString();
            if (!value->isVisible() || value->property("text").toString().isEmpty())
                cut << "travel, no value: " + name->property("text").toString();
            sizes.insert(value->property("fontInfo").toMap().value("pixelSize").toInt());
            const qreal gaugeLeft = gauge->mapToItem(cap, QPointF(0, 0)).x() + 0.5;
            for (auto *label : {name, value}) {
                const qreal end = label->mapToItem(cap, QPointF(label->property("contentWidth").toReal(), 0)).x();
                if (end > gaugeLeft)
                    cut << "travel, under the gauge: " + label->property("text").toString();
            }
            const qreal nameBottom = name->mapToItem(cap, QPointF(0, name->property("contentHeight").toReal())).y();
            const qreal valueTop = value->mapToItem(cap, QPointF(0, value->height() - value->property("contentHeight").toReal())).y();
            if (nameBottom > valueTop + 0.5)
                cut << "travel, value over the name: " + name->property("text").toString();
        }
        QCOMPARE(int(sizes.size()), 1);
        w.show("lightingPage");
        check("lighting", w.item("lightingPreview"));
        QVERIFY2(cut.isEmpty(), qPrintable(cut.join("\n")));
    }

    // Brightness offers six levels; a level the board has outside them shows on the nearest one
    // and isn't written back.
    void lightingBrightnessLevels()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.show("lightingPage");
        auto *slider = w.item("brightnessSlider");
        auto *shown = w.item("brightnessValue");
        QCOMPARE(slider->property("to").toInt(), 5);
        QTRY_COMPARE(slider->property("value").toInt(), 5);  // 20

        slider->setProperty("value", 2.8);  // snaps to 10
        QMetaObject::invokeMethod(slider, "moved");
        QTRY_COMPARE(w.backend.brightness(), 10);

        w.backend.setBrightness(7);
        QTRY_COMPARE(shown->property("text").toString(), QString("7 / 20"));
        QTRY_COMPARE(slider->property("value").toInt(), 2);  // nearest: 5
        const int writes = w.board.writesOf(0x04, 0x01);
        QTest::qWait(200);
        QCOMPARE(w.board.writesOf(0x04, 0x01), writes);
        QCOMPARE(w.backend.brightness(), 7);

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // Visualiser is the last effect on Lighting: picking it starts the Mural visualiser, the
    // rainbow switch and the colour picker then set its colours, and picking a board effect
    // stops it. Nothing about it is sent to the board but Mural frames.
    void lightingDrivesTheVisualiser()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.backend.setEffect(1);
        w.backend.setRainbow(false);
        w.backend.setLightsOn(true);
        w.backend.setBrightness(w.backend.maxBrightness());
        QTRY_VERIFY(w.backend.effect() == 1 && !w.backend.rainbow() && w.backend.lightsOn()
                    && w.backend.brightness() == w.backend.maxBrightness());
        const QString boardColor = w.backend.color();
        w.show("lightingPage");
        auto *page = w.item("lightingPage");
        auto *preview = w.item("lightingPreview");
        auto *box = w.item("effectBox");
        auto *note = w.item("visualiserNote");
        auto *speed = w.item("speedSlider");
        auto *rainbow = w.item("rainbowSwitch");
        const auto fill = [&](int key) { return findItem(preview, "key_" + QByteArray::number(key))->property("fill").toString(); };
        const int visualiser = page->property("visualiserEffect").toInt();
        QCOMPARE(visualiser, 0x14);
        QVERIFY(!note->isVisible() && speed->isVisible());

        // Picked from the list: on; no speed; until the sound opens, it says so, then its note.
        const int effectWrites = w.board.writesOf(0x04, 0x01);
        QMetaObject::invokeMethod(box, "activated", Q_ARG(int, visualiser));
        QVERIFY(w.mural.on());
        QCOMPARE(w.audio.open, 1);
        QTRY_COMPARE(box->property("currentIndex").toInt(), visualiser);
        QVERIFY(!speed->isVisible());
        QTRY_VERIFY(w.item("visualiserNoSound")->isVisible());
        QVERIFY(!note->isVisible());
        w.audio.status(true);
        QTRY_VERIFY(!w.item("visualiserNoSound")->isVisible());
        QVERIFY(note->isVisible());

        // Silence: every key shows the background, its brightness beside its switch.
        auto *background = w.item("backgroundSwitch");
        auto *backgroundLevel = w.item("backgroundBrightnessSlider");
        QVERIFY(background->isVisible() && background->property("checked").toBool());
        QVERIFY(backgroundLevel->isVisible());
        QCOMPARE(w.item("backgroundBrightnessValue")->property("text").toString(), QString("10 / 20"));
        QTRY_VERIFY(!fill(0x43).isEmpty());
        QCOMPARE(fill(0x43), fill(0x62));
        // Off: the board's Steady colour is gone, the keys without a bar are dark.
        QMetaObject::invokeMethod(background, "toggle");
        QMetaObject::invokeMethod(background, "toggled");
        QVERIFY(!w.mural.background());
        QVERIFY(!backgroundLevel->isVisible());
        QTRY_COMPARE(fill(0x43), QString());

        // A low note lights the bottom-left key on the drawing, and on the board.
        w.audio.play(sineWave(100, 0.3));
        QTRY_VERIFY(!fill(0x43).isEmpty());
        QTRY_VERIFY(lastMuralFrame(w.board)[*muralLed(0x43)] != 0);

        // The spectrum as a curve over the drawing, higher on the left for a low note; its
        // switch on the drawing's bar hides it.
        auto *curve = w.item("spectrumCurve");
        auto *curveSwitch = w.item("curveSwitch");
        QVERIFY(curveSwitch->isVisible() && curveSwitch->property("checked").toBool());
        QTRY_VERIFY(curve->isVisible());
        // It eases toward the levels, frame by frame, until it reaches them.
        QTRY_COMPARE(curve->property("shown").toList().size(), qsizetype(Visualiser::kBands));
        const auto reached = [&] {
            const auto shown = curve->property("shown").toList(), levels = w.mural.levels();
            for (qsizetype i = 0; i < levels.size(); ++i)
                if (std::abs(shown[i].toDouble() - levels[i].toDouble()) > 0.01)
                    return false;
            return true;
        };
        QTRY_VERIFY(reached());
        const auto path = curve->property("path").toList();
        QCOMPARE(path.size(), (Visualiser::kBands - 1) * 8 + 3);
        QCOMPARE(path.first().toPointF().x(), preview->property("inset").toReal());
        QVERIFY(path[2 * 8 + 1].toPointF().y() < path[15 * 8 + 1].toPointF().y());
        QMetaObject::invokeMethod(curveSwitch, "toggle");
        QMetaObject::invokeMethod(curveSwitch, "toggled");
        QVERIFY(!w.mural.curve());
        QVERIFY(!curve->isVisible());
        QMetaObject::invokeMethod(curveSwitch, "toggle");
        QMetaObject::invokeMethod(curveSwitch, "toggled");
        QVERIFY(w.mural.curve());
        QTRY_VERIFY(curve->isVisible());

        // Rainbow and colour go to the visualiser, not to the board.
        QCOMPARE(rainbow->property("checked").toBool(), w.mural.rainbow());
        const bool wasRainbow = w.mural.rainbow();
        QMetaObject::invokeMethod(rainbow, "toggle");
        QMetaObject::invokeMethod(rainbow, "toggled");
        QCOMPARE(w.mural.rainbow(), !wasRainbow);
        QMetaObject::invokeMethod(page, "apply", Q_ARG(QVariant, "#00ff00"));
        QCOMPARE(w.mural.color(), QString("#00ff00"));
        QCOMPARE(page->property("shownColor").toString(), QString("#00ff00"));
        // With the background on, the picker's Background tab sets its colour instead.
        auto *tabs = w.item("colorTabs");
        QVERIFY(!tabs->isVisible());
        QMetaObject::invokeMethod(background, "toggle");
        QMetaObject::invokeMethod(background, "toggled");
        QVERIFY(w.mural.background());
        QTRY_VERIFY(tabs->isVisible());
        page->setProperty("colorTab", 1);
        QCOMPARE(page->property("shownColor").toString(), w.mural.backgroundColor());
        QMetaObject::invokeMethod(page, "apply", Q_ARG(QVariant, "#0000ff"));
        QCOMPARE(w.mural.backgroundColor(), QString("#0000ff"));
        QCOMPARE(w.mural.color(), QString("#00ff00"));
        page->setProperty("colorTab", 0);
        QCOMPARE(page->property("shownColor").toString(), QString("#00ff00"));
        QTest::qWait(100);
        QVERIFY(!w.backend.rainbow());
        QCOMPARE(w.backend.color(), boardColor);
        QCOMPARE(w.board.writesOf(0x04, 0x01), effectWrites);

        // The Mural page's drawing shows it too.
        w.show("muralPage");
        auto *mural = w.item("muralPreview");
        w.audio.play(sineWave(100, 0.3));
        QTRY_VERIFY(!findItem(mural, "key_67")->property("fill").toString().isEmpty());
        QTRY_VERIFY(w.item("muralCurve")->isVisible());

        // A board effect stops it: capture stops, the drawing goes back to the board's colour.
        w.show("lightingPage");
        QMetaObject::invokeMethod(box, "activated", Q_ARG(int, 2));
        QVERIFY(!w.mural.on());
        QCOMPARE(w.audio.open, 0);
        QTRY_COMPARE(w.backend.effect(), 2);
        QTRY_COMPARE(box->property("currentIndex").toInt(), 2);
        QTRY_VERIFY(!note->isVisible());
        QVERIFY(speed->isVisible());
        QVERIFY(!curve->isVisible() && !curveSwitch->isVisible());
        QTRY_COMPARE(findItem(preview, "key_67")->property("color").value<QColor>(), QColor(boardColor));

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void settingsPageShowsTheReadBack()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.window->setProperty("page", PageSettings);
        QVERIFY(w.item("settingsPage")->isVisible());
        // About is the app's one place for the not-affiliated notice.
        auto *about = w.item("aboutSection");
        QVERIFY(about && about->isVisible());
        QVERIFY(findItem(about, "disclaimer")->property("text").toString().contains("not made, endorsed or supported"));
        auto *winLock = w.item("winKeyLockSwitch");
        auto *combo = w.item("comboOptimizationSwitch");
        auto *rate = w.item("pollingRateBox");
        QVERIFY(winLock && combo && rate);
        QCOMPARE(winLock->property("checked").toBool(), false);
        QCOMPARE(combo->property("checked").toBool(), true);
        QCOMPARE(rate->property("displayText").toString(), QString("1000 Hz"));
        // One narrow column: controls near their labels, Device and About under the options. In a
        // window too short for it, Device and About go beside them.
        auto *settings = w.item("settingsPage");
        auto *columns = w.item("settingsColumns");
        auto left = [&](QQuickItem *i) { return i->mapToItem(settings, QPointF(0, 0)).x(); };
        auto right = [&](QQuickItem *i) { return i->mapToItem(settings, QPointF(i->width(), 0)).x(); };
        auto top = [&](QQuickItem *i) { return i->mapToItem(settings, QPointF(0, 0)).y(); };
        QTRY_VERIFY(!columns->property("two").toBool());
        QTest::qWait(60);  // layouts settle on the next frame
        QVERIFY(right(winLock) < settings->width() / 2);
        QVERIFY(top(w.item("firmwareLabel")) > top(rate));
        QVERIFY(top(about) > top(w.item("firmwareLabel")));
        const QSize size = w.window->size();
        w.window->resize(size.width(), 500);
        QTRY_VERIFY(columns->property("two").toBool());
        QTest::qWait(60);
        QVERIFY(right(winLock) < settings->width() / 2);
        QVERIFY(left(w.item("firmwareLabel")) > right(rate));
        QVERIFY(top(about) > top(w.item("firmwareLabel")));
        w.window->resize(size);
        QTRY_VERIFY(!columns->property("two").toBool());

        // A click writes, and the switch shows the board's read-back.
        winLock->setProperty("checked", true);
        QMetaObject::invokeMethod(winLock, "toggled");
        QTRY_VERIFY(w.backend.winKeyLock());
        QCOMPARE(winLock->property("checked").toBool(), true);
        QCOMPARE(w.board.writesOf(0x04, 0x15), 1);

        // The board keeps the old value: the switch goes back to it.
        {
            std::lock_guard lock(w.board.mutex);
            w.board.keyboard.ignoreBaseWrites = true;
        }
        combo->setProperty("checked", false);
        QMetaObject::invokeMethod(combo, "toggled");
        QTRY_VERIFY(!w.backend.errorKind().isEmpty());
        QCOMPARE(combo->property("checked").toBool(), true);
        {
            std::lock_guard lock(w.board.mutex);
            w.board.keyboard.ignoreBaseWrites = false;
        }
        w.backend.refresh();
        QTRY_VERIFY(w.backend.connected());

        // Polling rate: the box shows the new rate once the keyboard is back.
        const int i500 = w.backend.pollingRates().indexOf(500);
        QMetaObject::invokeMethod(rate, "activated", Q_ARG(int, i500));
        QTRY_VERIFY(w.backend.restarting());
        QTRY_VERIFY_WITH_TIMEOUT(!w.backend.restarting(), 5000);
        QCOMPARE(rate->property("displayText").toString(), QString("500 Hz"));

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void calibrationScreenStartsAndFinishesOnLeave()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.window->setProperty("page", PageSettings);
        auto *stack = w.item("settingsStack");
        QVERIFY(stack);
        const auto calibrationScreen = [&] { return qvariant_cast<QQuickItem *>(stack->property("currentItem")); };

        // Settings opens the calibration screen; Back closes it and finishes.
        QMetaObject::invokeMethod(w.item("openCalibrationButton"), "clicked");
        QTRY_COMPARE(calibrationScreen()->objectName(), QString("calibrationPage"));
        auto *button = findItem(calibrationScreen(), "calibrationButton");
        QVERIFY(button);
        QMetaObject::invokeMethod(button, "clicked");
        QVERIFY(w.backend.calibrating());
        QTRY_VERIFY(w.board.writesOf(0x94, 0x00) >= 1);
        QCOMPARE(button->property("text").toString(), QString("Finish"));
        QVERIFY(!w.item("profilePicker")->isEnabled());
        QMetaObject::invokeMethod(findItem(calibrationScreen(), "calibrationBack"), "clicked");
        QVERIFY(!w.backend.calibrating());
        QTRY_COMPARE(w.board.writesOf(0x94, 0x04), 1);
        QTRY_COMPARE(w.backend.calibrationSaved(), 0);
        QTRY_COMPARE(stack->property("depth").toInt(), 1);
        QVERIFY(w.item("profilePicker")->isEnabled());

        // Leaving Settings from the sidebar finishes too, and Settings comes back without it.
        QMetaObject::invokeMethod(w.item("openCalibrationButton"), "clicked");
        QTRY_COMPARE(calibrationScreen()->objectName(), QString("calibrationPage"));
        QMetaObject::invokeMethod(findItem(calibrationScreen(), "calibrationButton"), "clicked");
        QVERIFY(w.backend.calibrating());
        QTRY_VERIFY(w.board.writesOf(0x94, 0x00) >= 2);
        w.window->setProperty("page", PageKeys);
        QVERIFY(!w.backend.calibrating());
        QTRY_COMPARE(w.board.writesOf(0x94, 0x04), 2);
        QCOMPARE(stack->property("depth").toInt(), 1);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void keysPageChangesTravelAndKeepsTheSelection()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        w.page->setProperty("tab", 1);
        QTRY_COMPARE(w.capValue(0x0d), QString("0.60"));
        QCOMPARE(w.cap(0x0d), QString("F12"));  // the key's name, its actuation point under it

        // Select F12 and Esc, then set 0.42 mm: one 13 00 for both keys.
        w.click(0x0d);
        w.click(0x01, Qt::ControlModifier);
        QCOMPARE(w.view->property("selectedKeys").toList().size(), 2);
        auto *actuation = w.window->findChild<QObject *>("actuationSlider");
        QVERIFY(actuation);
        QCOMPARE(actuation->property("shown").toDouble(), 0.6);
        QMetaObject::invokeMethod(actuation, "send", Q_ARG(QVariant, 0.42));
        QTRY_COMPARE(w.capValue(0x0d), QString("0.42"));
        QCOMPARE(w.board.writesOf(0x13, 0x00), 1);
        // Sending the value the keys already have sends nothing.
        QMetaObject::invokeMethod(actuation, "send", Q_ARG(QVariant, 0.42));
        QTest::qWait(100);
        QCOMPARE(w.board.writesOf(0x13, 0x00), 1);

        // Undo and Redo from the tab.
        auto *undo = w.item("undoTravel");
        QTRY_VERIFY(undo->property("enabled").toBool());
        QMetaObject::invokeMethod(undo, "clicked");
        QTRY_COMPARE(w.capValue(0x0d), QString("0.60"));
        auto *redo = w.item("redoTravel");
        QTRY_VERIFY(redo->property("enabled").toBool());
        QMetaObject::invokeMethod(redo, "clicked");
        QTRY_COMPARE(w.capValue(0x0d), QString("0.42"));
        QMetaObject::invokeMethod(undo, "clicked");
        QTRY_COMPARE(w.capValue(0x0d), QString("0.60"));

        // Another tab: same selection, the drawing shows that tab's labels.
        w.page->setProperty("tab", 0);
        QCOMPARE(w.item("actionTab")->property("selection").toList().size(), 2);
        QTRY_COMPARE(w.cap(0x0d), QString("F12"));
        // All / Invert / None.
        QMetaObject::invokeMethod(w.page, "invert");
        QCOMPARE(w.view->property("selectedKeys").toList().size(), w.backend.layout().size() - 2);
        QMetaObject::invokeMethod(w.page, "select", Q_ARG(QVariant, QVariantList{}));
        QCOMPARE(w.view->property("selectedKeys").toList().size(), 0);

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // Dragging a travel slider: the box follows the handle, the board gets the value on release.
    void mmSliderShowsTheValueWhileDragging()
    {
        KeysWindow w;
        QVERIFY(w.open());
        w.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(w.window));
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        w.page->setProperty("tab", 1);
        w.click(0x0d);
        auto *bar = w.item("actuationSliderBar");
        auto *field = w.item("actuationSliderField");
        QTRY_VERIFY(bar->isVisible() && bar->width() > 50);
        QCOMPARE(field->property("text").toString(), QString("0.60"));
        QTest::qWait(100);  // layouts settle on the next frame

        const QPointF left = bar->mapToScene(QPointF(bar->width() * 0.2, bar->height() / 2));
        const QPointF right = bar->mapToScene(QPointF(bar->width() * 0.8, bar->height() / 2));
        QTest::mousePress(w.window, Qt::LeftButton, Qt::NoModifier, left.toPoint());
        QTest::mouseMove(w.window, ((left + right) / 2).toPoint());
        QTest::mouseMove(w.window, right.toPoint());
        QTRY_VERIFY(bar->property("pressed").toBool());
        const QString dragged = field->property("text").toString();
        QVERIFY2(dragged != "0.60" && dragged.toDouble() > 2, qPrintable(dragged));
        QCOMPARE(dragged, QString::number(bar->property("value").toDouble(), 'f', 2));
        QTest::qWait(100);
        QCOMPARE(w.board.writesOf(0x13, 0x00), 0);  // nothing sent while dragging

        QTest::mouseRelease(w.window, Qt::LeftButton, Qt::NoModifier, right.toPoint());
        QTRY_COMPARE(w.board.writesOf(0x13, 0x00), 1);
        QTRY_COMPARE(w.capValue(0x0d), dragged);
        QCOMPARE(field->property("text").toString(), dragged);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // A typed value + Enter is one change: one write, and one Undo puts the old value back.
    void mmSliderTypedValueIsOneUndoStep()
    {
        KeysWindow w;
        QVERIFY(w.open());
        w.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(w.window));
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        w.page->setProperty("tab", 1);
        w.click(0x0d);
        auto *field = w.item("actuationSliderField");
        QTRY_VERIFY(field->isVisible());
        QCOMPARE(field->property("text").toString(), QString("0.60"));

        field->forceActiveFocus();
        QTRY_VERIFY(field->hasActiveFocus());
        QMetaObject::invokeMethod(field, "selectAll");
        for (const char c : {'1', '.', '5'})
            QTest::keyClick(w.window, c);
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_COMPARE(w.capValue(0x0d), QString("1.50"));
        QTest::qWait(200);  // a second, duplicate change would land by now
        QCOMPARE(w.board.writesOf(0x13, 0x00), 1);

        QMetaObject::invokeMethod(w.item("undoTravel"), "clicked");
        QTRY_COMPARE(w.capValue(0x0d), QString("0.60"));
        QVERIFY(!w.backend.canUndoTravel());
        QMetaObject::invokeMethod(w.item("redoTravel"), "clicked");
        QTRY_COMPARE(w.capValue(0x0d), QString("1.50"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // A plain click on the only selected key clears it; on one of several, it keeps only that one.
    void keysPageClickOnASelectedKeyDeselects()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        auto selection = [&] { return w.page->property("selection").toList(); };
        w.click(0x62);
        QCOMPARE(selection().size(), 1);
        w.click(0x62);
        QVERIFY(selection().isEmpty());
        w.click(0x62);
        w.click(0x63, Qt::ControlModifier);
        w.click(0x63);
        QCOMPARE(selection(), QVariantList{0x63});
    }

    // In a tall window the Action cards stay right under the keyboard, not centred in the room left.
    void actionTabSitsUnderTheKeyboard()
    {
        KeysWindow w;
        QVERIFY(w.open());
        w.window->resize(1900, 1300);
        w.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(w.window));
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        w.click(0x62);
        auto *tab = w.item("actionTab");
        auto *label = w.item("currentAction");
        QTRY_VERIFY(label->isVisible() && tab->height() > 300);
        QTest::qWait(300);
        QVERIFY2(label->mapToItem(tab, QPointF(0, 0)).y() < 60, qPrintable(QString::number(label->mapToItem(tab, QPointF(0, 0)).y())));
    }

    void keysPageSelectsWithABox()
    {
        KeysWindow w;
        QVERIFY(w.open());
        w.window->resize(1200, 1000);
        w.window->show();
        QVERIFY(QTest::qWaitForWindowExposed(w.window));
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.travelReady() && w.backend.advancedReady());
        QTRY_COMPARE(w.cap(0x01), QString("Esc"));

        auto keyRect = [&](int id) {
            auto *k = findItem(w.view, "key_" + QByteArray::number(id));
            return k->mapRectToScene(QRectF(0, 0, k->width(), k->height()));
        };
        auto centre = [&](int id) { return keyRect(id).center().toPoint(); };
        auto selection = [&] {
            QSet<int> s;
            for (const auto &v : w.page->property("selection").toList())
                s.insert(v.toInt());
            return s;
        };
        // Every key the box from one point to another touches, from the drawn caps.
        auto touched = [&](QPoint a, QPoint b) {
            const QRectF box = QRectF(a, b).normalized();
            QSet<int> s;
            for (const auto &k : w.backend.layout()) {
                const int id = k.toMap().value("id").toInt();
                const QRectF r = keyRect(id);  // a flat box still touches (QRectF::intersects says no)
                if (r.left() < box.right() && box.left() < r.right() && r.top() < box.bottom() && box.top() < r.bottom())
                    s.insert(id);
            }
            return s;
        };
        auto drag = [&](QPoint a, QPoint b, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QTest::mousePress(w.window, Qt::LeftButton, mods, a);
            QTest::mouseMove(w.window, (a + b) / 2);
            QTest::mouseMove(w.window, b);
            QTest::mouseRelease(w.window, Qt::LeftButton, mods, b);
        };

        // Esc to F12: the whole top row, and only it.
        const QSet<int> topRow = touched(centre(0x01), centre(0x0d));
        QVERIFY(topRow.size() >= 13 && topRow.contains(0x01) && topRow.contains(0x0d));
        drag(centre(0x01), centre(0x0d));
        QCOMPARE(selection(), topRow);
        QVERIFY(!findItem(w.window->contentItem(), "selectionBox")->isVisible());

        // A plain box replaces the selection; Ctrl+drag adds to it.
        const QPoint a = centre(0x01) + QPoint(0, int(keyRect(0x01).height() * 1.8));  // a row down
        const QPoint b = a + QPoint(int(keyRect(0x01).width() * 2.5), 0);
        const QSet<int> second = touched(a, b);
        QVERIFY(!second.isEmpty() && !second.intersects(topRow));
        drag(a, b);
        QCOMPARE(selection(), second);
        drag(centre(0x01), centre(0x0d), Qt::ControlModifier);
        QCOMPARE(selection(), second | topRow);

        // A press that barely moves is still a click: only that key.
        QTest::mousePress(w.window, Qt::LeftButton, Qt::NoModifier, centre(0x0d));
        QTest::mouseMove(w.window, centre(0x0d) + QPoint(2, 1));
        QTest::mouseRelease(w.window, Qt::LeftButton, Qt::NoModifier, centre(0x0d) + QPoint(2, 1));
        QCOMPARE(selection(), QSet<int>{0x0d});
        // Ctrl+click still adds one key.
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ControlModifier, centre(0x01));
        QCOMPARE(selection(), (QSet<int>{0x0d, 0x01}));

        // A drag may start in the margin around the keyboard and selects the keys it crosses.
        const QRectF top = keyRect(0x01);
        const QPoint outside(int(top.center().x()), int(w.view->mapToScene(QPointF(0, 0)).y()) - 8);  // above Esc, off the plate
        QVERIFY(!w.view->contains(w.view->mapFromScene(outside)));
        const QPoint end = centre(0x0d);
        const QSet<int> fromMargin = touched(outside, end);
        QVERIFY(fromMargin.contains(0x01) && fromMargin.contains(0x0d));
        drag(outside, end);
        QCOMPARE(selection(), fromMargin);
        QVERIFY(!findItem(w.window->contentItem(), "selectionBox")->isVisible());
        // A plain click in the margin selects nothing, even over a selection.
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::NoModifier, outside);
        QCOMPARE(selection(), fromMargin);

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void macroMouseAndUnknownStepsAreKept()
    {
        // On the board: "ms" = a left click (akko-capture13.txt mark 7), then a step kind we
        // don't know (40/c0). The page gets each step's kind; saving under another name keeps them.
        FakeBoard board;
        board.keyboard.macros = {0x04, 0x00, 0x13, 0x00, 0x02, 0x6d, 0x73, 0x20, 0x00, 0x3e, 0x01, 0xa0,
                                 0x00, 0x05, 0x01, 0x40, 0x00, 0x05, 0x09, 0xc0, 0x00, 0x01, 0x09};
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.macrosReady());
        auto record = b.macros()[0].toMap();
        const auto steps = record.value("steps").toList();
        QCOMPARE(steps[0].toMap().value("kind").toInt(), 0x20);
        QCOMPARE(steps[0].toMap().value("usage").toInt(), 1);
        QCOMPARE(steps[2].toMap().value("kind").toInt(), 0x40);
        QCOMPARE(b.macroLimits().value("mouseStep").toInt(), 0x20);
        const auto before = board.keyboard.macros;
        record["name"] = "mt";
        QVERIFY(b.saveMacro(0, record));
        QTRY_COMPARE(b.macros()[0].toMap().value("name").toString(), QString("mt"));
        std::lock_guard lock(board.mutex);
        auto want = before;
        want[6] = 0x74;
        QVERIFY(board.keyboard.macros == want);
    }

    void macrosPageRecordsSavesAndBinds()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.keymapReady() && w.backend.macrosReady());
        w.window->setProperty("page", PageMacros);
        auto *page = w.item("macrosPage");
        QVERIFY(page);
        auto call = [&](const char *fn, QVariantList args = {}) {
            QVariant r;
            switch (args.size()) {
            case 0: QMetaObject::invokeMethod(page, fn, Q_RETURN_ARG(QVariant, r)); break;
            case 1: QMetaObject::invokeMethod(page, fn, Q_RETURN_ARG(QVariant, r), Q_ARG(QVariant, args[0])); break;
            case 3:
                QMetaObject::invokeMethod(page, fn, Q_RETURN_ARG(QVariant, r), Q_ARG(QVariant, args[0]),
                                          Q_ARG(QVariant, args[1]), Q_ARG(QVariant, args[2]));
                break;
            }
            return r;
        };
        auto need = [&](const char *name) {
            auto *i = w.item(name);
            if (!i)
                qFatal("no item %s", name);
            return i;
        };
        auto steps = [&] { return page->property("draft").toMap().value("steps").toList(); };
        auto save = need("saveMacro");
        QVERIFY(save);

        // Recording: Shift held around A, with the real delays; a release that started before
        // Record and keys with no HID usage are left out. Scan codes are XKB (evdev + 8).
        call("startRecording");
        call("recordEvent", {false, 30 + 8, 900.0});   // A released, pressed before Record
        call("recordEvent", {true, 42 + 8, 1000.0});   // Shift
        call("recordEvent", {true, 30 + 8, 1120.0});   // A
        call("recordEvent", {true, 84 + 8, 1130.0});   // no key
        call("recordEvent", {false, 30 + 8, 1200.0});
        call("recordEvent", {false, 42 + 8, 1260.0});
        // While recording the list shows the newest step first; the draft stays in time order.
        auto *rows = w.window->findChild<QObject *>("macroStepRows");
        QVERIFY(rows);
        auto row = [&](int i) {
            QQuickItem *r = nullptr;
            QMetaObject::invokeMethod(rows, "itemAt", Q_RETURN_ARG(QQuickItem *, r), Q_ARG(int, i));
            return r;
        };
        QTRY_VERIFY(row(0));
        QCOMPARE(row(0)->property("step").toInt(), 3);
        QCOMPARE(row(0)->property("modelData").toMap().value("usage").toInt(), 0xe1);
        QCOMPARE(row(0)->property("modelData").toMap().value("press").toBool(), false);
        QCOMPARE(steps()[0].toMap().value("press").toBool(), true);
        call("stopRecording");
        QTRY_COMPARE(row(0)->property("step").toInt(), 0);
        QCOMPARE(row(0)->property("modelData").toMap().value("press").toBool(), true);
        call("recordEvent", {true, 30 + 8, 1300.0});   // after Stop
        QCOMPARE(steps().size(), 4);
        // A key still held at Stop gets its release.
        call("startRecording");
        call("recordEvent", {true, 48 + 8, 1400.0});   // B, held
        call("stopRecording");
        QCOMPARE(steps().size(), 6);
        QCOMPARE(steps()[5].toMap().value("usage").toInt(), 0x05);
        QCOMPARE(steps()[5].toMap().value("press").toBool(), false);
        // Changing a step's key changes its release too; then back to A, then the take removed.
        call("changeStep", {4, 0x06, 0});
        QCOMPARE(steps()[4].toMap().value("usage").toInt(), 0x06);
        QCOMPARE(steps()[5].toMap().value("usage").toInt(), 0x06);
        call("changeStep", {2, 0x07, 0});   // A's release: its press follows
        QCOMPARE(steps()[1].toMap().value("usage").toInt(), 0x07);
        QCOMPARE(steps()[2].toMap().value("usage").toInt(), 0x07);
        QCOMPARE(steps()[0].toMap().value("usage").toInt(), 0xe1);
        call("changeStep", {1, 0x04, 0});
        QMetaObject::invokeMethod(page, "removeStep", Q_ARG(QVariant, 5));
        QMetaObject::invokeMethod(page, "removeStep", Q_ARG(QVariant, 4));
        QCOMPARE(steps().size(), 4);
        QCOMPARE(steps()[0].toMap().value("usage").toInt(), 0xe1);
        QCOMPARE(steps()[0].toMap().value("delay").toInt(), 120);
        QCOMPARE(steps()[1].toMap().value("delay").toInt(), 80);
        QCOMPARE(steps()[2].toMap().value("press").toBool(), false);

        // Save waits for a name the board takes.
        QVERIFY(!save->property("enabled").toBool());
        call("setName", {"a"});
        QVERIFY(!save->property("enabled").toBool());
        call("setName", {"ab"});
        QVERIFY(save->property("enabled").toBool());
        // "New macro" closes the open form; opening it again brings the unsaved draft back.
        QMetaObject::invokeMethod(need("newMacro"), "clicked");
        QVERIFY(!page->property("editing").toBool());
        QMetaObject::invokeMethod(need("newMacro"), "clicked");
        QVERIFY(page->property("editing").toBool());
        QCOMPARE(steps().size(), 4);
        QCOMPARE(page->property("draft").toMap().value("name").toString(), QString("ab"));
        QMetaObject::invokeMethod(save, "clicked");
        QVERIFY(!save->property("enabled").toBool());  // until the save is read back
        QMetaObject::invokeMethod(save, "clicked");      // ignored
        QTRY_COMPARE(w.backend.macros().size(), 1);
        QTest::qWait(50);
        QCOMPARE(w.backend.macros().size(), 1);
        // The new macro is selected and shows the read-back: nothing left to save.
        QTRY_COMPARE(page->property("index").toInt(), 0);
        QVERIFY(!page->property("dirty").toBool());
        const auto saved = w.backend.macros()[0].toMap().value("steps").toList();
        QCOMPARE(saved[1].toMap().value("delay").toInt(), 80);
        QCOMPARE(saved[3].toMap().value("delay").toInt(), 1);
        QCOMPARE(need("macroStorageLabel")->property("text").toString(), QString("23 / 4096 bytes used"));

        // Standard delay: every step waits 50 ms; selecting the macro again puts the board's delays back.
        page->setProperty("standard", true);
        QVERIFY(page->property("dirty").toBool());
        QCOMPARE(page->property("record").toMap().value("steps").toList()[1].toMap().value("delay").toInt(), 50);
        call("select", {0});
        QVERIFY(!page->property("dirty").toBool());
        QVERIFY(!page->property("standard").toBool());
        // A re-read (window focus) keeps an edited draft.
        call("addKey", {0x05});
        QCOMPARE(steps().size(), 6);
        // A left click is added by hand, and named so.
        call("addClick");
        QCOMPARE(steps().size(), 8);
        QCOMPARE(steps()[6].toMap().value("kind").toInt(), 0x20);
        QCOMPARE(call("stepName", {steps()[7]}).toString(), QString("Left click"));
        QCOMPARE(call("stepName", {steps()[4]}).toString(), QString("B"));
        // "Add a step" offers every mouse button the Action tab offers, first, as 20/a0 steps.
        const auto addable = page->property("addable").toList();
        const auto addableNames = page->property("addableNames").toStringList();
        const QStringList mouse{"Left click", "Right click", "Middle click", "Back (mouse)", "Forward (mouse)"};
        QCOMPARE(addableNames.mid(0, 5), mouse);
        for (int b = 0; b < 5; ++b) {
            QCOMPARE(addable[b].toMap().value("kind").toInt(), 0x20);
            QCOMPARE(addable[b].toMap().value("usage").toInt(), b + 1);
        }
        QCOMPARE(addable[5].toMap().value("kind").toInt(), 0x00);
        QCOMPARE(call("stepName", {QVariantMap{{"kind", 0x20}, {"usage", 4}, {"press", true}}}).toString(),
                 QString("Back (mouse)"));
        page->setProperty("draft", QVariantMap{{"name", "ab"}, {"steps", steps().mid(0, 6)}});
        w.backend.refresh();
        QTest::qWait(100);
        QCOMPARE(steps().size(), 6);
        // Clear empties the steps and keeps the name.
        QMetaObject::invokeMethod(need("clearMacro"), "clicked");
        QCOMPARE(steps().size(), 0);
        QCOMPARE(page->property("draft").toMap().value("name").toString(), QString("ab"));
        QVERIFY(!need("clearMacro")->property("enabled").toBool());
        // Recording again adds to the steps there: a key added by hand, then a recorded take.
        call("addKey", {0x05});
        call("startRecording");
        call("recordEvent", {true, 30 + 8, 5000.0});
        call("recordEvent", {false, 30 + 8, 5040.0});
        call("stopRecording");
        call("startRecording");
        call("recordEvent", {true, 31 + 8, 9000.0});
        call("recordEvent", {false, 31 + 8, 9030.0});
        call("stopRecording");
        QCOMPARE(steps().size(), 6);
        QCOMPARE(steps()[0].toMap().value("usage").toInt(), 0x05);
        QCOMPARE(steps()[1].toMap().value("delay").toInt(), 50);   // before the first take
        QCOMPARE(steps()[2].toMap().value("usage").toInt(), 0x04);
        QCOMPARE(steps()[2].toMap().value("delay").toInt(), 40);
        QCOMPARE(steps()[3].toMap().value("delay").toInt(), 50);   // before the second take
        QCOMPARE(steps()[4].toMap().value("usage").toInt(), 0x16);
        QCOMPARE(steps()[4].toMap().value("delay").toInt(), 30);
        // Dragging the first row by its handle to under the third: the rows between slide up
        // and an outlined slot marks where it lands.
        QTRY_COMPARE(row(0)->property("step").toInt(), 0);
        QTRY_VERIFY(row(2)->y() > row(1)->y() && row(1)->y() > row(0)->y());   // laid out
        auto *handle = findItem(row(0), "stepHandle");
        QVERIFY(handle);
        const QPoint from = handle->mapToScene(QPointF(handle->width() / 2, handle->height() / 2)).toPoint();
        const QPoint to(from.x(), qRound(row(2)->mapToScene(QPointF(0, row(2)->height() * 0.8)).y()));
        QTest::mousePress(w.window, Qt::LeftButton, {}, from);
        for (int i = 1; i <= 5; ++i)
            QTest::mouseMove(w.window, from + (to - from) * i / 5);
        QCOMPARE(page->property("dropGap").toInt(), 3);
        QVERIFY(findItem(row(0), "dropSlot")->isVisible());
        QCOMPARE(page->property("dropTarget").toInt(), 2);
        QTRY_VERIFY(row(2)->property("shift").toDouble() < 0);
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, to);
        QCOMPARE(page->property("dragFrom").toInt(), -1);
        QCOMPARE(steps().size(), 6);
        QCOMPARE(steps()[0].toMap().value("press").toBool(), false);   // 05 release
        QCOMPARE(steps()[1].toMap().value("usage").toInt(), 0x04);
        QCOMPARE(steps()[2].toMap().value("usage").toInt(), 0x05);
        QCOMPARE(steps()[2].toMap().value("press").toBool(), true);
        // While recording the rows are newest first: a row moved on screen moves the other way.
        page->setProperty("newestFirst", true);
        QMetaObject::invokeMethod(page, "moveRow", Q_ARG(QVariant, 0), Q_ARG(QVariant, 1));   // the last step goes one up
        QCOMPARE(steps()[4].toMap().value("press").toBool(), false);
        QCOMPARE(steps()[5].toMap().value("press").toBool(), true);
        page->setProperty("newestFirst", false);
        call("select", {0});

        // Bound to Insert, played three times: the drawing and the Keys page name it.
        w.window->setProperty("page", PageKeys);
        w.click(0x62);
        QMetaObject::invokeMethod(need("actionTab"), "assign", Q_ARG(QVariant, w.backend.macroCode(0, "times", 3)));
        QTRY_COMPARE(w.cap(0x62), QString("ab"));
        QCOMPARE(need("currentAction")->property("text").toString(), QString("Macro: ab ×3"));
        // The picker opens on Macros with that loop mode and count.
        QTRY_COMPARE(need("macroCount")->property("value").toInt(), 3);
        QVERIFY(need("macroCount")->isVisible());

        // Deleting it unbinds the key.
        w.window->setProperty("page", PageMacros);
        QCOMPARE(w.window->findChild<QObject *>("deleteMacroDialog")->property("bound").toInt(), 1);
        call("remove");
        QTRY_COMPARE(w.backend.macros().size(), 0);
        QTRY_COMPARE(w.backend.keymap()[0].toMap().value("98").toMap().value("code").toString(), w.backend.unboundCode());
        QCOMPARE(page->property("index").toInt(), -1);

        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // ---- fitting the window ----------------------------------------------------
    void pagesFitTheDefaultWindow_data()
    {
        QTest::addColumn<QString>("language");
        QTest::addColumn<QSize>("size");  // empty: the default window
        QTest::addColumn<QString>("model");  // the board's model id
        const QString v2 = "tac75he-v2", v1 = "tac75he-v1";
        QTest::newRow("en") << "en" << QSize() << v2;
        QTest::newRow("fr") << "fr" << QSize() << v2;
        // Half of a 1920×1080 desktop, as a tiling window manager makes it.
        QTest::newRow("en, half width") << "en" << QSize(960, 1030) << v2;
        QTest::newRow("fr, half width") << "fr" << QSize(960, 1030) << v2;
        // A third of it: the narrowest a tiling window manager usually makes a window.
        QTest::newRow("en, third width") << "en" << QSize(640, 1030) << v2;
        QTest::newRow("fr, third width") << "fr" << QSize(640, 1030) << v2;
        // A tiled window on a 1440p screen at 125 %: short, and too narrow for the Advanced
        // picker beside its column.
        QTest::newRow("en, short") << "en" << QSize(1028, 574) << v2;
        QTest::newRow("fr, short") << "fr" << QSize(1028, 574) << v2;
        // The v1: other effects, four profiles' worth of chips, its own Lighting rows.
        QTest::newRow("en, v1") << "en" << QSize() << v1;
        QTest::newRow("fr, v1") << "fr" << QSize() << v1;
        QTest::newRow("fr, v1, third width") << "fr" << QSize(640, 1030) << v1;
        QTest::newRow("fr, v1, short") << "fr" << QSize(1028, 574) << v1;
    }

    // At the default window size, and at half a 1080p desktop, with 12 px text (Omarchy's small
    // text size), every page shows all of itself without scrolling. Only growing lists scroll, in their own boxes.
    // In every state walked, no two visible controls overlap and filled buttons keep the rules'
    // gap (docs/ui-rules.md, controlProblems).
    void pagesFitTheDefaultWindow()
    {
        QFETCH(QString, language);
        QFETCH(QSize, size);
        QFETCH(QString, model);
        KeysWindow w;
        {
            std::lock_guard lock(w.board.mutex);
            w.board.model = findModel(model.toStdString());
        }
        w.backend.reload();
        QFont small("Sans");
        small.setPixelSize(12);
        w.ui.setBase(small, 1);
        {
            QFile file(w.dir.filePath("language"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(language.toUtf8());
        }
        QTRY_COMPARE(w.translator.language(), language);
        qGuiApp->installTranslator(&w.translator);
        auto cleanup = qScopeGuard([&] { qGuiApp->removeTranslator(&w.translator); });
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.modelId() == model && w.backend.ready() && w.backend.macrosReady() && w.backend.colorsReady());
        QCOMPARE(w.window->width(), 1234);
        QCOMPARE(w.window->height(), 789);
        if (size.isValid())
            w.window->resize(size);

        QStringList problems;
        auto check = [&](const QString &state, const QStringList &scrolls = {}) {
            QTest::qWait(60);  // layouts settle on the next frame
            for (const auto &p : overflows(w.window->contentItem(), w.window->contentItem(), scrolls))
                problems << state + ": " + p;
            for (const auto &p : controlProblems(w.window->contentItem(), w.ui.unit()))
                problems << state + ": " + p;
        };
        auto call = [](QObject *o, const char *method, const QVariant &arg) {
            QVariant r;
            QMetaObject::invokeMethod(o, method, Q_RETURN_ARG(QVariant, r), Q_ARG(QVariant, arg));
        };
        const QStringList picker{"pickerItems", "advancedListBox"};
        QVariant keys;
        QMetaObject::invokeMethod(w.page, "allKeys", Q_RETURN_ARG(QVariant, keys));
        const auto someKey = keys.toList().value(40);
        const QVariantList threeKeys{keys.toList().value(40), keys.toList().value(41), keys.toList().value(42)};

        // Keys: each tab with nothing selected, then with one key and three keys selected.
        for (int tab = 0; tab < 3; ++tab) {
            w.page->setProperty("tab", tab);
            call(w.page, "select", QVariantList{});
            check(QString("keys tab %1").arg(tab), picker);
            call(w.page, "select", threeKeys);
            check(QString("keys tab %1, three keys").arg(tab), picker);
            call(w.page, "select", QVariantList{someKey});
            check(QString("keys tab %1, one key").arg(tab), picker);
        }
        // Advanced: each editor; Mod-Tap and Toggle with the action picker open too.
        auto *advanced = w.item("advancedTab");
        w.page->setProperty("tab", 2);
        const auto types = w.backend.features().value("advancedTypes").toList();
        for (const char *type : {"modTap", "toggle", "release", "multiPoint", "dks", "socd"}) {
            if (!types.contains(QString(type)))
                continue;
            call(advanced, "chooseType", QString(type));
            advanced->setProperty("slot", -1);
            check(QString("advanced %1").arg(type), picker);
        }
        // Save stays in reach: beside the picker, or back in the column after Back or a pick.
        auto *save = w.item("saveAdvanced");
        for (const auto &[type, slot] : {std::pair{"modTap", 0}, {"toggle", 0}, {"release", 0}, {"multiPoint", 10}, {"dks", 20}}) {
            if (!types.contains(QString(type)))
                continue;
            call(advanced, "chooseType", QString(type));
            advanced->setProperty("slot", slot);
            check(QString("advanced %1, picker").arg(type), picker);
            if (save->isVisible())
                continue;
            QMetaObject::invokeMethod(w.item("pickerBack"), "clicked");
            if (!save->isVisible())
                problems << QString("advanced %1: no Save after Back").arg(type);
            advanced->setProperty("slot", slot);
            QMetaObject::invokeMethod(w.item("advancedPicker"), "picked", Q_ARG(QString, "00 00 00 04"));
            check(QString("advanced %1, picked").arg(type), picker);
            if (!save->isVisible())
                problems << QString("advanced %1: no Save after picking").arg(type);
        }
        advanced->setProperty("slot", -1);

        // Macros, with a long macro: its steps scroll in their box.
        w.window->setProperty("page", PageMacros);
        check("macros");
        auto *macros = w.item("macrosPage");
        call(macros, "select", -1);
        // A list that fits shows no scrollbar; a long one does.
        auto scrollBar = [&](const char *list) -> QQuickItem * {
            for (auto *bar : w.item(list)->findChildren<QQuickItem *>())
                if (bar->inherits("QQuickScrollBar") && bar->property("orientation").toInt() == Qt::Vertical)
                    return bar;
            return nullptr;
        };
        auto scrolls = [&](const char *list) {
            auto *bar = scrollBar(list);
            QTest::qWait(60);
            return bar->isVisible() && bar->property("size").toReal() < 1.0;
        };
        for (int usage = 4; usage < 6; ++usage)
            call(macros, "addKey", usage);
        QVERIFY(!scrolls("macroSteps"));
        QVERIFY(!scrolls("macroList"));
        for (int usage = 6; usage < 20; ++usage)
            call(macros, "addKey", usage);
        check("macros, 32 steps", {"macroSteps"});
        QVERIFY(scrolls("macroSteps"));

        w.show("lightingPage");
        check("lighting");
        call(w.item("lightingPage"), "select", threeKeys);
        check("lighting, three keys");
        call(w.item("lightingPage"), "select", QVariantList{});
        w.mural.setOn(true);  // the Visualiser effect, not hearing yet: the warning shows
        check("lighting, visualiser, no sound");
        w.item("lightingPage")->setProperty("colorTab", 1);  // the picker on the background's colour
        check("lighting, visualiser, background colour");
        w.item("lightingPage")->setProperty("colorTab", 0);
        w.show("muralPage");
        check("mural");
        w.mural.setOn(false);
        w.window->setProperty("page", PageSettings);
        check("settings");
        QMetaObject::invokeMethod(w.item("openCalibrationButton"), "clicked");
        QTest::qWait(400);  // the push transition
        w.backend.startCalibration();
        check("calibration");
        w.backend.finishCalibration();

        QVERIFY2(problems.isEmpty(), qPrintable(problems.join("\n")));
    }

    // Unplugging shows "not connected" from the udev removal alone: no read, no write.
    void hotplugNoticesUnplug()
    {
        QVERIFY(HotplugWatch::isKeyboardDevpath(
            "/devices/pci0000:00/0000:00:14.0/usb1/1-2/1-2:1.2/0003:38EE:0016.0007/hidraw/hidraw2"));
        QVERIFY(!HotplugWatch::isKeyboardDevpath(
            "/devices/pci0000:00/0000:00:14.0/usb1/1-3/1-3:1.0/0003:046D:C52B.0002/hidraw/hidraw3"));
        QVERIFY(!HotplugWatch::isKeyboardDevpath(nullptr));

        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setHotplugWatched(true);
        QTRY_VERIFY(b.connected());
        const int sessions = board.sessions;
        const auto sent = [&] { std::lock_guard lock(board.mutex); return board.written.size(); }();
        b.keyboardRemoved("/dev/hidraw0");  // another of its interfaces: the vendor node's own event decides
        QVERIFY(b.connected());
        {
            std::lock_guard lock(board.mutex);
            board.failWith = "keyboard not found (is it plugged in?)";  // unplugged
        }
        b.keyboardRemoved("/dev/hidraw-test");
        QVERIFY(!b.connected());
        QCOMPARE(b.errorKind(), QString("notFound"));
        QTest::qWait(200);
        QCOMPARE(int(board.sessions), sessions);  // nothing was opened to find out
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.written.size(), sent);
            board.failWith.clear();  // plugged back in
        }
        b.keyboardAdded();
        QTRY_VERIFY(b.connected());
    }

    // The board's node went away and came back while the app still looked connected (a missed
    // unplug, re-enumeration after suspend): the listener used to stay closed for good, so Fn
    // brightness changes never showed again. It's now reopened by the read its loss triggers.
    void brightnessReportsSurviveANewNode()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        std::vector<int> writeEnds;  // one pipe per open(), like a node per plug-in
        auto cleanup = qScopeGuard([&] { for (int fd : writeEnds) ::close(fd); });
        ReportListener listener;
        listener.setOpener([&] {
            int fds[2];
            if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0)
                return -1;
            writeEnds.push_back(fds[1]);
            return fds[0];
        });
        b.setReportListener(&listener);
        QTRY_VERIFY(b.ready());
        QVERIFY(listener.listening());
        const std::size_t opened = writeEnds.size();
        auto report = [](int value) {
            std::vector<std::uint8_t> r(akko::kReportLen, 0);
            r[0] = akko::kReportId;
            r[1] = 0xfe, r[2] = 0x0b, r[3] = 0x02, r[4] = std::uint8_t(value);
            r[akko::kReportLen - 1] = akko::checksum(std::span(r).subspan(1));
            return r;
        };
        const int first = b.brightness() == 5 ? 10 : 5;
        auto r = report(first);
        QCOMPARE(::write(writeEnds.back(), r.data(), r.size()), ssize_t(r.size()));
        QTRY_COMPARE(b.brightness(), first);

        const int sessions = board.sessions;
        ::close(writeEnds.back());  // the node goes; the board is still there, as a new node
        writeEnds.pop_back();
        QTRY_VERIFY(board.sessions > sessions);  // the loss made the app read the board
        QTRY_VERIFY(listener.listening());
        QVERIFY(b.connected());
        QCOMPARE(writeEnds.size(), opened);  // a new pipe replaced the closed one
        const int second = first == 5 ? 15 : 5;
        r = report(second);
        QCOMPARE(::write(writeEnds.back(), r.data(), r.size()), ssize_t(r.size()));
        QTRY_COMPARE(b.brightness(), second);
    }

    // Effect keys: a key bound to consumer usage 07 + effect switches to that effect, heard on the
    // consumer node (read-only) and set as the Lighting page does; Visualiser starts the Mural.
    void effectKeysSwitchTheEffect()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        FakeAudio audio;
        MuralController mural(b, dir.filePath("settings.ini"), audio.factory());
        int writeEnd = -1;
        auto cleanup = qScopeGuard([&] { if (writeEnd >= 0) ::close(writeEnd); });
        EffectKeyListener listener;
        listener.setOpener([&] {
            int fds[2];
            if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0)
                return -1;
            writeEnd = fds[1];
            return fds[0];
        });
        connect(&listener, &EffectKeyListener::effectKeyPressed, &mural, &MuralController::selectEffect);
        QSignalSpy pressed(&listener, &EffectKeyListener::effectKeyPressed);
        b.setEffectKeyListener(&listener);
        QTRY_VERIFY(b.ready());
        QVERIFY(listener.listening());
        auto send = [&](std::initializer_list<std::uint8_t> bytes) {
            std::vector<std::uint8_t> r(bytes);
            r.resize(64);  // one read per report, as hidraw gives them (a pipe would run them together)
            QCOMPARE(::write(writeEnd, r.data(), r.size()), ssize_t(r.size()));
        };

        QCOMPARE(b.effectKeyCode(2), QString("02 00 00 09"));
        QCOMPARE(b.effectKeyCode(20), QString("02 00 00 1b"));
        QCOMPARE(b.effectKeyCode(21), QString());
        QCOMPARE(b.actionInfo("02 00 00 09").value("effect").toInt(), 2);
        QVERIFY(!b.actionInfo("02 00 00 e9").contains("effect"));  // volume up

        QVERIFY(b.effect() != 5);
        const int effectWrites = board.writesOf(0x04, 0x02);
        send({0x04, 0x0c, 0x00});  // Walking in the rain pressed
        send({0x04, 0x0c, 0x00});  // still held: not a second press
        send({0x04, 0x00, 0x00});  // released
        send({0x04, 0xe9, 0x00});  // volume up: not an effect key
        send({0x04, 0x00, 0x00});
        send({0x07, 0x09, 0x00, 0x00});  // another report: ignored
        QTRY_COMPARE(b.effect(), 5);
        QCOMPARE(pressed.count(), 1);
        QCOMPARE(board.writesOf(0x04, 0x02), effectWrites + 1);

        send({0x04, 0x1b, 0x00});  // Visualiser
        QTRY_VERIFY(mural.on());
        send({0x04, 0x00, 0x00});
        send({0x04, 0x07, 0x00});  // Off: a board effect, so the visualiser stops
        QTRY_VERIFY(!mural.on());
        QTRY_COMPARE(b.effect(), 0);
        QCOMPARE(pressed.count(), 3);

        ::close(writeEnd);  // like an unplug: the listener lets go until the next read
        writeEnd = -1;
        QTRY_VERIFY(!listener.listening());
    }

    // ---- several keyboards ------------------------------------------------------
    // The keyboard choice: kept in the settings file, read at start, and a change reconnects at
    // once to the chosen model; anything unknown is ignored.
    void keyboardChoiceIsKeptAndReconnects()
    {
        FakeBoard board;
        board.model = findModel(kModelTac75heV1);  // the model picked below: a session finds it
        QTemporaryDir dir;
        const QString settings = dir.filePath("settings.ini");
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"), settings);
            QTRY_VERIFY(b.ready());
            QCOMPARE(b.keyboardChoice(), QString());
            QCOMPARE(board.wanted.front(), std::string());
            QSignalSpy changed(&b, &Backend::keyboardChoiceChanged);
            b.setKeyboardChoice("no-such-board");
            QCOMPARE(changed.count(), 0);
            const int sessions = board.sessions;
            b.setKeyboardChoice(QString::fromStdString(std::string(kModelTac75heV1)));
            QCOMPARE(changed.count(), 1);
            QTRY_VERIFY(board.sessions > sessions);  // at once, no retry wait
            QTRY_COMPARE(board.wanted.back(), std::string(kModelTac75heV1));
        }
        QCOMPARE(QSettings(settings, QSettings::IniFormat).value("keyboard/choice").toString(), QString("tac75he-v1"));
        board.wanted.clear();
        Backend again(fakeSessions(board), dir.filePath("state.json"), settings);
        QCOMPARE(again.keyboardChoice(), QString("tac75he-v1"));
        QTRY_VERIFY(again.ready());
        QCOMPARE(board.wanted.front(), std::string(kModelTac75heV1));  // from the very first read
        again.setKeyboardChoice("");
        QTRY_COMPARE(board.wanted.back(), std::string());
        QCOMPARE(QSettings(settings, QSettings::IniFormat).value("keyboard/choice").toString(), QString());
    }

    // Both keyboards plugged in: automatic talks to the first (v2), the choice picks the other,
    // and everything shown follows that board: its model, limits, and a fresh read.
    void bothPluggedInTheChoicePicks()
    {
        FakeBoard v2, v1;
        v1.model = findModel(kModelTac75heV1);
        v1.path = "/dev/hidraw-v1";
        QTemporaryDir dir;
        Backend b(twoBoards(v2, v1), dir.filePath("state.json"), dir.filePath("settings.ini"));
        b.setBoardFinder([] {
            return std::vector<FoundBoard>{{findModel(kModelTac75heV2), "/dev/hidraw-v2", {}, "usb-1"},
                                           {findModel(kModelTac75heV1), "/dev/hidraw-v1", {}, "usb-2"}};
        });
        QTRY_VERIFY(b.ready());
        QCOMPARE(b.modelId(), QString("tac75he-v2"));
        QCOMPARE(b.boardName(), QString("Akko TAC75 HE v2"));
        QCOMPARE(b.maxBrightness(), 20);
        QCOMPARE(b.layerNames(), QStringList({"Default", "Fn", "Fn1"}));
        const auto keyboards = b.keyboards();
        QCOMPARE(keyboards.size(), 2);
        for (const auto &k : keyboards)
            QVERIFY2(k.toMap().value("plugged").toBool(), qPrintable(k.toMap().value("id").toString()));
        b.changeTravel({QVariant(0x29)}, {{"actuation", 1.0}});
        QTRY_VERIFY(b.canUndoTravel());

        QSignalSpy model(&b, &Backend::modelChanged);
        b.setKeyboardChoice("tac75he-v1");
        QTRY_VERIFY(b.connected());
        QTRY_COMPARE(b.modelId(), QString("tac75he-v1"));
        QVERIFY(model.count() > 0);
        QCOMPARE(b.boardName(), QString("Akko TAC75 HE v1"));
        QCOMPARE(b.devicePath(), QString("/dev/hidraw-v1"));
        QCOMPARE(b.usbId(), QString("3151:502d"));
        QVERIFY(!b.canUndoTravel());  // another board: the history went
        QTRY_VERIFY(b.keymapReady());
        QCOMPARE(b.keymap().size(), 3);
        QVERIFY(b.keymap()[2].toMap().isEmpty());  // no Fn1 on the v1: not read
        b.setKeyboardChoice("");
        QTRY_COMPARE(b.modelId(), QString("tac75he-v2"));
    }

    // Only the v1 plugged in (opening any session finds it, as akko::chooseBoard falls back to the
    // first board): picking the v2 drops the v1 and shows the v2 as not found, nothing more is
    // sent to the v1; Automatic, or picking the v1, connects to it again.
    void choosingAnAbsentModelDropsTheBoard()
    {
        FakeBoard v1;
        v1.model = findModel(kModelTac75heV1);
        QTemporaryDir dir;
        Backend b(fakeSessions(v1), dir.filePath("state.json"), dir.filePath("settings.ini"));
        QTRY_VERIFY(b.connected());
        QCOMPARE(b.boardName(), QString("Akko TAC75 HE v1"));
        QCOMPARE(b.modelId(), QString("tac75he-v1"));

        b.setKeyboardChoice("tac75he-v2");
        QVERIFY(!b.connected());  // at once, before any batch
        QCOMPARE(b.boardName(), QString("Akko TAC75 HE v2"));
        QTRY_COMPARE(b.errorKind(), QString("notFound"));
        QVERIFY(!b.connected());
        QCOMPARE(b.boardName(), QString("Akko TAC75 HE v2"));
        QCOMPARE(b.modelId(), QString("tac75he-v2"));
        QCOMPARE(b.maxBrightness(), 20);  // the v2's pages, not the v1's
        std::size_t written, sessions;
        {
            std::lock_guard lock(v1.mutex);
            written = v1.written.size();
            sessions = v1.wanted.size();
        }
        b.setBrightness(2);
        QTRY_VERIFY(v1.wanted.size() > sessions);  // that batch ran, and found no v2
        QTest::qWait(100);
        {
            std::lock_guard lock(v1.mutex);
            QCOMPARE(v1.written.size(), written);
        }
        QVERIFY(!b.connected());

        b.setKeyboardChoice("");  // manual → Automatic
        QTRY_VERIFY(b.connected());
        QCOMPARE(b.boardName(), QString("Akko TAC75 HE v1"));
        QCOMPARE(b.modelId(), QString("tac75he-v1"));

        b.setKeyboardChoice("tac75he-v1");  // Automatic → manual, that board present
        QTRY_COMPARE(v1.wanted.back(), std::string(kModelTac75heV1));
        QTRY_VERIFY(b.connected());
        QCOMPARE(b.modelId(), QString("tac75he-v1"));

        b.setKeyboardChoice("tac75he-v2");  // manual → another manual
        QVERIFY(!b.connected());
        QTRY_COMPARE(b.errorKind(), QString("notFound"));
        b.setKeyboardChoice("tac75he-v1");
        QTRY_VERIFY(b.connected());
        QCOMPARE(b.boardName(), QString("Akko TAC75 HE v1"));
    }

    // The model's limits and what it lacks, in the backend: the v1's values, and refusals
    // without sending anything.
    void limitsFollowTheModel()
    {
        FakeBoard board;
        board.model = findModel(kModelTac75heV1);
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        QCOMPARE(b.maxBrightness(), 4);
        QCOMPARE(b.maxSpeed(), 4);
        QCOMPARE(b.maxProfileName(), 0);
        QCOMPARE(b.customEffect(), 13);
        QCOMPARE(b.effects().size(), 26);
        QCOMPARE(b.effects()[1].toMap().value("name").toString(), QString("Constant"));
        QCOMPARE(b.pollingRates(), QVariantList({125, 250, 500, 1000, 2000, 4000, 8000}));
        QCOMPARE(b.layerNames(), QStringList({"Default", "Fn"}));
        const auto f = b.features();
        QVERIFY(!f.value("profileNames").toBool());
        QVERIFY(!f.value("mural").toBool());
        QVERIFY(f.value("visualiser").toBool());
        QCOMPARE(f.value("visualiserBands").toInt(), 16);
        QVERIFY(f.value("layerReset").toBool());  // RongYuanBoard writes the factory tables back
        QCOMPARE(f.value("advancedTypes").toList(), QVariantList({"dks", "socd"}));
        QCOMPARE(f.value("actionKinds").toList(), QVariantList({"key", "mouse", "consumer", "macro", "lighting", "layer"}));
        QCOMPARE(f.value("baseSettings").toList(),
                 QVariantList({"pollingRate", "debounce", "wasdSwap", "antiMistouch", "rtStability", "idleSleepBt",
                               "idleSleep24g", "deepSleepBt", "deepSleep24g"}));
        const auto sent = [&] { std::lock_guard lock(board.mutex); return board.written.size(); }();
        QVERIFY(!b.renameProfile(1, "Work"));
        QVERIFY(!b.setKeyAction(2, 0x29, "00 00 00 04"));  // no Fn1 layer
        QVERIFY(!b.setPollingRate(333));
        b.setEffect(26);  // no such effect
        QTest::qWait(100);
        std::lock_guard lock(board.mutex);
        QCOMPARE(board.written.size(), sent);
    }

    // Profile files: they name their model, and a file for another keyboard is refused before
    // anything is read or sent. A v1 file holds its two layers.
    void profileFilesKnowTheirKeyboard()
    {
        FakeKeyboard board;
        FakeTransport t;
        t.respond = std::ref(board);
        const Model &v1 = *findModel(kModelTac75heV1), &v2 = *findModel(kModelTac75heV2);
        ByTechBoard kb(t);
        const ProfileData d = readProfile(kb, 0);
        const auto refused = parseProfileFile(profileFileJson(d, 0, 0x0108, v2), v1);
        QVERIFY(!refused.data);
        QCOMPARE(refused.refusal, QString("otherDevice"));
        QCOMPARE(refused.detail, QString("Akko TAC75 HE v2"));
        // A file from before the model field: still the v2's.
        auto root = QJsonDocument::fromJson(profileFileJson(d, 0, 0x0108, v2)).object();
        root.remove("model");
        QVERIFY(parseProfileFile(QJsonDocument(root).toJson(), v2).data);

        ModelBoard one(t, &v1);
        ProfileData d1 = readProfile(one, 0);
        QVERIFY(!d1.name);
        QVERIFY(d1.keymap[2].empty());
        for (auto &k : d1.travel) {  // the v2 fake under it has top dead zones; a v1 reads none
            k.deadTop = 0;
            k.deadZones = k.deadBottom != 0;
        }
        const auto json = profileFileJson(d1, 0, 0x0502, v1);
        const auto doc = QJsonDocument::fromJson(json).object();
        QCOMPARE(doc.value("device").toString(), QString("3151:502d"));
        QCOMPARE(doc.value("model").toString(), QString("tac75he-v1"));
        QCOMPARE(doc.value("keymap").toObject().keys(), QStringList({"default", "fn"}));
        const auto read = parseProfileFile(json, v1);
        QVERIFY2(read.data, qPrintable(read.detail));
        QVERIFY(*read.data == d1);
        QVERIFY(planRestore(d1, d1, v1).empty());
        ProfileData bright = d1;
        bright.lighting[Lighting::Brightness] = 5;  // the v1 stops at 4
        QVERIFY_THROWS_EXCEPTION(Error, planRestore(bright, d1, v1));

        // A v1 file from before `fb` was left out (the last known state, a backup) reads as the board
        // does now: no top dead zone, the switch on only with a bottom one.
        QVERIFY(!v1.topDeadZone);
        QVERIFY(v2.topDeadZone);
        QVERIFY(d1.travel.size() >= 2);
        ProfileData old = d1;
        old.travel[0].deadZones = true;
        old.travel[0].deadTop = 257;
        old.travel[0].deadBottom = 60;
        old.travel[1].deadZones = true;
        old.travel[1].deadTop = 1;
        old.travel[1].deadBottom = 0;
        const auto again = parseProfileFile(profileFileJson(old, 0, 0x0502, v1), v1);
        QVERIFY2(again.data, qPrintable(again.detail));
        QCOMPARE(again.data->travel[0].deadTop, std::uint16_t(0));
        QVERIFY(again.data->travel[0].deadZones);
        QCOMPARE(again.data->travel[1].deadTop, std::uint16_t(0));
        QVERIFY(!again.data->travel[1].deadZones);
    }

    // One Magnetar at a time: two each read the whole keyboard on plug-in (seconds on the v1, the
    // lock held), and the one left waiting said "Another program is using the keyboard". A second
    // launch shows the running window and quits before opening any session.
    void secondLaunchShowsTheRunningOne()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("magnetar.sock");
        SingleInstance first(path);
        QVERIFY(first.claim());
        QSignalSpy shown(&first, &SingleInstance::activated);
        SingleInstance second(path);
        QVERIFY(!second.claim());
        QTRY_COMPARE(shown.count(), 1);
        QVERIFY(!SingleInstance(path).claim());
        QTRY_COMPARE(shown.count(), 2);

        // A socket left by an instance that crashed: the next launch runs.
        const QString stale = dir.filePath("stale.sock");
        {
            QFile f(stale);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        SingleInstance after(stale);
        QVERIFY(after.claim());
        QVERIFY(!SingleInstance(stale).claim());
    }

    // The visualiser on a board that draws its own bars: band levels (0-6) are streamed, not
    // Mural frames; its colour and background aren't offered.
    void visualiserStreamsBandsToTheV1()
    {
        FakeBoard board;
        board.model = findModel(kModelTac75heV1);
        FakeAudio audio;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        MuralController m(b, dir.filePath("settings.ini"), audio.factory());
        m.setOn(true);
        audio.status(true);
        audio.play(sineWave(100, 0.3));
        QTRY_VERIFY(!board.bands.empty());
        QTRY_VERIFY([&] {
            std::lock_guard lock(board.mutex);
            return std::any_of(board.bands.begin(), board.bands.end(),
                               [](const auto &f) { return std::any_of(f.begin(), f.end(), [](auto v) { return v > 0; }); });
        }());
        {
            std::lock_guard lock(board.mutex);
            for (const auto &f : board.bands)
                for (auto v : f)
                    QVERIFY(v <= 6);
            QVERIFY(board.keyboard.mural.empty());  // no Mural frames
        }
        QCOMPARE(bandLevels(std::vector<double>(16, 1.0))[0], std::uint8_t(6));
        QCOMPARE(bandLevels(std::vector<double>(16, 0.49))[3], std::uint8_t(3));
        m.setOn(false);
    }

    // The v1's music effect stays on from one ~1 s slice to the next (it used to go back to the
    // board's own effect for a moment every second) and through a batch that only reads, and goes
    // back once when the stream stops, or before a queued write uses the board.
    void visualiserKeepsTheV1MusicEffectBetweenSlices()
    {
        FakeBoard board;
        board.model = findModel(kModelTac75heV1);
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        const auto events = [&] {
            std::lock_guard lock(board.mutex);
            return std::string(board.bandEvents.begin(), board.bandEvents.end());
        };
        b.setMural({}, [](std::array<std::uint8_t, 16> &) { return false; });
        QTRY_COMPARE_WITH_TIMEOUT(events(), std::string("scc"), 4000);  // three slices, one start
        b.setMural({});
        QTRY_COMPARE(events(), std::string("scce"));

        // A read (the window gaining focus refreshes): the music effect stays on through it.
        b.setMural({}, [](std::array<std::uint8_t, 16> &) { return false; });
        QTRY_COMPARE(events(), std::string("scces"));
        b.refresh();
        QTRY_VERIFY_WITH_TIMEOUT(events().size() >= 6, 3000);
        QCOMPARE(events().substr(0, 6), std::string("scces") + "c");

        // A queued action: the music effect goes back before the action runs, then starts again.
        b.setProfile(2);
        QTRY_VERIFY(events().find("es", 5) != std::string::npos);
        QCOMPARE(events().find('e', 5), events().find("es", 5));
        b.setMural({});
    }

    // ---- offline copy, last known state, reconcile ---------------------------
    // The v2 is picked and read once (its last known state), then unplugged: the pages go on with
    // the app's copy, nothing reaches the board, and the copy can go back to the last known state.
    void offlineEditingUsesTheAppsCopy()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setProfileBackupDir(dir.filePath("backups"));
        b.setOfflineDir(dir.filePath("offline"));
        b.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
        QTRY_VERIFY(b.connected() && b.ready());
        QTRY_VERIFY(QFile::exists(dir.filePath("offline/tac75he-v2-last-known.json")));
        QVERIFY(b.reconcile().isEmpty());
        QVERIFY(b.lastKnownTime().isValid());

        {
            std::lock_guard lock(board.mutex);
            board.failWith = "keyboard not found (is it plugged in?)";
        }
        b.refresh();
        QTRY_VERIFY(b.offline());
        QVERIFY(!b.connected());
        QVERIFY(b.editable());
        QCOMPARE(b.errorKind(), QString("notFound"));
        QVERIFY(b.keymapReady());
        const int keyWrites = board.writesOf(0x03, 0x00);

        QVERIFY(b.setKeyAction(0, 0x62, b.keyCode(0x0b)));
        QTRY_COMPARE(b.keymap()[0].toMap().value("98").toMap().value("code").toString(), QString("00 00 00 0b"));
        QTRY_VERIFY(b.appChanged());
        QVERIFY(QFile::exists(dir.filePath("offline/tac75he-v2-app.json")));
        b.setProfile(3);
        QTRY_COMPARE(b.profile(), 3);
        QVERIFY(b.renameProfile(3, "Offline"));
        QTRY_COMPARE(b.profileNames().value(2), QString("Offline"));
        QCOMPARE(board.writesOf(0x03, 0x00), keyWrites);  // the board got nothing

        // All profiles to a file, from the copy.
        const QString file = dir.filePath("all.json");
        b.saveKeyboardFile(QUrl::fromLocalFile(file));
        QTRY_VERIFY(!b.profileFileBusy());
        QVERIFY2(b.profileFileResult().value("ok").toBool(), qPrintable(b.profileFileResult().value("detail").toString()));
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto read = parseKeyboardFile(f.readAll(), *findModel(kModelTac75heV2));
        QVERIFY(read.data);
        QCOMPARE(read.data->profiles.size(), std::size_t(3));
        QCOMPARE(read.data->profiles[2].name, std::optional<std::string>("Offline"));
        QCOMPARE(read.data->profiles[0].keymap[0].size(), std::size_t(83));

        // Back to the last known state: no changes left, the copy kept as a backup to undo.
        b.resetToLastKnown();
        QTRY_VERIFY(!b.appChanged());
        QTRY_COMPARE(b.keymap()[0].toMap().value("98").toMap().value("code").toString(),
                     QString::fromStdString(actionHex(factoryAction(0, 0x62))));
        QVERIFY(!QFile::exists(dir.filePath("offline/tac75he-v2-app.json")));
        QVERIFY(b.canUndoRestore());

        // Plugged in again: it matches, nothing to decide.
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();
        }
        b.keyboardAdded();
        QTRY_VERIFY(b.connected());
        QVERIFY(!b.offline());
        QTest::qWait(300);  // the capture
        QVERIFY(b.reconcile().isEmpty());
    }

    // Plugged in with changes the app made offline: the three ways out.
    void reconcileAppChanges()
    {
        FakeBoard board;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        auto unplugged = [&](bool yes) {
            std::lock_guard lock(board.mutex);
            board.failWith = yes ? "keyboard not found (is it plugged in?)" : "";
        };
        // A first run reads the board, a second edits it offline, a third finds it plugged in.
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            b.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v2-last-known.json"));
        }
        auto editOffline = [&] {
            unplugged(true);
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            b.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
            QTRY_VERIFY(b.offline());
            QVERIFY(b.setKeyAction(0, 0x62, b.keyCode(0x0b)));
            QTRY_VERIFY(b.appChanged());
            unplugged(false);
        };
        auto pluggedIn = [&](Backend &b, const QString &expected) {
            b.setProfileBackupDir(dir.filePath("backups"));
            b.setOfflineDir(offline);
            b.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
            QTRY_COMPARE(b.reconcile(), expected);
        };
        const Action g = keyAction(0x0b);
        auto boardKey = [&] {
            std::lock_guard lock(board.mutex);
            return board.keyboard.keymap[0][0x62];
        };

        // Load the keyboard's state: the app's copy goes, the board is untouched.
        editOffline();
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            pluggedIn(b, "appChanged");
            const int writes = board.writesOf(0x03, 0x00);
            b.reconcileLoad();
            QVERIFY(b.reconcile().isEmpty());
            QVERIFY(!QFile::exists(offline + "/tac75he-v2-app.json"));
            QCOMPARE(board.writesOf(0x03, 0x00), writes);
            QVERIFY(boardKey() != g);
        }

        // Exports leave the question open: the app's copy and the keyboard's state in files.
        editOffline();
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            pluggedIn(b, "appChanged");
            QVERIFY(b.reconcileFileName("app").startsWith("magnetar-tac75he-v2-app-"));
            const QString file = dir.filePath("app.json");
            b.reconcileExport("app", QUrl::fromLocalFile(file));
            b.reconcileExport("keyboard", QUrl::fromLocalFile(dir.filePath("keyboard.json")));
            QCOMPARE(b.reconcile(), QString("appChanged"));
            QVERIFY(b.reconcileError().isEmpty());
            QVERIFY(QFile::exists(dir.filePath("keyboard.json")));
            QFile f(file);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const auto read = parseKeyboardFile(f.readAll(), *findModel(kModelTac75heV2));
            QVERIFY(read.data);
            const auto &keys = read.data->profiles[0].keymap[0];
            QVERIFY(std::any_of(keys.begin(), keys.end(), [&](const auto &k) { return k.first == 0x62 && k.second == g; }));
            QVERIFY(boardKey() != g);
            b.reconcileLoad();
            QVERIFY(b.reconcile().isEmpty());
        }

        // Write the app's changes: the board gets them, and that is the new last known state.
        editOffline();
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            pluggedIn(b, "appChanged");
            b.reconcileWrite("app");
            QTRY_VERIFY(b.reconcile().isEmpty());
            QCOMPARE(boardKey(), g);
            QVERIFY(b.reconcileError().isEmpty());
            QVERIFY(b.canUndoRestore());  // the board as it was, in a backup
        }
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setOfflineDir(offline);
        b.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
        QTRY_VERIFY(b.connected());
        QTest::qWait(300);
        QVERIFY(b.reconcile().isEmpty());
    }

    // The board changed while away from the app: asked once, alone or with the app's changes.
    void reconcileKeyboardChangedElsewhere()
    {
        FakeBoard board;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v2-last-known.json"));
        }
        auto elsewhere = [&](std::uint8_t usage) {
            std::lock_guard lock(board.mutex);
            board.keyboard.keymap[0][0x63] = keyAction(usage);
        };
        elsewhere(0x0c);
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_COMPARE(b.reconcile(), QString("keyboardChanged"));
            b.reconcileExport("lastKnown", QUrl::fromLocalFile(dir.filePath("last-known.json")));
            QVERIFY(QFile::exists(dir.filePath("last-known.json")));
            QCOMPARE(b.reconcile(), QString("keyboardChanged"));
            // Restore the last known state: the change made elsewhere is undone.
            b.reconcileWrite("lastKnown");
            QTRY_VERIFY(b.reconcile().isEmpty());
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.keyboard.keymap[0][0x63], factoryAction(0, 0x63));
        }
        elsewhere(0x0d);
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_COMPARE(b.reconcile(), QString("keyboardChanged"));
            b.reconcileLoad();  // taken as it is
            QVERIFY(b.reconcile().isEmpty());
        }
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(b.connected());
            QTest::qWait(300);
            QVERIFY(b.reconcile().isEmpty());  // the new state is the last known one now
        }

        // Both at once: one question, the app's changes first.
        {
            std::lock_guard lock(board.mutex);
            board.failWith = "keyboard not found (is it plugged in?)";
        }
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            b.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
            QTRY_VERIFY(b.offline());
            QVERIFY(b.setKeyAction(0, 0x62, b.keyCode(0x0b)));
            QTRY_VERIFY(b.appChanged());
        }
        {
            std::lock_guard lock(board.mutex);
            board.failWith.clear();
        }
        elsewhere(0x0e);
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setProfileBackupDir(dir.filePath("backups"));
        b.setOfflineDir(offline);
        b.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
        QTRY_COMPARE(b.reconcile(), QString("both"));
        // Load last known state: written to the board, the app's changes and the board's go.
        b.reconcileWrite("lastKnown");
        QTRY_VERIFY(b.reconcile().isEmpty());
        QVERIFY(b.reconcileError().isEmpty());
        QVERIFY(b.canUndoRestore());
        std::lock_guard lock(board.mutex);
        QCOMPARE(board.keyboard.keymap[0][0x63], keyAction(0x0d));
        QCOMPARE(board.keyboard.keymap[0][0x62], factoryAction(0, 0x62));
    }

    // The lighting never asks: changed on the board (an Fn shortcut, the widget) or in the app's
    // copy, the app takes the board's; a write of another state leaves the board's lighting alone.
    void reconcileLeavesTheLightingOut()
    {
        FakeBoard board;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v2-last-known.json"));
        }
        auto brightness = [&] {
            std::lock_guard lock(board.mutex);
            return board.keyboard.lighting[5];
        };
        auto setBrightness = [&](std::uint8_t v) {
            std::lock_guard lock(board.mutex);
            board.keyboard.lighting[5] = v;
        };
        setBrightness(7);
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(b.connected());
            QTest::qWait(300);
            QVERIFY(b.reconcile().isEmpty());
        }
        QFile f(offline + "/tac75he-v2-last-known.json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto read = parseKeyboardFile(f.readAll(), *findModel(kModelTac75heV2));
        QVERIFY(read.data);
        QCOMPARE(read.data->profiles[0].lighting[Lighting::Brightness], std::uint8_t(7));  // caught up

        // A key changed elsewhere along with the lighting: asked, and restoring the last known
        // state puts the key back but keeps the board's lighting.
        setBrightness(12);
        {
            std::lock_guard lock(board.mutex);
            board.keyboard.keymap[0][0x63] = keyAction(0x0c);
        }
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setOfflineDir(offline);
        QTRY_COMPARE(b.reconcile(), QString("keyboardChanged"));
        b.reconcileWrite("lastKnown");
        QTRY_VERIFY(b.reconcile().isEmpty());
        QCOMPARE(brightness(), std::uint8_t(12));
        std::lock_guard lock(board.mutex);
        QCOMPARE(board.keyboard.keymap[0][0x63], factoryAction(0, 0x63));
    }

    // While connected, what the app reads and writes follows into the last known state.
    void lastKnownStateFollowsTheBoard()
    {
        FakeBoard board;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v2-last-known.json"));
            QTest::qWait(200);
            // (The fake keeps one keymap for all profiles, but a name per profile: renamed here.)
            QVERIFY(b.renameProfile(2, "Tracked"));
            QTRY_COMPARE(b.profileNames().value(1), QString("Tracked"));
        }  // written when the app closes, at the latest
        QFile f(offline + "/tac75he-v2-last-known.json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto read = parseKeyboardFile(f.readAll(), *findModel(kModelTac75heV2));
        QVERIFY(read.data);
        QCOMPARE(read.data->profiles[1].name, std::optional<std::string>("Tracked"));
        // So the next run finds nothing to ask.
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setOfflineDir(offline);
        QTRY_VERIFY(b.connected());
        QTest::qWait(300);
        QVERIFY(b.reconcile().isEmpty());
    }

    // Regression (v1, board result): saving or deleting a macro brought "differs from its last
    // known state" at the next full read. The v1's macros are one set for every profile; the last
    // known state took the change on the active profile only.
    void sharedMacrosKeepTheLastKnownStateWhole()
    {
        QVERIFY(findModel(kModelTac75heV1)->macrosShared);
        // The fake keeps one macro list for every profile, like the v1: the v2 with that flag (a
        // v1-model fake doesn't read back as a v1 would, top dead zone and Fn1 included).
        static Model shared = *findModel(kModelTac75heV2);
        shared.macrosShared = true;
        FakeBoard board;
        board.model = &shared;
        QTemporaryDir dir;
        const QString offline = dir.filePath("offline");
        auto record = [](const QString &name, int usage) {
            return QVariantMap{{"name", name},
                               {"steps", QVariantList{QVariantMap{{"press", true}, {"usage", usage}, {"delay", 30}},
                                                      QVariantMap{{"press", false}, {"usage", usage}, {"delay", 20}}}}};
        };
        {
            Backend b(fakeSessions(board), dir.filePath("state.json"));
            b.setOfflineDir(offline);
            QTRY_VERIFY(QFile::exists(offline + "/tac75he-v2-last-known.json"));
            QTRY_VERIFY(b.ready());
            QVERIFY(b.saveMacro(-1, record("ab", 0x04)));
            QTRY_VERIFY(!b.macroBusy());
            QVERIFY(b.saveMacro(-1, record("cd", 0x05)));
            QTRY_VERIFY(!b.macroBusy());
            QTRY_COMPARE(b.macros().size(), 2);
            QVERIFY(b.deleteMacro(0));
            QTRY_VERIFY(!b.macroBusy());
            QTRY_COMPARE(b.macros().size(), 1);
        }  // the last known state is written when the app closes, at the latest
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setOfflineDir(offline);
        QTRY_VERIFY(b.connected());
        QTest::qWait(300);
        QVERIFY2(b.reconcile().isEmpty(), qPrintable(b.reconcile()));
    }

    // All profiles to a file and back on the board, undoable like a profile restore.
    void keyboardFileRoundTrip()
    {
        FakeBoard board;
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        b.setProfileBackupDir(dir.filePath("backups"));
        QTRY_VERIFY(b.ready());
        QCOMPARE(b.keyboardFileName(), QString("magnetar-tac75he-v2-%1.json").arg(QDate::currentDate().toString(Qt::ISODate)));
        const QString file = dir.filePath("all.json");
        b.saveKeyboardFile(QUrl::fromLocalFile(file));
        QTRY_VERIFY(!b.profileFileBusy());
        QVERIFY(b.profileFileResult().value("ok").toBool());
        QCOMPARE(b.profileFileResult().value("scope").toString(), QString("keyboard"));

        {
            std::lock_guard lock(board.mutex);
            board.keyboard.keymap[0][0x62] = keyAction(0x0b);
        }
        b.restoreKeyboardFile(QUrl::fromLocalFile(file));
        QTRY_VERIFY(!b.profileFileBusy());
        auto r = b.profileFileResult();
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("detail").toString()));
        QVERIFY(r.value("changes").toInt() >= 1);
        QVERIFY(r.value("matches").toBool());
        QVERIFY(QFileInfo(r.value("backup").toString()).fileName().startsWith("keyboard-"));
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.keyboard.keymap[0][0x62], factoryAction(0, 0x62));
        }
        b.undoRestore();
        QTRY_VERIFY(!b.profileFileBusy());
        QVERIFY(b.profileFileResult().value("ok").toBool());
        {
            std::lock_guard lock(board.mutex);
            QCOMPARE(board.keyboard.keymap[0][0x62], keyAction(0x0b));
        }
        // A one-profile file isn't taken as all profiles.
        const QString one = dir.filePath("one.json");
        b.saveProfileFile(QUrl::fromLocalFile(one));
        QTRY_VERIFY(!b.profileFileBusy());
        b.restoreKeyboardFile(QUrl::fromLocalFile(one));
        QTRY_VERIFY(!b.profileFileBusy());
        QCOMPARE(b.profileFileResult().value("refusal").toString(), QString("notKeyboard"));
    }

    // Factory markers and "restore default" use the connected board's own factory keymap.
    void factoryActionsFollowTheModel()
    {
        FakeBoard board;
        board.model = findModel(kModelTac75heV1);
        QTemporaryDir dir;
        Backend b(fakeSessions(board), dir.filePath("state.json"));
        QTRY_VERIFY(b.ready());
        const std::uint16_t f11 = 0x0c;
        QCOMPARE(QString::fromStdString(actionHex(factoryAction(1, f11))), QString("09 00 00 02"));  // the v2's
        QCOMPARE(b.factoryAction(1, f11).value("code").toString(), QString("00 00 00 44"));
        QVERIFY(b.restoreKeyDefault(1, f11));
        QTRY_VERIFY([&] {
            std::lock_guard lock(board.mutex);
            return board.keyboard.keymap[1][f11] == keyAction(0x44);
        }());
    }

    // The v1 reports changes made on the board as report 05 events, and its effect keys as
    // consumer report 03.
    void v1ReportsAreHeard()
    {
        const Model *v1 = findModel(kModelTac75heV1);
        const FoundBoard found{v1, "/dev/hidraw2", "/dev/hidraw1", "usb-1"};
        int writeEnd = -1;
        auto cleanup = qScopeGuard([&] { if (writeEnd >= 0) ::close(writeEnd); });
        auto pipeOpener = [&] {
            int fds[2];
            if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0)
                return -1;
            writeEnd = fds[1];
            return fds[0];
        };
        auto send = [&](std::initializer_list<std::uint8_t> bytes, std::size_t size) {
            std::vector<std::uint8_t> r(bytes);
            r.resize(size);
            QCOMPARE(::write(writeEnd, r.data(), r.size()), ssize_t(r.size()));
        };
        {
            ReportListener listener;
            listener.setOpener(pipeOpener);
            QSignalSpy reported(&listener, &ReportListener::boardReported);
            QSignalSpy brightness(&listener, &ReportListener::brightnessReported);
            QSignalSpy changed(&listener, &ReportListener::changed);
            listener.open(found);
            QVERIFY(listener.listening());
            send({0x05, 0x04, 0x07}, 64);  // effect 7
            QTRY_COMPARE(reported.count(), 1);
            QCOMPARE(reported[0][0].value<BoardReport>().kind, BoardReport::Kind::Effect);
            QCOMPARE(reported[0][0].value<BoardReport>().value, std::uint8_t(7));
            send({0x05, 0x06, 0x03}, 64);  // brightness 3
            QTRY_COMPARE(brightness.count(), 1);
            QCOMPARE(brightness[0][0].toInt(), 3);
            send({0x05, 0x07, 0x02}, 64);  // colour: read again
            QTRY_COMPARE(changed.count(), 1);
            send({0x01, 0x00, 0x04}, 64);  // a keystroke on the same node: ignored
            send({0x05, 0x01, 0x02}, 64);  // profile 2
            QTRY_COMPARE(reported.count(), 2);
            QCOMPARE(reported[1][0].value<BoardReport>().kind, BoardReport::Kind::Profile);
        }
        {
            EffectKeyListener listener;
            listener.setOpener(pipeOpener);
            QSignalSpy pressed(&listener, &EffectKeyListener::effectKeyPressed);
            listener.open(found);
            send({0x04, 0x09, 0x00}, 64);  // the v2's report ID: not the v1's
            send({0x03, 0x09, 0x00}, 64);  // effect key 2
            QTRY_COMPARE(pressed.count(), 1);
            QCOMPARE(pressed[0][0].toInt(), 2);
        }
        QVERIFY(HotplugWatch::isKeyboard("3151", "502d"));
        QVERIFY(!HotplugWatch::isKeyboard("3151", "502a"));  // its bootloader
        QVERIFY(HotplugWatch::isKeyboardDevpath("/devices/pci0000:00/usb1/1-2/1-2:1.2/0003:3151:502D.0004/hidraw/hidraw2"));
    }

    // The sidebar names the board talked to, else the chosen model, else the product.
    void sidebarNamesTheBoard()
    {
        KeysWindow w;
        QVERIFY(w.open());
        auto *name = w.item("boardName");
        QTRY_COMPARE(name->property("text").toString(), QString("Akko TAC75 HE v2"));
        {
            std::lock_guard lock(w.board.mutex);
            w.board.model = findModel(kModelTac75heV1);
        }
        w.backend.reload();
        QTRY_COMPARE(name->property("text").toString(), QString("Akko TAC75 HE v1"));
        {
            std::lock_guard lock(w.board.mutex);
            w.board.failWith = "keyboard not found (is it plugged in?)";
        }
        w.backend.refresh();
        QTRY_VERIFY(!w.backend.connected());
        QCOMPARE(name->property("text").toString(), QString("Akko TAC75 HE"));
        w.backend.setKeyboardChoice("tac75he-v2");
        QCOMPARE(name->property("text").toString(), QString("Akko TAC75 HE v2"));
        // The choice stays in reach without a keyboard: Settings shows it, and About.
        w.show("settingsPage");
        QTRY_VERIFY(w.item("keyboardChoiceBox")->isVisible());
        QVERIFY(w.item("aboutSection")->isVisible());
        QVERIFY(!w.item("winKeyLock")->isVisible() || w.backend.ready());
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // What a board lacks isn't shown: the v1 (no profile names, Win lock, layer reset or Fn1;
    // its own effects and ranges), then a model with even less.
    void pagesHideWhatTheModelLacks()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        for (const char *name : {"renameProfile", "profilePicker", "layerSwitch", "resetLayer", "keysTab_1", "keysTab_2",
                                 "effectBox", "speedSlider", "lightingAllKeys", "colorPicker", "rainbowSwitch",
                                 "backgroundRow", "sourceBox", "settingsColumns", "winKeyLock", "comboOptimization",
                                 "calibrationSection", "connectionSection", "modelLabel", "saveKeyboardButton",
                                 "undoColors"})
            QVERIFY2(w.item(name), name);
        QVERIFY(w.item("renameProfile")->isVisible());
        {
            std::lock_guard lock(w.board.mutex);
            w.board.model = findModel(kModelTac75heV1);
        }
        w.backend.reload();
        QTRY_COMPARE(w.backend.modelId(), QString("tac75he-v1"));
        QTRY_VERIFY(w.backend.keymapReady());
        QVERIFY(!w.item("renameProfile")->isVisible());
        QCOMPARE(w.item("profilePicker")->property("model").toList().size(), 3);  // the fake says 3
        QCOMPARE(w.item("layerSwitch")->property("model").toList().size(), 2);
        QVERIFY(w.item("resetLayer")->isVisible());
        QVERIFY(w.item("keysTab_1")->isVisible());

        w.show("lightingPage");
        auto *effects = w.item("effectBox");
        QCOMPARE(effects->property("count").toInt(), 26 + 1);  // and the Visualiser
        QCOMPARE(w.item("speedSlider")->property("to").toInt(), 4);
        QVERIFY(w.item("lightingAllKeys")->isVisible());
        w.mural.setOn(true);
        QTRY_VERIFY(!w.item("colorPicker")->isVisible());  // the board's own rainbow bars
        QVERIFY(!w.item("rainbowSwitch")->isVisible());
        QVERIFY(!w.item("backgroundRow")->isVisible());
        QVERIFY(w.item("sourceBox")->isVisible());
        w.mural.setOn(false);
        QTRY_VERIFY(w.item("colorPicker")->isVisible());

        w.show("settingsPage");
        QTRY_VERIFY(w.item("settingsColumns")->isVisible());
        QVERIFY(!w.item("winKeyLock")->isVisible());
        QVERIFY(!w.item("comboOptimization")->isVisible());
        QVERIFY(w.item("calibrationSection")->isVisible());
        QVERIFY(w.item("connectionSection")->isVisible());
        QCOMPARE(w.item("modelLabel")->property("text").toString(), QString("Akko TAC75 HE v1 (3151:502d)"));

        // A board with even less.
        static Model less = *findModel(kModelTac75heV1);
        less.id = "test-less";
        less.name = "Test board";
        less.perKeyColors = false;
        less.macros = false;
        less.advancedTypes.clear();
        less.travel = false;
        less.calibration = false;
        less.visualiserBands = 0;
        less.baseSettings.clear();
        {
            std::lock_guard lock(w.board.mutex);
            w.board.model = &less;
        }
        w.backend.reload();
        QTRY_COMPARE(w.backend.modelId(), QString("test-less"));
        QVERIFY(!w.item("calibrationSection")->isVisible());
        QVERIFY(!w.item("connectionSection")->isVisible());
        QVERIFY(!findItem(w.window->contentItem(), "nav_2")->isVisible());  // Macros
        w.show("keysPage");
        QTRY_VERIFY(w.page->isVisible());
        QVERIFY(!w.item("keysTab_1")->isVisible());
        QVERIFY(!w.item("keysTab_2")->isVisible());
        w.show("lightingPage");
        QVERIFY(!w.item("lightingAllKeys")->isVisible());
        QVERIFY(!w.item("undoColors")->isVisible());
        QCOMPARE(w.item("effectBox")->property("count").toInt(), 26);  // no Visualiser
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // The v1's debounce, Rapid Trigger stability, WASD swap, anti-mistouch and sleep times: on
    // Settings for the v1 only, showing what the board reported.
    void v1SettingsShowOnV1Only()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.show("settingsPage");
        QTRY_VERIFY(w.item("settingsColumns")->isVisible());
        const char *const v1Only[] = {"wasdSwap", "antiMistouch", "debounceBox", "rtStabilityBox", "sleepSection",
                                      "idleSleepBtBox", "deepSleep24gBox"};
        for (const char *name : v1Only) {
            QVERIFY2(w.item(name), name);
            QVERIFY2(!w.item(name)->isVisible(), name);
        }
        QVERIFY(!w.backend.setBaseValue("debounce", 5));  // the v2 has none of them
        {
            std::lock_guard lock(w.board.mutex);
            w.board.model = findModel(kModelTac75heV1);
        }
        w.backend.reload();
        QTRY_COMPARE(w.backend.modelId(), QString("tac75he-v1"));
        QTRY_VERIFY(w.item("sleepSection")->isVisible());
        for (const char *name : v1Only)
            QVERIFY2(w.item(name)->isVisible(), name);
        QVERIFY(w.item("connectionSection")->isVisible());
        QCOMPARE(w.item("debounceBox")->property("to").toInt(), 50);
        QCOMPARE(w.item("rtStabilityBox")->property("to").toInt(), 5);
        QCOMPARE(w.item("idleSleepBtBox")->property("to").toInt(), 65535 / 60);
        // This fake has none of them: all 0, as read.
        QCOMPARE(w.item("debounceBox")->property("displayText").toString(), QString("0 ms"));
        QCOMPARE(w.item("idleSleepBtBox")->property("displayText").toString(), QString("Never"));
        QCOMPARE(w.item("wasdSwapSwitch")->property("checked").toBool(), false);
        QVERIFY(!w.backend.setBaseValue("debounce", 51));
        QVERIFY(!w.backend.setBaseValue("winKeyLock", 1));  // its own call, and the v1 lacks it
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    // Offscreen screenshots of every page for each model, English and French, dark and light
    // Omarchy themes: only when MAGNETAR_SCREENSHOTS names a folder. MAGNETAR_SHOT_PAGES, a
    // comma-separated list of keys, lighting, macros, settings, reconcile, shoots only those.
    void screenshots()
    {
        const QString out = qEnvironmentVariable("MAGNETAR_SCREENSHOTS");
        if (out.isEmpty())
            QSKIP("MAGNETAR_SCREENSHOTS not set");
        QVERIFY(QDir().mkpath(out));
        const QStringList known{"keys", "lighting", "macros", "settings", "reconcile"};
        const QStringList pages = qEnvironmentVariable("MAGNETAR_SHOT_PAGES").split(',', Qt::SkipEmptyParts);
        for (const auto &p : pages)
            QVERIFY2(known.contains(p), qPrintable("MAGNETAR_SHOT_PAGES: no page '" + p + "' (" + known.join(", ") + ")"));
        auto wanted = [&](const char *page) { return pages.isEmpty() || pages.contains(QLatin1String(page)); };
        const std::pair<const char *, const char *> themes[] = {
            {"dark", "/usr/share/omarchy/themes/tokyo-night/colors.toml"},
            {"light", "/usr/share/omarchy/themes/catppuccin-latte/colors.toml"}};
        for (const char *language : {"en", "fr"})
            for (const auto &[themeName, colors] : themes)
                for (const auto model : {kModelTac75heV2, kModelTac75heV1}) {
                    KeysWindow w;
                    QTemporaryDir themeDir;
                    QVERIFY(QDir().mkpath(themeDir.filePath("theme")));
                    QVERIFY(QFile::copy(colors, themeDir.filePath("theme/colors.toml")));
                    Theme theme(themeDir.path(), nullptr, "/nonexistent-hyprctl");
                    {
                        QFile file(w.dir.filePath("language"));
                        QVERIFY(file.open(QIODevice::WriteOnly));
                        file.write(language);
                    }
                    QTRY_COMPARE(w.translator.language(), QString(language));
                    qGuiApp->installTranslator(&w.translator);
                    auto cleanup = qScopeGuard([&] { qGuiApp->removeTranslator(&w.translator); });
                    w.backend.setBoardFinder([] {
                        return std::vector<FoundBoard>{{findModel(kModelTac75heV1), "/dev/hidraw2", {}, "usb-1"}};
                    });
                    {
                        std::lock_guard lock(w.board.mutex);
                        w.board.model = findModel(model);
                    }
                    w.backend.reload();
                    QVERIFY(w.open());
                    w.engine.rootContext()->setContextProperty("theme", &theme);
                    QTRY_COMPARE(w.backend.modelId(), QString::fromStdString(std::string(model)));
                    QTRY_VERIFY(w.backend.macrosReady());
                    const QString suffix = QString("%1-%2-%3.png").arg(QString::fromStdString(std::string(model)), language, themeName);
                    auto shoot = [&](const QString &page) {
                        QTest::qWait(300);
                        return w.window->grabWindow().save(QString("%1/%2-%3").arg(out, page, suffix));
                    };
                    if (wanted("keys")) {
                        const char *tabs[] = {"action", "travel", "advanced"};
                        w.show("keysPage");
                        for (int tab = 0; tab < 3; ++tab) {
                            if (!w.item(QByteArray("keysTab_") + QByteArray::number(tab))->isVisible())
                                continue;
                            w.page->setProperty("tab", tab);
                            QVERIFY(shoot(QString("keys-") + tabs[tab]));
                        }
                    }
                    if (wanted("lighting")) {
                        w.show("lightingPage");
                        QVERIFY(shoot("lighting"));
                    }
                    if (wanted("macros")) {
                        w.window->setProperty("page", PageMacros);
                        QVERIFY(shoot("macros"));
                    }
                    if (wanted("settings")) {
                        w.show("settingsPage");
                        QVERIFY(shoot("settings"));
                    }
                    // Offline (the app's copy), then plugged in again with changes on both sides.
                    if (model == kModelTac75heV2 && wanted("reconcile")) {
                        w.backend.setOfflineDir(w.dir.filePath("offline"));
                        w.backend.setKeyboardChoice(QString::fromLatin1(kModelTac75heV2));
                        QTRY_VERIFY(QFile::exists(w.dir.filePath("offline/tac75he-v2-last-known.json")));
                        {
                            std::lock_guard lock(w.board.mutex);
                            w.board.failWith = "keyboard not found (is it plugged in?)";
                        }
                        w.backend.refresh();
                        QTRY_VERIFY(w.backend.offline());
                        QVERIFY(w.backend.setKeyAction(0, 0x62, w.backend.keyCode(0x0b)));
                        QTRY_VERIFY(w.backend.appChanged());
                        QTest::qWait(300);
                        QVERIFY(w.window->grabWindow().save(QString("%1/offline-%2-%3.png").arg(out, language, themeName)));
                        {
                            std::lock_guard lock(w.board.mutex);
                            w.board.failWith.clear();
                            w.board.keyboard.keymap[0][0x63] = keyAction(0x0c);
                        }
                        w.backend.keyboardAdded();
                        QTRY_COMPARE(w.backend.reconcile(), QString("both"));
                        QTest::qWait(400);
                        QVERIFY(w.window->grabWindow().save(QString("%1/reconcile-both-%2-%3.png").arg(out, language, themeName)));
                        w.backend.reconcileLoad();
                        // The other two: unplugged, then changed on the board alone or in the app alone.
                        for (const QString kind : {QString("keyboardChanged"), QString("appChanged")}) {
                            {
                                std::lock_guard lock(w.board.mutex);
                                w.board.failWith = "keyboard not found (is it plugged in?)";
                            }
                            w.backend.refresh();
                            QTRY_VERIFY(w.backend.offline());
                            if (kind == "appChanged") {
                                QVERIFY(w.backend.setKeyAction(0, 0x62, w.backend.keyCode(0x0d)));
                                QTRY_VERIFY(w.backend.appChanged());
                            }
                            {
                                std::lock_guard lock(w.board.mutex);
                                w.board.failWith.clear();
                                if (kind == "keyboardChanged")
                                    w.board.keyboard.keymap[0][0x63] = keyAction(0x0e);
                            }
                            w.backend.keyboardAdded();
                            QTRY_COMPARE(w.backend.reconcile(), kind);
                            QTest::qWait(400);
                            QVERIFY(w.window->grabWindow().save(QString("%1/reconcile-%2-%3-%4.png").arg(out, kind, language, themeName)));
                            w.backend.reconcileLoad();
                        }
                    }
                    // The chooser open, once per language and theme.
                    if (model == kModelTac75heV1 && wanted("settings")) {
                        w.show("settingsPage");
                        auto *box = w.item("keyboardChoiceBox");
                        QMetaObject::invokeMethod(box->property("popup").value<QObject *>(), "open");
                        QTest::qWait(400);
                        QVERIFY(w.window->grabWindow().save(QString("%1/chooser-%2-%3.png").arg(out, language, themeName)));
                    }
                }
    }

    // A combo box too narrow for its text ends it in "…" instead of clipping it: Keyboard to use,
    // French, in the narrowest window.
    void comboBoxTextElides()
    {
        KeysWindow w;
        {
            QFile file(w.dir.filePath("language"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("fr");
        }
        QTRY_COMPARE(w.translator.language(), QString("fr"));
        qGuiApp->installTranslator(&w.translator);
        auto cleanup = qScopeGuard([&] { qGuiApp->removeTranslator(&w.translator); });
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.window->resize(w.window->minimumWidth(), w.window->minimumHeight());
        w.window->setProperty("page", PageSettings);
        auto *box = w.item("keyboardChoiceBox");
        QVERIFY(box && box->isVisible());
        auto *text = box->property("contentItem").value<QQuickItem *>();
        QVERIFY(text);
        QCOMPARE(text->property("elide").toInt(), int(Qt::ElideRight));
        // Squeeze it below its text: the text is cut with "…", never drawn past the box.
        box->setWidth(60);
        QTRY_VERIFY(text->property("truncated").toBool());
        QVERIFY(text->property("contentWidth").toReal() <= text->width());
    }

    // Ctrl+1..4 switch profile (Ctrl+4 only with 4 profiles), Ctrl+, opens Settings; all of them
    // but the last do nothing while a calibration runs.
    void profileShortcuts_data()
    {
        QTest::addColumn<int>("profiles");
        QTest::addColumn<int>("key");
        QTest::addColumn<int>("expected");  // profile after the key, 1-based
        QTest::newRow("ctrl1-of-3") << 3 << int(Qt::Key_1) << 1;
        QTest::newRow("ctrl2-of-3") << 3 << int(Qt::Key_2) << 2;
        QTest::newRow("ctrl3-of-3") << 3 << int(Qt::Key_3) << 3;
        QTest::newRow("ctrl4-of-3-does-nothing") << 3 << int(Qt::Key_4) << 2;
        QTest::newRow("ctrl4-of-4") << 4 << int(Qt::Key_4) << 4;
    }
    void profileShortcuts()
    {
        QFETCH(int, profiles);
        QFETCH(int, key);
        QFETCH(int, expected);
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        {
            std::lock_guard lock(w.board.mutex);
            w.board.keyboard.profileCount = profiles;
            w.board.keyboard.profile = 1;  // profile 2, so every target differs from the start
        }
        w.backend.reload();
        QTRY_COMPARE(w.backend.profileCount(), profiles);
        QTRY_COMPARE(w.backend.profile(), 2);
        w.window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w.window));
        QTest::keyClick(w.window, Qt::Key(key), Qt::ControlModifier);
        QTRY_COMPARE(w.backend.profile(), expected);
        QTest::qWait(100);
        QCOMPARE(w.backend.profile(), expected);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void profileShortcutsIgnoredWhileCalibrating()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        {
            std::lock_guard lock(w.board.mutex);
            w.board.keyboard.profileCount = 4;
            w.board.keyboard.profile = 1;
        }
        w.backend.reload();
        QTRY_COMPARE(w.backend.profileCount(), 4);
        QTRY_COMPARE(w.backend.profile(), 2);
        w.window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w.window));
        w.backend.startCalibration();
        QVERIFY(w.backend.calibrating());
        for (int key : {Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_4})
            QTest::keyClick(w.window, Qt::Key(key), Qt::ControlModifier);
        QTest::qWait(150);
        QCOMPARE(w.backend.profile(), 2);
        QVERIFY(w.backend.calibrating());
        w.backend.finishCalibration();
        QTRY_VERIFY(!w.backend.calibrating());
        QTest::keyClick(w.window, Qt::Key_3, Qt::ControlModifier);
        QTRY_COMPARE(w.backend.profile(), 3);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }

    void ctrlCommaOpensSettings()
    {
        KeysWindow w;
        QVERIFY(w.open());
        QTRY_VERIFY(w.backend.ready());
        w.window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(w.window));
        QCOMPARE(w.window->property("page").toInt(), int(PageKeys));
        QTest::keyClick(w.window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_COMPARE(w.window->property("page").toInt(), int(PageSettings));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warningText()));
    }
};

int runAppTests(int argc, char **argv)
{
    AppTests t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_app.moc"
