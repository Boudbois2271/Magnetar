// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend.h"

#include "device.h"
#include "keymap.h"
#include "lights.h"
#include "macro.h"
#include "offline_store.h"
#include "profile_file.h"
#include "report_listener.h"
#include "effect_key_listener.h"
#include "scancodes.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

Backend::Backend(SessionFactory sessions, const QString &stateFile, const QString &settingsFile, QObject *parent)
    : QObject(parent),
      m_stateFile(stateFile.isEmpty() ? akko::defaultStateFile() : stateFile.toStdString()),
      m_settingsFile(settingsFile),
      m_findBoards([] { return akko::findBoards(); })
{
    if (!m_settingsFile.isEmpty()) {
        const QString id = QSettings(m_settingsFile, QSettings::IniFormat).value("keyboard/choice").toString();
        if (akko::findModel(id.toStdString()))
            m_keyboardChoice = id;
    }
    findKeyboards();
    // While the keyboard is unreachable, try again every few seconds, so plugging it in or
    // closing the vendor web app is enough (the interval is set in applyError()).
    connect(&m_retry, &QTimer::timeout, this, &Backend::refresh);
    m_restartWait.setSingleShot(true);
    connect(&m_restartWait, &QTimer::timeout, this, &Backend::refresh);
    m_lastKnownSave.setSingleShot(true);
    m_lastKnownSave.setInterval(1000);
    connect(&m_lastKnownSave, &QTimer::timeout, this, &Backend::saveLastKnown);
    m_reportRead.setSingleShot(true);
    m_reportRead.setInterval(kReportReadMs);
    connect(&m_reportRead, &QTimer::timeout, this, [this] {
        if (m_connected && !m_restarting)
            refresh();
    });

    // The worker calls back on its own thread; hop to this one before touching state.
    m_worker = std::make_unique<DeviceWorker>(
        std::move(sessions),
        [this](const Snapshot &s) { QMetaObject::invokeMethod(this, [this, s] { applyState(s); }, Qt::QueuedConnection); },
        [this](const std::string &e) {
            const QString message = QString::fromStdString(e);
            QMetaObject::invokeMethod(this, [this, message] { applyError(message); }, Qt::QueuedConnection);
        });
    m_worker->setWanted(m_keyboardChoice.toStdString());
    refresh();
}

Backend::~Backend()
{
    if (m_calibrationRun)
        m_calibrationRun->stop = true;  // Finish, so the keyboard types again
    if (m_lastKnownSave.isActive())
        saveLastKnown();
    m_worker.reset();  // joins the thread before the members its callbacks use go away
}

QString Backend::color() const
{
    const auto &l = m_state.lighting;
    return QString::asprintf("#%02x%02x%02x", l[akko::Lighting::Red], l[akko::Lighting::Green],
                             l[akko::Lighting::Blue]);
}

QString Backend::firmware() const
{
    return m_state.firmware ? QString::fromStdString(akko::formatFirmware(m_state.firmware)) : QString();
}

// ---- the keyboard's model, and which keyboard -------------------------------

namespace {

const char *const kActionKindNames[] = {"key",    "mouse",   "consumer", "macro",   "system",
                                        "lighting", "profile", "layer",    "special", "unbound", "unknown"};

const std::pair<akko::AdvancedType, const char *> kAdvancedTypeNames[] = {
    {akko::AdvancedType::Toggle, "toggle"}, {akko::AdvancedType::ModTap, "modTap"},
    {akko::AdvancedType::Dks, "dks"},       {akko::AdvancedType::Socd, "socd"},
    {akko::AdvancedType::MultiPoint, "multiPoint"}, {akko::AdvancedType::Release, "release"},
};

const std::pair<akko::BaseSetting, const char *> kBaseSettingNames[] = {
    {akko::BaseSetting::WinKeyLock, "winKeyLock"},
    {akko::BaseSetting::PollingRate, "pollingRate"},
    {akko::BaseSetting::ComboOptimization, "comboOptimization"},
    {akko::BaseSetting::AdaptiveCalibration, "adaptiveCalibration"},
    {akko::BaseSetting::Debounce, "debounce"},
    {akko::BaseSetting::WasdSwap, "wasdSwap"},
    {akko::BaseSetting::AntiMistouch, "antiMistouch"},
    {akko::BaseSetting::RtStability, "rtStability"},
    {akko::BaseSetting::IdleSleepBt, "idleSleepBt"},
    {akko::BaseSetting::IdleSleep24g, "idleSleep24g"},
    {akko::BaseSetting::DeepSleepBt, "deepSleepBt"},
    {akko::BaseSetting::DeepSleep24g, "deepSleep24g"},
};

// The settings with a property of their own (winKeyLock, pollingRate, …); the others go
// through baseValues / setBaseValue.
bool ownProperty(akko::BaseSetting s)
{
    return s == akko::BaseSetting::WinKeyLock || s == akko::BaseSetting::PollingRate
           || s == akko::BaseSetting::ComboOptimization || s == akko::BaseSetting::AdaptiveCalibration;
}

}  // namespace

const akko::Model &Backend::model() const
{
    const akko::Model *chosen = akko::findModel(m_keyboardChoice.toStdString());
    if (m_state.model && (!chosen || chosen == m_state.model))
        return *m_state.model;  // the last board read, unless another model was picked since
    if (chosen)
        return *chosen;
    return akko::models().front();
}

QString Backend::boardName() const
{
    const akko::Model *chosen = akko::findModel(m_keyboardChoice.toStdString());
    if (m_connected && m_state.model && (!chosen || chosen == m_state.model))
        return QString::fromStdString(m_state.model->name);
    if (chosen)
        return QString::fromStdString(chosen->name);
    return QStringLiteral("Akko TAC75 HE");
}

int Backend::visualiserEffectKey() const
{
    return akko::kEffectKeyCount - 1;
}

QString Backend::usbId() const
{
    return QString::asprintf("%04x:%04x", model().vendorId, model().productId);
}

QVariantList Backend::effects() const
{
    QVariantList list;
    for (const auto &e : model().effects)
        list.append(QVariantMap{{"id", e.id}, {"name", QString::fromStdString(e.name)}});
    return list;
}

QStringList Backend::layerNames() const
{
    QStringList names;
    for (const auto &n : model().layerNames)
        names.append(QString::fromStdString(n));
    return names;
}

QVariantMap Backend::features() const
{
    const akko::Model &m = model();
    QVariantList advanced, actions, base;
    QVariantMap baseMax;
    for (const auto &[type, name] : kAdvancedTypeNames)
        if (m.has(type))
            advanced.append(QString::fromLatin1(name));
    for (auto kind : m.actionKinds)
        actions.append(QString::fromLatin1(kActionKindNames[int(kind)]));
    for (const auto &[setting, name] : kBaseSettingNames)
        if (m.has(setting)) {
            base.append(QString::fromLatin1(name));
            baseMax.insert(QString::fromLatin1(name), m.baseSettingMax(setting));
        }
    return {
        {"profileNames", m.profileNames()},
        {"travel", m.travel},
        {"topDeadZone", m.topDeadZone},
        {"perKeyColors", m.perKeyColors},
        {"mural", m.mural},
        {"visualiser", m.mural || m.visualiserBands > 0},
        {"visualiserBands", m.visualiserBands},
        {"calibration", m.calibration},
        {"layerReset", m.layerReset},
        {"macros", m.macros},
        {"advancedTypes", advanced},
        {"actionKinds", actions},
        {"baseSettings", base},
        {"baseSettingMax", baseMax},
        {"rtStabilityStepMs", m.rtStabilityStepMs},
    };
}

void Backend::setKeyboardChoice(const QString &id)
{
    if (id == m_keyboardChoice || (!id.isEmpty() && !akko::findModel(id.toStdString())))
        return;
    m_keyboardChoice = id;
    if (!m_settingsFile.isEmpty())
        QSettings(m_settingsFile, QSettings::IniFormat).setValue("keyboard/choice", id);
    emit keyboardChoiceChanged();
    const akko::Model *chosen = akko::findModel(id.toStdString());
    if (m_connected && chosen && m_state.model != chosen) {
        m_connected = false;  // another model picked: the board in use is dropped at once
        emit connectionChanged();
    }
    emit modelChanged();  // the name shown without a board follows the choice
    m_capturePending = true;
    if (!m_reconcile.isEmpty() && !m_reconcileBusy) {
        m_reconcile.clear();  // asked again when that board is back
        m_pendingBoard.reset();
        emit reconcileChanged();
    }
    // The next session opens the chosen board: whatever comes back is read whole.
    m_worker->setWanted(id.toStdString());
    refresh();
}

QVariantList Backend::keyboards() const
{
    QVariantList list;
    for (const auto &m : akko::models()) {
        const bool plugged = std::any_of(m_plugged.begin(), m_plugged.end(),
                                         [&](const akko::FoundBoard &b) { return b.model && b.model->id == m.id; });
        list.append(QVariantMap{{"id", QString::fromStdString(m.id)},
                                {"name", QString::fromStdString(m.name)},
                                {"plugged", plugged}});
    }
    return list;
}

void Backend::findKeyboards()
{
    std::vector<akko::FoundBoard> found;
    try {
        found = m_findBoards();
    } catch (const std::exception &) {
        // sysfs unreadable: nothing plugged as far as we can tell
    }
    if (found == m_plugged)
        return;
    m_plugged = std::move(found);
    emit keyboardsChanged();
}

void Backend::setBoardFinder(std::function<std::vector<akko::FoundBoard>()> finder)
{
    m_findBoards = std::move(finder);
    findKeyboards();
}

void Backend::post(const std::string &key, DeviceWorker::Action action)
{
    m_worker->post(key, std::move(action));
}

void Backend::refresh()
{
    // Every batch ends with a full read. Read-only: a held Visualiser stream stays on.
    m_worker->post("refresh", [](akko::Board &, Snapshot &) {}, true);
}

void Backend::reload()
{
    m_worker->invalidateKeymap();
    refresh();
}

QVariantList Backend::layout() const
{
    QVariantList keys;
    for (const auto &k : akko::layout())
        keys.append(QVariantMap{{"id", k.id}, {"x", k.x}, {"y", k.y}, {"w", k.w}});
    return keys;
}

namespace {

QString code(const akko::Action &a)
{
    return QString::fromStdString(akko::actionHex(a));
}

const std::pair<akko::MacroLoop, const char *> kLoopNames[] = {
    {akko::MacroLoop::Times, "times"},
    {akko::MacroLoop::UntilKeyPressed, "untilKeyPressed"},
    {akko::MacroLoop::WhileHeld, "whileHeld"},
};

QVariantMap info(const akko::Action &a)
{
    QVariantMap m{{"code", code(a)}, {"kind", kActionKindNames[int(akko::actionKind(a))]}, {"modifiers", 0}, {"value", 0}};
    switch (akko::actionKind(a)) {
    case akko::ActionKind::Key: {
        const auto c = *akko::keyCombo(a);
        QVariantList keys;
        for (auto k : c.keys)
            keys.append(int(k));
        m["modifiers"] = int(c.modifiers);
        m["keys"] = keys;
        break;
    }
    case akko::ActionKind::Mouse: m["value"] = int(a[1]); break;
    case akko::ActionKind::Consumer:
        m["value"] = int(a[2] << 8 | a[3]);
        if (const auto effect = akko::effectKeyEffect(a))
            m["effect"] = *effect;
        break;
    case akko::ActionKind::Layer: m["value"] = int(a[1]); break;
    case akko::ActionKind::Macro:
        m["value"] = int(a[3]);
        m["loop"] = QString();
        m["count"] = 0;
        if (const auto b = akko::macroBinding(a)) {
            for (const auto &[loop, name] : kLoopNames)
                if (loop == b->loop)
                    m["loop"] = name;
            m["count"] = b->count;
        }
        break;
    case akko::ActionKind::System:
    case akko::ActionKind::Profile: m["value"] = int(a[3]); break;
    case akko::ActionKind::Lighting: m["value"] = int(a[1] << 8 | a[2]); break;
    default: break;
    }
    return m;
}

// The layers the app shows: the model's, as many as the snapshot holds.
int layerCount(const akko::Model &m)
{
    return std::min(m.layerCount(), akko::kLayerCount);
}

bool knownKey(int key)
{
    const auto l = akko::layout();
    return std::any_of(l.begin(), l.end(), [&](const akko::KeyPosition &k) { return k.id == key; });
}

}  // namespace

QVariantMap Backend::actionInfo(const QString &c) const
{
    const auto a = akko::parseAction(c.toStdString());
    return a ? info(*a) : QVariantMap{};
}

QVariantMap Backend::factoryAction(int layer, int key) const
{
    if (layer < 0 || layer >= layerCount(model()) || !knownKey(key))
        return {};
    return info(model().factoryAction(layer, static_cast<std::uint16_t>(key)));
}

QString Backend::keyCode(int usage) const
{
    return usage > 0 && usage <= 0xff ? code(akko::keyAction(static_cast<std::uint8_t>(usage))) : QString();
}

QString Backend::comboCode(int modifiers, const QVariantList &keys) const
{
    std::vector<std::uint8_t> k;
    for (const auto &v : keys) {
        const int u = v.toInt();
        if (u <= 0 || u > 0xff)
            return {};
        k.push_back(static_cast<std::uint8_t>(u));
    }
    if (modifiers < 0 || modifiers > 0xff)
        return {};
    try {
        return code(akko::comboAction(static_cast<std::uint8_t>(modifiers), k));
    } catch (const akko::Error &) {
        return {};
    }
}

QString Backend::mouseCode(int button) const
{
    return button >= 1 && button <= 5 ? code(akko::mouseAction(static_cast<std::uint8_t>(button))) : QString();
}

QString Backend::consumerCode(int usage) const
{
    return usage > 0 && usage <= 0xffff ? code(akko::consumerAction(static_cast<std::uint16_t>(usage))) : QString();
}

QString Backend::layerCode(int layer) const
{
    return layer == 0 || layer == 1 ? code(akko::layerAction(layer)) : QString();
}

QString Backend::unboundCode() const
{
    return code(akko::kUnbound);
}

QString Backend::lightingCode(int target, int step) const
{
    if (target < 0 || target > 4 || step < 0 || step > 2)
        return {};
    return code(akko::lightingAction(static_cast<akko::LightingTarget>(target), static_cast<akko::LightingStep>(step)));
}

QString Backend::lightingToggleCode() const
{
    return code(akko::kLightingToggle);
}

QString Backend::effectKeyCode(int effect) const
{
    return effect >= 0 && effect < akko::kEffectKeyCount ? code(akko::effectKeyAction(effect)) : QString();
}

bool Backend::setKeyAction(int layer, int key, const QString &c)
{
    const auto a = akko::parseAction(c.toStdString());
    if (!a || layer < 0 || layer >= layerCount(model()) || !knownKey(key))
        return false;
    const auto id = static_cast<std::uint16_t>(key);
    const akko::Action action = *a;
    // Keyed per key: clicking through the picker only sends the last choice.
    post("key " + std::to_string(layer) + " " + std::to_string(key), [layer, id, action](akko::Board &kb, Snapshot &s) {
        const akko::Action back = kb.setKey(layer, id, action);
        for (auto &[k, v] : s.keymap[layer])
            if (k == id)
                v = back;
    });
    return true;
}

bool Backend::setKeyActions(int layer, const QVariantList &keys, const QString &c)
{
    if (!akko::parseAction(c.toStdString()) || layer < 0 || layer >= layerCount(model()) || keys.isEmpty())
        return false;
    for (const auto &k : keys)
        if (!knownKey(k.toInt()))
            return false;
    for (const auto &k : keys)
        setKeyAction(layer, k.toInt(), c);
    return true;
}

bool Backend::restoreKeyDefault(int layer, int key)
{
    if (layer < 0 || layer >= layerCount(model()) || !knownKey(key))
        return false;
    return setKeyAction(layer, key, code(model().factoryAction(layer, static_cast<std::uint16_t>(key))));
}

bool Backend::resetLayer(int layer)
{
    if (!model().layerReset || layer < 0 || layer >= layerCount(model()))
        return false;
    post("reset layer " + std::to_string(layer), [layer](akko::Board &kb, Snapshot &s) {
        s.keymap[layer] = kb.resetLayer(layer);
    });
    return true;
}

// ---- travel ----------------------------------------------------------------

namespace {

// Units to mm as the page shows them: 57 → 0.285, not 0.28500000000000003.
double mm(std::uint16_t units)
{
    return std::round(units * akko::kMmPerUnit * 1000) / 1000;
}

struct TravelChange {
    akko::TravelPart part = akko::TravelPart::Actuation;
    std::optional<std::uint16_t> actuation, press, release, deadTop, deadBottom;
    std::optional<bool> rapidTrigger, deadZones;

    void apply(akko::KeyTravel &t) const
    {
        if (actuation)
            t.actuation = *actuation;
        if (rapidTrigger) {
            t.rapidTrigger = *rapidTrigger;
            if (t.rapidTrigger && !press && t.press == 0)
                t.press = akko::kMinRapidTrigger;
            if (t.rapidTrigger && !release && t.release == 0)
                t.release = akko::kMinRapidTrigger;
        }
        if (press)
            t.press = *press;
        if (release)
            t.release = *release;
        if (deadZones)
            t.deadZones = *deadZones;
        if (deadTop)
            t.deadTop = *deadTop;
        if (deadBottom)
            t.deadBottom = *deadBottom;
    }
};

// Reads {field: value} into a change; nullopt if a field is unknown, fields of two parts are
// mixed, or a distance isn't a number.
std::optional<TravelChange> parseChange(const QVariantMap &m)
{
    using P = akko::TravelPart;
    TravelChange c;
    std::optional<P> part;
    for (auto it = m.begin(); it != m.end(); ++it) {
        const QString &f = it.key();
        const P p = f == "actuation"                                           ? P::Actuation
                    : (f == "rapidTrigger" || f == "press" || f == "release") ? P::RapidTrigger
                    : (f == "deadZones" || f == "deadTop" || f == "deadBottom") ? P::DeadZones
                                                                                 : P(-1);
        if (int(p) < 0 || (part && *part != p))
            return std::nullopt;
        part = p;
        if (f == "rapidTrigger" || f == "deadZones") {
            (f == "rapidTrigger" ? c.rapidTrigger : c.deadZones) = it.value().toBool();
            continue;
        }
        bool ok = false;
        const double v = it.value().toDouble(&ok);
        if (!ok || v < 0 || v > 10)
            return std::nullopt;
        const auto units = static_cast<std::uint16_t>(std::lround(v / akko::kMmPerUnit));
        (f == "actuation" ? c.actuation
         : f == "press"   ? c.press
         : f == "release" ? c.release
         : f == "deadTop" ? c.deadTop
                          : c.deadBottom) = units;
    }
    if (!part)
        return std::nullopt;
    c.part = *part;
    return c;
}

void pushTravel(std::vector<Snapshot::TravelUndo> &history, Snapshot::TravelUndo entry)
{
    history.push_back(std::move(entry));
    if (history.size() > Snapshot::kTravelUndoDepth)
        history.erase(history.begin());
}

// Undo and Redo: sends back the last entry of `from` and keeps what it replaced on `to`, so the
// step can be reversed. The entry leaves `from` only once the write worked: a failed step can
// simply be tried again.
void stepTravel(akko::Board &kb, Snapshot &s, std::vector<Snapshot::TravelUndo> &from,
                std::vector<Snapshot::TravelUndo> &to)
{
    const int profile = kb.profile();
    if (from.empty() || from.back().profile != profile)
        return;
    if (s.travelProfile != profile) {
        s.travel = kb.readTravel();
        s.travelProfile = profile;
    }
    const auto entry = from.back();
    Snapshot::TravelUndo reverse{profile, entry.part, {}};
    for (const auto &t : s.travel)  // in keyReadOrder(), like the change itself
        if (std::any_of(entry.before.begin(), entry.before.end(), [&](const auto &b) { return b.key == t.key; }))
            reverse.before.push_back(t);
    const auto back = kb.setTravel(entry.part, entry.before);
    for (auto &t : s.travel)
        for (const auto &b : back)
            if (t.key == b.key)
                t = b;
    from.pop_back();
    pushTravel(to, std::move(reverse));
}

}  // namespace

QVariantMap Backend::travelLimits() const
{
    return {{"minActuation", mm(akko::kMinActuation)}, {"maxActuation", mm(akko::kMaxActuation)},
            {"minRapidTrigger", mm(akko::kMinRapidTrigger)}, {"maxRapidTrigger", mm(akko::kMaxRapidTrigger)},
            {"maxDeadZone", mm(akko::kMaxDeadZone)}, {"step", akko::kMmPerUnit}};
}

bool Backend::changeTravel(const QVariantList &keys, const QVariantMap &change)
{
    const auto c = parseChange(change);
    if (!c || keys.isEmpty() || !travelReady())
        return false;
    std::vector<std::uint16_t> ids;
    for (const auto &k : keys) {
        const int id = k.toInt();
        if (!knownKey(id))
            return false;
        if (std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(static_cast<std::uint16_t>(id));
    }
    // Check against what the page shows; the worker checks again against the board's values.
    for (auto t : m_state.travel)
        if (std::find(ids.begin(), ids.end(), t.key) != ids.end()) {
            c->apply(t);
            if (!akko::travelProblem(t, c->part).empty())
                return false;
        }
    // Not keyed: each change builds on the one before, so none may be merged away.
    post({}, [ids, c = *c](akko::Board &kb, Snapshot &s) {
        const int profile = kb.profile();
        if (s.travelProfile != profile) {
            s.travel = kb.readTravel();
            s.travelProfile = profile;
        }
        std::vector<akko::KeyTravel> before, after;
        for (const auto &t : s.travel)  // in keyReadOrder(), like the vendor app
            if (std::find(ids.begin(), ids.end(), t.key) != ids.end()) {
                before.push_back(t);
                after.push_back(t);
                c.apply(after.back());
            }
        // Kept before writing: if the write fails halfway, Undo can still put the old values back.
        pushTravel(s.travelUndo, {profile, c.part, before});
        s.travelRedo.clear();
        const auto back = kb.setTravel(c.part, after);
        for (auto &t : s.travel)
            for (const auto &b : back)
                if (t.key == b.key)
                    t = b;
    });
    return true;
}

void Backend::undoTravel()
{
    post({}, [](akko::Board &kb, Snapshot &s) { stepTravel(kb, s, s.travelUndo, s.travelRedo); });
}

void Backend::redoTravel()
{
    post({}, [](akko::Board &kb, Snapshot &s) { stepTravel(kb, s, s.travelRedo, s.travelUndo); });
}

// ---- advanced keys ---------------------------------------------------------

namespace {

using akko::AdvancedType;

const std::pair<AdvancedType, const char *> kTypeNames[] = {
    {AdvancedType::Toggle, "toggle"}, {AdvancedType::ModTap, "modTap"},         {AdvancedType::Dks, "dks"},
    {AdvancedType::Socd, "socd"},     {AdvancedType::MultiPoint, "multiPoint"}, {AdvancedType::Release, "release"},
};
const std::pair<akko::SocdMode, const char *> kModeNames[] = {
    {akko::SocdMode::Neutral, "neutral"}, {akko::SocdMode::LastInput, "lastInput"},
    {akko::SocdMode::Key1, "key1"},       {akko::SocdMode::Key2, "key2"},
};

QString slotCode(const akko::Action &a)
{
    return a == akko::kNoAction ? QString() : code(a);
}

QVariantMap toVariant(const akko::AdvancedKey &a)
{
    QVariantMap m{{"key", a.key}};
    for (const auto &[t, name] : kTypeNames)
        if (t == a.type)
            m["type"] = name;
    switch (a.type) {
    case AdvancedType::Toggle:
        m["action"] = code(a.action);
        m["holdMs"] = a.holdMs;
        break;
    case AdvancedType::Release:
        m["action"] = code(a.action);
        break;
    case AdvancedType::ModTap:
        m["action"] = code(a.action);
        m["tap"] = code(a.tap);
        m["holdMs"] = a.holdMs;
        break;
    case AdvancedType::Dks: {
        QVariantList depths, rows;
        for (auto d : a.depths)
            depths.append(mm(d));
        for (const auto &r : a.rows) {
            const auto pattern = akko::dksPatternIndex(r.stages);
            const akko::Action stages{r.stages[0], r.stages[1], r.stages[2], r.stages[3]};
            rows.append(QVariantMap{{"action", slotCode(r.action)},
                                    {"pattern", pattern ? int(*pattern) : -1},
                                    {"stages", code(stages)}});
        }
        m["depths"] = depths;
        m["rows"] = rows;
        break;
    }
    case AdvancedType::Socd:
        m["key2"] = a.key2;
        m["mode"] = QString();
        for (const auto &[mode, name] : kModeNames)
            if (mode == a.mode)
                m["mode"] = name;
        break;
    case AdvancedType::MultiPoint: {
        QVariantList points;
        for (const auto &p : a.points)
            points.append(QVariantMap{{"action", slotCode(p.action)}, {"depth", mm(p.depth)}});
        m["points"] = points;
        break;
    }
    default:
        break;
    }
    return m;
}

std::optional<std::uint16_t> units(const QVariant &v)
{
    bool ok = false;
    const double d = v.toDouble(&ok);
    if (!ok || d < 0 || d > 10)
        return std::nullopt;
    return static_cast<std::uint16_t>(std::lround(d / akko::kMmPerUnit));
}

// "" is an empty slot; anything else must be a code.
std::optional<akko::Action> slotAction(const QVariant &v)
{
    const QString c = v.toString();
    if (c.isEmpty())
        return akko::kNoAction;
    return akko::parseAction(c.toStdString());
}

// The record QML sends, or nullopt if a field is missing or malformed. Range checks are
// advancedProblem()'s.
std::optional<akko::AdvancedKey> fromVariant(const QVariantMap &m)
{
    std::optional<AdvancedType> type;
    for (const auto &[t, name] : kTypeNames)
        if (m.value("type").toString() == name)
            type = t;
    const int key = m.value("key", -1).toInt();
    if (!type || key < 0 || key > 0xffff)
        return std::nullopt;
    akko::AdvancedKey a = akko::makeAdvanced(*type, static_cast<std::uint16_t>(key));
    auto action = [&](const char *field, akko::Action &out) {
        const auto act = slotAction(m.value(field));
        if (act)
            out = *act;
        return act.has_value();
    };
    auto hold = [&] {
        const int ms = m.value("holdMs", -1).toInt();
        a.holdMs = static_cast<std::uint16_t>(std::clamp(ms, 0, 0xffff));
        return ms >= 0;
    };
    switch (*type) {
    case AdvancedType::Toggle:
        if (!action("action", a.action) || !hold())
            return std::nullopt;
        break;
    case AdvancedType::Release:
        if (!action("action", a.action))
            return std::nullopt;
        break;
    case AdvancedType::ModTap:
        if (!action("action", a.action) || !action("tap", a.tap) || !hold())
            return std::nullopt;
        break;
    case AdvancedType::Dks: {
        const auto depths = m.value("depths").toList();
        const auto rows = m.value("rows").toList();
        if (depths.size() != 4 || rows.size() != int(akko::kDksRows))
            return std::nullopt;
        for (int i = 0; i < 4; ++i) {
            const auto u = units(depths[i]);
            if (!u)
                return std::nullopt;
            a.depths[i] = *u;
        }
        for (int i = 0; i < rows.size(); ++i) {
            const auto r = rows[i].toMap();
            const auto act = slotAction(r.value("action"));
            if (!act)
                return std::nullopt;
            a.rows[i].action = *act;
            const int pattern = r.value("pattern", -1).toInt();
            if (pattern >= 0) {
                if (pattern >= int(akko::dksPatterns().size()))
                    return std::nullopt;
                a.rows[i].stages = akko::dksPatternStages(akko::dksPatterns()[std::size_t(pattern)]);
            } else if (*act != akko::kNoAction) {
                // A pattern the editor can't draw: kept as read.
                const auto kept = akko::parseAction(r.value("stages").toString().toStdString());
                if (!kept)
                    return std::nullopt;
                std::copy(kept->begin(), kept->end(), a.rows[i].stages.begin());
            }
        }
        break;
    }
    case AdvancedType::Socd: {
        const int key2 = m.value("key2", -1).toInt();
        std::optional<akko::SocdMode> mode;
        for (const auto &[md, name] : kModeNames)
            if (m.value("mode").toString() == name)
                mode = md;
        if (key2 < 0 || key2 > 0xffff || !mode)
            return std::nullopt;
        a.key2 = static_cast<std::uint16_t>(key2);
        a.mode = *mode;
        break;
    }
    case AdvancedType::MultiPoint:
        for (const auto &v : m.value("points").toList()) {
            const auto p = v.toMap();
            const auto act = slotAction(p.value("action"));
            const auto depth = units(p.value("depth"));
            if (!act || !depth)
                return std::nullopt;
            a.points.push_back({*act, *depth});
        }
        break;
    default:
        return std::nullopt;
    }
    return a;
}

// Puts the board's read-back in the snapshot.
void storeAdvanced(Snapshot &s, std::vector<akko::AdvancedKey> after, int profile)
{
    s.advanced = std::move(after);
    s.advancedProfile = profile;
}

// What a change to these keys replaces: the keys, and the records that cover any of them now. A
// record that covers one of the keys brings its other key in too (a SOCD pair is cleared whole).
Snapshot::AdvancedUndo coveringAdvanced(akko::Board &kb, Snapshot &s, std::vector<std::uint16_t> keys)
{
    const int profile = kb.profile();
    if (s.advancedProfile != profile)
        storeAdvanced(s, kb.readAdvancedKeys(), profile);
    std::vector<akko::AdvancedKey> before;
    for (const auto &a : s.advanced) {
        const auto ids = akko::advancedKeyIds(a);
        if (std::none_of(ids.begin(), ids.end(),
                         [&](auto id) { return std::find(keys.begin(), keys.end(), id) != keys.end(); }))
            continue;
        before.push_back(a);
        for (auto id : ids)
            if (std::find(keys.begin(), keys.end(), id) == keys.end())
                keys.push_back(id);
    }
    return {profile, std::move(keys), std::move(before)};
}

void pushAdvanced(std::vector<Snapshot::AdvancedUndo> &history, Snapshot::AdvancedUndo entry)
{
    history.push_back(std::move(entry));
    if (history.size() > Snapshot::kAdvancedUndoDepth)
        history.erase(history.begin());
}

// Keeps what a change to these keys replaces, before writing: if the write fails halfway, Undo
// can still put the old records back. A new change leaves nothing to redo.
void rememberAdvanced(akko::Board &kb, Snapshot &s, std::vector<std::uint16_t> keys)
{
    pushAdvanced(s.advancedUndo, coveringAdvanced(kb, s, std::move(keys)));
    s.advancedRedo.clear();
}

// Undo and Redo: puts back the last entry of `from` (its keys cleared with 12 00 type 00, then its
// records saved again) and keeps what that replaced on `to`, so the step can be reversed.
// The entry leaves `from` only once both writes worked: a failed step can simply be tried again.
void stepAdvanced(akko::Board &kb, Snapshot &s, std::vector<Snapshot::AdvancedUndo> &from,
                  std::vector<Snapshot::AdvancedUndo> &to)
{
    const int profile = kb.profile();
    if (from.empty() || from.back().profile != profile)
        return;
    const auto entry = from.back();
    auto reverse = coveringAdvanced(kb, s, entry.keys);
    storeAdvanced(s, kb.clearAdvanced(reverse.keys), profile);
    if (!entry.before.empty())
        storeAdvanced(s, kb.setAdvanced(entry.before), profile);
    from.pop_back();
    pushAdvanced(to, std::move(reverse));
}

}  // namespace

// Every DKS row pattern, as lists of {from, to} strokes (stage indexes): QML names them.
static QVariantList dksPatternList()
{
    QVariantList out;
    for (const auto &p : akko::dksPatterns()) {
        QVariantList strokes;
        for (const auto &s : p)
            strokes.append(QVariantMap{{"from", s.from}, {"to", s.to}});
        out.append(QVariant(strokes));
    }
    return out;
}

QVariantMap Backend::advancedLimits() const
{
    return {{"minHoldMs", akko::kMinHoldMs},
            {"maxHoldMs", akko::kMaxHoldMs},
            {"defaultHoldMs", 200},
            {"minDepth", mm(akko::kMinActuation)},
            {"maxDepth", mm(akko::kMaxDksDepth)},
            {"maxPointDepth", mm(akko::kMaxPointDepth)},
            {"step", akko::kMmPerUnit},
            {"dksDepths", QVariantList{1.0, 3.0, 3.0, 1.0}},
            {"pointDepths", QVariantList{0.5, 1.0, 1.5}},
            {"dksPatterns", dksPatternList()}};
}

bool Backend::advancedValid(const QVariantMap &record) const
{
    const auto a = fromVariant(record);
    return a && akko::advancedProblem(*a).empty();
}

bool Backend::saveAdvanced(const QVariantList &records)
{
    if (records.isEmpty() || !advancedReady())
        return false;
    std::vector<akko::AdvancedKey> batch;
    std::vector<std::uint16_t> ids;
    for (const auto &r : records) {
        const auto a = fromVariant(r.toMap());
        if (!a || !akko::advancedProblem(*a).empty())
            return false;
        for (auto id : akko::advancedKeyIds(*a)) {
            if (std::find(ids.begin(), ids.end(), id) != ids.end())
                return false;
            ids.push_back(id);
        }
        batch.push_back(*a);
    }
    // Never replaced in the queue: a later save may be for other keys.
    post("", [batch = std::move(batch), ids = std::move(ids)](akko::Board &kb, Snapshot &s) {
        const int profile = kb.profile();
        rememberAdvanced(kb, s, ids);
        storeAdvanced(s, kb.setAdvanced(batch), profile);
    });
    return true;
}

bool Backend::removeAdvanced(const QVariantList &keys)
{
    if (keys.isEmpty() || !advancedReady())
        return false;
    std::vector<std::uint16_t> ids;
    for (const auto &k : keys) {
        if (!knownKey(k.toInt()))
            return false;
        ids.push_back(static_cast<std::uint16_t>(k.toInt()));
    }
    post("", [ids = std::move(ids)](akko::Board &kb, Snapshot &s) {
        const int profile = kb.profile();
        rememberAdvanced(kb, s, ids);
        storeAdvanced(s, kb.clearAdvanced(ids), profile);
    });
    return true;
}

void Backend::undoAdvanced()
{
    post("", [](akko::Board &kb, Snapshot &s) { stepAdvanced(kb, s, s.advancedUndo, s.advancedRedo); });
}

void Backend::redoAdvanced()
{
    post("", [](akko::Board &kb, Snapshot &s) { stepAdvanced(kb, s, s.advancedRedo, s.advancedUndo); });
}

// ---- macros ----------------------------------------------------------------

namespace {

QVariantMap toVariant(const akko::Macro &m)
{
    QVariantList steps;
    for (const auto &st : m.steps)
        steps.append(QVariantMap{{"press", st.press}, {"usage", int(st.usage)}, {"delay", int(st.delayMs)},
                                {"kind", int(st.kind)}});
    return {{"name", QString::fromStdString(m.name)}, {"size", int(akko::macroSize(m))}, {"steps", steps}};
}

// The record QML sends, or nullopt if a field is missing or out of range. The rest is
// macroProblem()'s.
std::optional<akko::Macro> macroFromVariant(const QVariantMap &r)
{
    if (!r.contains("name") || !r.value("steps").canConvert<QVariantList>())
        return std::nullopt;
    akko::Macro m;
    m.name = r.value("name").toString().toStdString();
    for (const auto &v : r.value("steps").toList()) {
        const auto st = v.toMap();
        bool usageOk = false, delayOk = false;
        const int usage = st.value("usage").toInt(&usageOk);
        const int delay = st.value("delay", akko::kStandardDelayMs).toInt(&delayOk);
        bool kindOk = false;
        const int kind = st.value("kind", akko::kMacroKey).toInt(&kindOk);
        if (!st.contains("press") || !usageOk || !delayOk || !kindOk || usage < 0 || usage > 0xff || delay < 0 ||
            delay > 0xffff || kind < 0 || kind > 0x7f)
            return std::nullopt;
        m.steps.push_back({st.value("press").toBool(), static_cast<std::uint16_t>(delay),
                           static_cast<std::uint8_t>(usage), static_cast<std::uint8_t>(kind)});
    }
    return m;
}

// Reads the macros again if the snapshot's are from another profile.
void freshMacros(akko::Board &kb, Snapshot &s)
{
    const int profile = kb.profile();
    if (s.macrosProfile != profile) {
        s.macros = kb.readMacros();
        s.macrosProfile = profile;
    }
}

}  // namespace

QVariantMap Backend::macroStorage() const
{
    return {{"used", int(akko::macroStorageUsed(m_state.macros))}, {"max", int(akko::kMacroStorage)}};
}

QVariantMap Backend::macroLimits() const
{
    return {{"minName", int(akko::kMinMacroName)}, {"maxName", int(akko::kMaxMacroName)},
            {"standardDelay", int(akko::kStandardDelayMs)}, {"maxDelay", 0xffff},
            {"maxRepeat", akko::kMaxMacroRepeat}, {"keyStep", int(akko::kMacroKey)},
            {"mouseStep", int(akko::kMacroMouse)}, {"leftButton", int(akko::kMacroMouseLeft)},
            {"mouseButtons", QVariantList{int(akko::kMacroMouseLeft), int(akko::kMacroMouseRight),
                                          int(akko::kMacroMouseMiddle), int(akko::kMacroMouseBack),
                                          int(akko::kMacroMouseForward)}}};
}

void Backend::postMacro(DeviceWorker::Action action)
{
    m_macroBusy = true;
    m_macroRan = false;
    emit macroBusyChanged();
    post({}, [this, action = std::move(action)](akko::Board &kb, Snapshot &s) {
        try {
            action(kb, s);
        } catch (...) {
            m_macroRan = true;
            throw;
        }
        m_macroRan = true;
    });
}

void Backend::endMacroBusy()
{
    if (!m_macroBusy)
        return;
    m_macroBusy = false;
    emit macroBusyChanged();
}

bool Backend::macroValid(const QVariantMap &record) const
{
    const auto m = macroFromVariant(record);
    return m && akko::macroProblem(*m).empty();
}

bool Backend::saveMacro(int index, const QVariantMap &record)
{
    const auto m = macroFromVariant(record);
    if (!m || !macrosReady() || index < -1 || index >= int(m_state.macros.size()))
        return false;
    // Check the list the page shows; the worker builds it again from the board's.
    auto list = m_state.macros;
    if (index < 0)
        list.push_back(*m);
    else
        list[index] = *m;
    // Only the record sent must be valid: the others are the board's, and a board that keeps no
    // names (v1) has macros without one until they are named here.
    for (auto &other : list)
        if (other.name.empty())
            other.name = "--";
    if (m_macroBusy || !akko::macroProblem(*m).empty() || !akko::macrosProblem(list).empty())
        return false;
    postMacro([index, macro = *m](akko::Board &kb, Snapshot &s) {
        freshMacros(kb, s);
        auto macros = s.macros;
        if (index < 0)
            macros.push_back(macro);
        else if (index < int(macros.size()))
            macros[index] = macro;
        else
            throw akko::Error("macro " + std::to_string(index + 1) + " is no longer on the keyboard");
        s.macros = kb.writeMacros(macros);
    });
    return true;
}

bool Backend::deleteMacro(int index)
{
    if (m_macroBusy || !macrosReady() || index < 0 || index >= int(m_state.macros.size()))
        return false;
    postMacro([index](akko::Board &kb, Snapshot &s) {
        freshMacros(kb, s);
        if (index >= int(s.macros.size()))
            throw akko::Error("macro " + std::to_string(index + 1) + " is no longer on the keyboard");
        auto done = kb.deleteMacro(index);
        s.macros = std::move(done.macros);
        for (const auto &k : done.keys) {
            if (k.profile >= 0 && k.profile != s.macrosProfile) {
                s.otherProfileKeys.push_back(k);
                continue;
            }
            if (s.keymapProfile == s.macrosProfile)
                for (auto &[id, action] : s.keymap[k.layer])
                    if (id == k.key)
                        action = k.action;
        }
    });
    return true;
}

QString Backend::macroCode(int index, const QString &loop, int count) const
{
    for (const auto &[l, name] : kLoopNames)
        if (loop == name) {
            try {
                return code(akko::macroAction({index, l, l == akko::MacroLoop::Times ? count : 1}));
            } catch (const akko::Error &) {
                return {};
            }
        }
    return {};
}

int Backend::usageForScanCode(int nativeScanCode) const
{
    return usageForEvdev(nativeScanCode - kXkbKeycodeOffset);
}

void Backend::setProfile(int profile)
{
    if (profile < 1 || (m_state.profileCount && profile > m_state.profileCount))
        return;
    post("profile", [profile](akko::Board &kb, Snapshot &) { kb.setProfile(profile - 1); });
}

QStringList Backend::profileNames() const
{
    QStringList names;
    for (const auto &n : m_state.profileNames)
        names.append(n ? QString::fromLatin1(n->data(), qsizetype(n->size())) : QString());
    return names;
}

bool Backend::renameProfile(int profile, const QString &name)
{
    const std::string n = name.toStdString();
    if (!model().profileNames() || profile < 1 || profile > int(m_state.profileNames.size())
        || !akko::profileNameProblem(n, model().maxProfileName).empty())
        return false;
    post({}, [profile, n](akko::Board &kb, Snapshot &s) {
        const auto back = kb.setProfileName(profile - 1, n);
        if (profile <= int(s.profileNames.size()))
            s.profileNames[profile - 1] = back;
    });
    return true;
}

void Backend::setEffect(int effect)
{
    if (!model().effect(effect))
        return;
    post("effect", [effect](akko::Board &kb, Snapshot &) { kb.setEffect(effect); });
}

bool Backend::setColor(const QString &color)
{
    std::array<std::uint8_t, 3> rgb;
    try {
        rgb = akko::parseColor(color.toStdString());
    } catch (const akko::Error &) {
        return false;
    }
    post("color", [rgb](akko::Board &kb, Snapshot &) { akko::setColor(kb, rgb); });
    return true;
}

namespace {

// What writing these keys replaces: their colours now, read again first if the copy is stale.
Snapshot::ColorUndo coveringColors(akko::Board &kb, Snapshot &s, const std::vector<akko::KeyColor> &keys)
{
    const int profile = kb.profile();
    if (s.colorsProfile != profile) {
        s.colors = kb.readColors();
        s.colorsProfile = profile;
    }
    Snapshot::ColorUndo entry{profile, {}};
    for (const auto &c : s.colors)
        if (std::any_of(keys.begin(), keys.end(), [&](const akko::KeyColor &k) { return k.key == c.key; }))
            entry.before.push_back(c);
    return entry;
}

void pushColors(std::vector<Snapshot::ColorUndo> &history, Snapshot::ColorUndo entry)
{
    history.push_back(std::move(entry));
    if (history.size() > Snapshot::kColorUndoDepth)
        history.erase(history.begin());
}

// Writes these colours and puts the board's read-back in the snapshot.
void storeColors(akko::Board &kb, Snapshot &s, const std::vector<akko::KeyColor> &wanted)
{
    const int profile = kb.profile();
    const auto back = kb.setColors(wanted);
    for (auto &c : s.colors)
        for (const auto &b : back)
            if (c.key == b.key)
                c = b;
    for (const auto &b : back)
        s.colorsWritten.emplace_back(profile, b);
}

// A new change: keeps what it replaces first (Undo works even if the write fails halfway), and
// leaves nothing to redo. Every colour write goes through here or stepColors.
void writeColors(akko::Board &kb, Snapshot &s, const std::vector<akko::KeyColor> &wanted)
{
    pushColors(s.colorUndo, coveringColors(kb, s, wanted));
    s.colorRedo.clear();
    storeColors(kb, s, wanted);
}

// Undo and Redo: writes back the last entry of `from` and keeps what that replaced on `to`. The
// entry leaves `from` only once the write worked, so a failed step can be tried again.
void stepColors(akko::Board &kb, Snapshot &s, std::vector<Snapshot::ColorUndo> &from,
                std::vector<Snapshot::ColorUndo> &to)
{
    if (from.empty() || from.back().profile != kb.profile())
        return;
    const auto entry = from.back();
    auto reverse = coveringColors(kb, s, entry.before);
    storeColors(kb, s, entry.before);
    from.pop_back();
    pushColors(to, std::move(reverse));
}

}  // namespace

bool Backend::setKeyColors(const QVariantList &keys, const QString &color)
{
    std::array<std::uint8_t, 3> rgb;
    try {
        rgb = akko::parseColor(color.toStdString());
    } catch (const std::exception &) {
        return false;
    }
    if (keys.isEmpty() || !colorsReady())
        return false;
    std::vector<std::uint16_t> ids;
    for (const auto &k : keys) {
        const int id = k.toInt();
        if (!knownKey(id))
            return false;
        if (std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(static_cast<std::uint16_t>(id));
    }
    // Not keyed: two colours on different keys must both be sent.
    post({}, [ids, rgb](akko::Board &kb, Snapshot &s) {
        std::vector<akko::KeyColor> wanted;
        for (const auto id : akko::keyReadOrder())  // like the vendor app
            if (std::find(ids.begin(), ids.end(), id) != ids.end())
                wanted.push_back({id, rgb});
        writeColors(kb, s, wanted);
    });
    return true;
}

void Backend::undoColors()
{
    post({}, [](akko::Board &kb, Snapshot &s) { stepColors(kb, s, s.colorUndo, s.colorRedo); });
}

void Backend::redoColors()
{
    post({}, [](akko::Board &kb, Snapshot &s) { stepColors(kb, s, s.colorRedo, s.colorUndo); });
}

// ---- saved copy of the key colours ------------------------------------------
// One INI group per profile ("profile1"…), key "colors": "kk:rrggbb" for each key, in hex.

namespace {

QString colorsText(const std::vector<akko::KeyColor> &colors)
{
    QStringList out;
    for (const auto &c : colors)
        out << QString::asprintf("%02x:%02x%02x%02x", c.key, c.rgb[0], c.rgb[1], c.rgb[2]);
    return out.join(' ');
}

std::vector<akko::KeyColor> colorsFromText(const QString &text)
{
    std::vector<akko::KeyColor> out;
    for (const auto &item : text.split(' ', Qt::SkipEmptyParts)) {
        const auto parts = item.split(':');
        bool keyOk = false, rgbOk = false;
        const uint key = parts.value(0).toUInt(&keyOk, 16);
        const uint rgb = parts.value(1).toUInt(&rgbOk, 16);
        if (parts.size() != 2 || !keyOk || !rgbOk || key > 0xffff || rgb > 0xffffff)
            return {};  // a damaged copy is no copy
        out.push_back({std::uint16_t(key), {std::uint8_t(rgb >> 16), std::uint8_t(rgb >> 8), std::uint8_t(rgb)}});
    }
    return out;
}

// The same colours on the same keys, whatever the order.
bool sameColors(std::vector<akko::KeyColor> a, std::vector<akko::KeyColor> b)
{
    const auto byKey = [](const akko::KeyColor &x, const akko::KeyColor &y) { return x.key < y.key; };
    std::sort(a.begin(), a.end(), byKey);
    std::sort(b.begin(), b.end(), byKey);
    return a == b;
}

}  // namespace

void Backend::setColorBackupFile(const QString &file)
{
    m_colorBackupFile = file;
    m_colorBackup.clear();
    if (file.isEmpty())
        return;
    QSettings f(file, QSettings::IniFormat);
    for (const auto &group : f.childGroups()) {
        bool ok = false;
        const int profile = group.mid(7).toInt(&ok) - 1;
        if (group.startsWith("profile") && ok && profile >= 0) {
            auto colors = colorsFromText(f.value(group + "/colors").toString());
            if (!colors.empty())
                m_colorBackup[profile] = std::move(colors);
        }
    }
}

void Backend::saveColorBackup(int profile)
{
    if (m_colorBackupFile.isEmpty())
        return;
    QSettings f(m_colorBackupFile, QSettings::IniFormat);
    f.setValue(QString("profile%1/colors").arg(profile + 1), colorsText(m_colorBackup[profile]));
}

// The saved copy is the last layout known good: the first full read of a profile, then every
// colour the app wrote (its read-back), key by key. A read that differs from it (another tool,
// or the board resetting keys on its own) never replaces it: the page offers to restore the
// copy, or to keep the board's colours instead.
void Backend::updateColorBackup(const Snapshot &s)
{
    if (m_colorBackupFile.isEmpty())
        return;
    std::map<int, bool> changed;
    for (const auto &[profile, written] : s.colorsWritten) {
        auto it = m_colorBackup.find(profile);
        if (it == m_colorBackup.end())
            continue;  // no copy yet: the full read below makes it
        for (auto &c : it->second)
            if (c.key == written.key && c != written) {
                c = written;
                changed[profile] = true;
            }
    }
    if (s.colorsProfile >= 0 && !s.colors.empty() && !m_colorBackup.count(s.colorsProfile)) {
        m_colorBackup[s.colorsProfile] = s.colors;
        changed[s.colorsProfile] = true;
    }
    for (const auto &[profile, yes] : changed)
        saveColorBackup(profile);
}

bool Backend::savedColorsDiffer() const
{
    if (m_state.colorsProfile < 0)
        return false;
    const auto it = m_colorBackup.find(m_state.colorsProfile);
    return it != m_colorBackup.end() && !sameColors(it->second, m_state.colors);
}

void Backend::restoreSavedColors()
{
    if (!savedColorsDiffer())
        return;
    const int profile = m_state.colorsProfile;
    const auto saved = m_colorBackup.at(profile);
    post({}, [profile, saved](akko::Board &kb, Snapshot &s) {
        if (kb.profile() != profile)
            return;  // the board moved on to another profile meanwhile
        coveringColors(kb, s, {});  // the board's colours now, read again if stale
        std::vector<akko::KeyColor> wanted;
        for (const auto id : akko::keyReadOrder())
            for (const auto &c : saved)
                if (c.key == id
                    && std::find(s.colors.begin(), s.colors.end(), c) == s.colors.end())
                    wanted.push_back(c);  // only the keys that differ
        if (!wanted.empty())
            writeColors(kb, s, wanted);
    });
}

void Backend::keepBoardColors()
{
    if (!savedColorsDiffer())
        return;
    m_colorBackup[m_state.colorsProfile] = m_state.colors;
    saveColorBackup(m_state.colorsProfile);
    emit stateChanged();
}

void Backend::setRainbow(bool on)
{
    post("rainbow", [on](akko::Board &kb, Snapshot &) { akko::setRainbow(kb, on); });
}

void Backend::setBrightness(int value)
{
    const std::string file = m_stateFile;
    post("brightness", [value, file](akko::Board &kb, Snapshot &) { akko::setBrightness(kb, value, file); });
}

void Backend::setSpeed(int value)
{
    post("speed", [value](akko::Board &kb, Snapshot &) { akko::setSpeed(kb, value); });
}

void Backend::setLightsOn(bool on)
{
    const std::string file = m_stateFile;
    const auto action = on ? akko::LightsAction::On : akko::LightsAction::Off;
    post("lights", [action, file](akko::Board &kb, Snapshot &) { akko::switchLights(kb, action, file); });
}

void Backend::toggleLights()
{
    // Not keyed: two quick toggles must both happen, not merge into one.
    const std::string file = m_stateFile;
    post({}, [file](akko::Board &kb, Snapshot &) { akko::switchLights(kb, akko::LightsAction::Toggle, file); });
}

QVariantList Backend::pollingRates() const
{
    QVariantList rates;
    if (model().has(akko::BaseSetting::PollingRate))
        for (int hz : model().pollingRates)
            rates.append(hz);
    std::sort(rates.begin(), rates.end(), [](const QVariant &a, const QVariant &b) { return a.toInt() < b.toInt(); });
    return rates;
}

void Backend::setWinKeyLock(bool on)
{
    post("winKeyLock", [on](akko::Board &kb, Snapshot &) { kb.setBaseSetting(akko::BaseSetting::WinKeyLock, on); });
}

void Backend::setComboOptimization(bool on)
{
    post("comboOptimization",
         [on](akko::Board &kb, Snapshot &) { kb.setBaseSetting(akko::BaseSetting::ComboOptimization, on); });
}

void Backend::setAdaptiveCalibration(bool on)
{
    post("adaptiveCalibration",
         [on](akko::Board &kb, Snapshot &) { kb.setBaseSetting(akko::BaseSetting::AdaptiveCalibration, on); });
}

bool Backend::setPollingRate(int hz)
{
    const int code = model().has(akko::BaseSetting::PollingRate) ? model().pollingRateCode(hz) : -1;
    if (code < 0)
        return false;
    post("pollingRate", [code](akko::Board &kb, Snapshot &s) {
        s.base.pollingRate = kb.setBaseSetting(akko::BaseSetting::PollingRate, static_cast<std::uint8_t>(code));
        s.restarting = !s.offline;  // the app's copy doesn't restart
    });
    return true;
}

QVariantMap Backend::baseValues() const
{
    QVariantMap values;
    for (const auto &[setting, name] : kBaseSettingNames)
        if (!ownProperty(setting))
            values.insert(QString::fromLatin1(name), akko::baseValue(m_state.base, setting));
    return values;
}

bool Backend::setBaseValue(const QString &name, int value)
{
    const auto it = std::find_if(std::begin(kBaseSettingNames), std::end(kBaseSettingNames),
                                 [&](const auto &e) { return name == QLatin1String(e.second); });
    if (it == std::end(kBaseSettingNames) || ownProperty(it->first) || !model().has(it->first) || value < 0
        || value > model().baseSettingMax(it->first))
        return false;
    const akko::BaseSetting setting = it->first;
    post(it->second, [setting, value](akko::Board &kb, Snapshot &) { kb.setBaseSetting(setting, value); });
    return true;
}

QString Backend::classifyError(const QString &message)
{
    if (message.startsWith("keyboard not found"))
        return "notFound";
    if (message.startsWith("no permission"))
        return "permission";
    if (message.startsWith("keyboard busy"))
        return "busy";
    if (message.startsWith("no response") || message.startsWith("keyboard disconnected"))
        return "noResponse";
    return "other";
}

void Backend::applyState(const Snapshot &s)
{
    // The batch that ran the macro write is read back: once s is shown, another may go.
    const auto macroDone = qScopeGuard([this, done = m_macroBusy && m_macroRan] {
        if (done)
            endMacroBusy();
    });
    const akko::Model *chosen = akko::findModel(m_keyboardChoice.toStdString());
    if (chosen && s.model != chosen)
        return;  // read before another model was picked: the next batch says how that one is
    if (s.restarting) {
        // Keep showing what is on screen, with the new polling rate, until the board is back.
        m_state.base.pollingRate = s.base.pollingRate;
        m_restarting = true;
        m_restartClock.start();
        m_restartWait.start(kRestartWaitMs);
        emit connectionChanged();
        emit stateChanged();
        return;
    }
    const bool wasRestarting = std::exchange(m_restarting, false);
    const akko::Model *modelBefore = m_state.model;
    const bool wasConnected = m_connected;
    const bool wasOffline = std::exchange(m_offline, s.offline);
    // Another board than the last state's, with no error between (Automatic, the board in use
    // unplugged before its udev event came): it is read whole and compared like a plugged one.
    if (!s.offline && modelBefore && (s.model != modelBefore || s.found.identity != m_state.found.identity))
        m_capturePending = true;
    m_state = s;
    m_keymap.clear();
    if (s.keymapProfile >= 0)
        for (const auto &layer : s.keymap) {
            QVariantMap keys;
            for (const auto &[id, action] : layer)
                keys.insert(QString::number(id), info(action));
            m_keymap.append(keys);
        }
    m_travel.clear();
    if (s.travelProfile >= 0)
        for (const auto &t : s.travel)
            m_travel.insert(QString::number(t.key),
                            QVariantMap{{"actuation", mm(t.actuation)}, {"rapidTrigger", t.rapidTrigger},
                                        {"press", mm(t.press)}, {"release", mm(t.release)},
                                        {"deadZones", t.deadZones}, {"deadTop", mm(t.deadTop)},
                                        {"deadBottom", mm(t.deadBottom)}});
    m_advanced.clear();
    if (s.advancedProfile >= 0)
        for (const auto &a : s.advanced)
            m_advanced.append(toVariant(a));
    if (!s.offline)
        updateColorBackup(s);  // the saved copy follows the board, not the app's copy
    m_colors.clear();
    if (s.colorsProfile >= 0)
        for (const auto &c : s.colors)
            m_colors.insert(QString::number(c.key),
                            QString::asprintf("#%02x%02x%02x", c.rgb[0], c.rgb[1], c.rgb[2]));
    m_macros.clear();
    if (s.macrosProfile >= 0)
        for (const auto &m : s.macros)
            m_macros.append(toVariant(m));
    m_ready = true;
    if (s.offline) {
        // The app's copy: the board is still not found, and still looked for.
        m_retry.start(m_hotplugWatched ? kHotplugFallbackMs : kRetryMs);
        m_capturePending = true;
        if (wasConnected || !wasOffline || m_errorKind != "notFound") {
            m_connected = false;
            m_errorKind = "notFound";
            m_errorDetail = "keyboard not found (is it plugged in?)";
            findKeyboards();
            emit connectionChanged();
        }
        if (modelBefore != m_state.model || wasConnected)
            emit modelChanged();
        updateAppChanged();
        emit stateChanged();
        return;
    }
    m_retry.stop();
    if (m_reports)
        m_reports->open(s.found);
    if (m_effectKeys)
        m_effectKeys->open(s.found);
    if (wasRestarting || !m_connected || !m_errorKind.isEmpty() || wasOffline) {
        m_connected = true;
        m_errorKind.clear();
        m_errorDetail.clear();
        emit connectionChanged();
    }
    if (!wasConnected)
        findKeyboards();
    if (modelBefore != m_state.model || !wasConnected)
        emit modelChanged();
    emit stateChanged();
    if (m_store && m_capturePending && !m_capturing)
        startCapture();
    else
        trackLastKnown(s);
}

void Backend::keyboardAdded()
{
    m_plugClock.start();
    findKeyboards();
    if (!m_connected || m_restarting)
        refresh();
}

void Backend::keyboardRemoved(const QString &node)
{
    findKeyboards();
    // While the board restarts (polling rate) it drops off USB on purpose: that has its own wait.
    if (!m_connected || m_restarting || node != QString::fromStdString(m_state.path))
        return;
    m_worker->invalidateKeymap();  // whatever comes back is read whole
    applyError("keyboard not found (is it plugged in?)");
}

void Backend::setEffectKeyListener(EffectKeyListener *listener)
{
    m_effectKeys = listener;
    if (m_ready)
        listener->open(m_state.found);
}

void Backend::setReportListener(ReportListener *listener)
{
    m_reports = listener;
    connect(listener, &ReportListener::brightnessReported, this, &Backend::brightnessReported);
    connect(listener, &ReportListener::boardReported, this, &Backend::boardReported);
    connect(listener, &ReportListener::lost, this, [this] {
        if (m_connected && !m_restarting)
            refresh();  // a read: fails if it was unplugged, reopens the listener if it's back
    });
    // A change the board reported without its value: read the board once the burst is over.
    connect(listener, &ReportListener::changed, this, [this] {
        if (m_ready)
            m_reportRead.start();
    });
    if (m_ready)
        listener->open(m_state.found);
}

void Backend::brightnessReported(int value)
{
    auto &b = m_state.lighting[akko::Lighting::Brightness];
    if (!m_ready || b == value)
        return;
    b = static_cast<std::uint8_t>(value);
    emit stateChanged();
}

void Backend::boardReported(const akko::BoardReport &report)
{
    if (!m_ready)
        return;
    using Kind = akko::BoardReport::Kind;
    auto &l = m_state.lighting;
    const auto before = l;
    switch (report.kind) {
    case Kind::Brightness:
        brightnessReported(report.value);
        return;
    case Kind::Effect:
        l[akko::Lighting::Effect] = report.value;
        break;
    case Kind::Speed:
        l[akko::Lighting::Speed] = report.value;
        break;
    case Kind::Color:
        l[akko::Lighting::ColorMode] = report.value;
        l[akko::Lighting::Red] = report.rgb[0];
        l[akko::Lighting::Green] = report.rgb[1];
        l[akko::Lighting::Blue] = report.rgb[2];
        break;
    case Kind::Profile:
        break;  // the read below brings the new profile's keymap along with it
    }
    if (l.bytes != before.bytes)
        emit stateChanged();
    if (report.kind != Kind::Speed)
        m_reportRead.start();  // restarted by each report of a burst
}

int Backend::calibrationFull() const
{
    return int(std::count_if(m_calibrationDepth.begin(), m_calibrationDepth.end(),
                             [](const QVariant &v) { return v.toInt() >= kCalibrationFull; }));
}

void Backend::startCalibration()
{
    if (m_calibrationRun)
        return;
    auto run = std::make_shared<CalibrationRun>();
    m_calibrationRun = run;
    m_calibrating = true;
    m_calibrationDepth.clear();
    emit calibrationChanged();
    post({}, [this, run](akko::Board &kb, Snapshot &) {
        const auto before = kb.readCalibration();
        QMetaObject::invokeMethod(this, [this, before] {
            m_calibrationBefore.clear();
            for (const auto &k : before)
                m_calibrationBefore[k.key] = k;
        }, Qt::QueuedConnection);
        kb.calibrate([run] { return !run->stop; }, [this](std::span<const akko::CalibrationSample> s) {
            std::vector<akko::CalibrationSample> samples(s.begin(), s.end());
            QMetaObject::invokeMethod(this, [this, samples] {
                bool changed = false;
                for (const auto &x : samples) {
                    const auto it = m_calibrationBefore.find(x.key);
                    if (it == m_calibrationBefore.end() || it->second.rest <= it->second.bottom)
                        continue;
                    const double range = it->second.rest - it->second.bottom;
                    const int depth = int(std::clamp((it->second.rest - double(x.lowest)) / range * 100.0, 0.0, 100.0));
                    const QString id = QString::number(x.key);
                    if (m_calibrationDepth.value(id, -1).toInt() != depth) {
                        m_calibrationDepth[id] = depth;
                        changed = true;
                    }
                }
                if (changed)
                    emit calibrationChanged();
            }, Qt::QueuedConnection);
        });
        const auto after = kb.readCalibration();
        int saved = 0;
        for (std::size_t i = 0; i < after.size() && i < before.size(); ++i)
            saved += after[i].bottom != before[i].bottom;
        QMetaObject::invokeMethod(this, [this, saved] {
            m_calibrationSaved = saved;
            emit calibrationChanged();
        }, Qt::QueuedConnection);
    });
}

void Backend::finishCalibration()
{
    if (!m_calibrationRun)
        return;
    m_calibrationRun->stop = true;
    m_calibrationRun.reset();
    m_calibrating = false;
    emit calibrationChanged();
}

void Backend::applyError(const QString &message)
{
    endMacroBusy();  // the batch failed or was dropped: the write ran or never will
    if (m_profileFileBusy) {
        // The batch failed before the save or restore could say how it went.
        QVariantMap result = m_profileFilePending;
        result["ok"] = false;
        result["refusal"] = "failed";
        result["detail"] = message;
        profileFileDone(result);
    }
    if (m_calibrationRun)
        finishCalibration();  // the session ended with the batch (Finish was sent)
    if (m_restarting && m_restartClock.elapsed() < kRestartGiveUpMs) {
        m_restartWait.start(300);  // not back yet: try again soon, without the error banner
        return;
    }
    if (std::exchange(m_restarting, false))
        emit connectionChanged();
    const bool wasConnected = std::exchange(m_connected, false);
    m_offline = false;
    const QString kind = classifyError(message);
    if (m_capturing || kind == "notFound")
        m_capturePending = true;  // whatever comes back is read whole and compared again
    m_capturing = false;
    if (m_reconcileBusy) {
        m_reconcileBusy = false;
        m_reconcileError = message;
        emit reconcileChanged();
    }
    if (kind == "notFound" && !m_reconcile.isEmpty()) {
        m_reconcile.clear();  // asked again when the board is back
        m_reconcileError.clear();
        m_pendingBoard.reset();
        emit reconcileChanged();
    }
    // Just plugged in: udev announces one of the board's nodes before its rules gave the seat
    // user the others, so the first opens can be refused. Keep saying "connecting" and try again
    // soon; only a refusal that outlasts the grace is a missing udev rule.
    const bool settling = kind == "permission" && m_errorKind != "permission" && m_plugClock.isValid()
                          && m_plugClock.elapsed() < kPlugGraceMs;
    m_errorKind = settling ? QString() : kind;
    m_errorDetail = settling ? QString() : message;
    findKeyboards();
    if (wasConnected)
        emit modelChanged();  // the name shown falls back to the choice
    // Unplugged with a udev watch running: the watch says when it's back; retry rarely, in case
    // an event is missed. Busy, permission and other errors get no udev event: retry often.
    m_retry.start(settling ? kPlugRetryMs
                  : m_hotplugWatched && m_errorKind == "notFound" ? kHotplugFallbackMs : kRetryMs);
    emit connectionChanged();
}

// ---- profile backup --------------------------------------------------------

namespace {

QString localPath(const QUrl &file)
{
    return file.isLocalFile() ? file.toLocalFile() : file.toString();
}

// What a full profile read gave, so the pages show it too (worker thread).
void storeProfile(Snapshot &s, const akko::ProfileData &d, int profile)
{
    s.keymap = d.keymap;
    s.keymapProfile = profile;
    s.travel = d.travel;
    s.travelProfile = profile;
    s.advanced = d.advanced;
    s.advancedProfile = profile;
    s.colors = d.colors;
    s.colorsProfile = profile;
    s.macros = d.macros;
    s.macrosProfile = profile;
    if (profile >= 0 && profile < int(s.profileNames.size()))
        s.profileNames[profile] = d.name;
}

bool writeFile(const QString &path, const QByteArray &bytes, QString *error)
{
    QSaveFile f(path);
    if (f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit())
        return true;
    *error = f.errorString();
    return false;
}

// Keeps the profile as it is now in dir; returns the file, empty if it couldn't be written. Only
// the newest Backend::kAutoBackups files are kept.
QString writeAutoBackup(const QString &dir, const akko::ProfileData &d, int profile, std::uint16_t firmware,
                        const akko::Model &model)
{
    if (!QDir().mkpath(dir))
        return {};
    const QString path = QDir(dir).filePath(QStringLiteral("profile-%1-%2.json")
                                                .arg(profile + 1)
                                                .arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz")));
    QString error;
    if (!writeFile(path, profileFileJson(d, profile, firmware, model), &error))
        return {};
    const auto old = QDir(dir).entryInfoList({"profile-*.json"}, QDir::Files, QDir::Time);
    for (qsizetype i = Backend::kAutoBackups; i < old.size(); ++i)
        QFile::remove(old[i].filePath());
    return path;
}

// The profile as the file means it: a stock name stays as the board has it, and the board keeps
// 1 ms on every macro's last step.
akko::ProfileData expected(akko::ProfileData want, const akko::ProfileData &now)
{
    if (!want.name)
        want.name = now.name;
    for (auto &m : want.macros)
        m = akko::normalizedMacro(m);
    return want;
}

}  // namespace

QString Backend::profileFileName() const
{
    const int p = m_state.profile;
    QString name = p < int(m_state.profileNames.size()) && m_state.profileNames[p]
                       ? QString::fromStdString(*m_state.profileNames[p])
                       : QStringLiteral("profile-%1").arg(p + 1);
    name = name.trimmed().replace(QRegularExpression("[^A-Za-z0-9_.-]+"), "-");
    return QStringLiteral("magnetar-%1-%2.json").arg(name, QDate::currentDate().toString(Qt::ISODate));
}

void Backend::profileFileDone(QVariantMap result)
{
    m_profileFileBusy = false;
    m_profileFilePending.clear();
    const QString action = result.value("action").toString();
    // A restore that stopped partway can be undone too: its backup was written first.
    if (action == "restore" && !result.value("backup").toString().isEmpty())
        m_undoBackup = result.value("backup").toString();
    else if (action == "undo" && result.value("ok").toBool())
        m_undoBackup.clear();
    m_profileFileResult = result;
    emit profileFileChanged();
}

void Backend::saveProfileFile(const QUrl &file)
{
    const QString path = localPath(file);
    if (m_profileFileBusy || path.isEmpty())
        return;
    QVariantMap result{{"action", "save"}, {"file", path}, {"ok", false}, {"scope", "profile"}};
    m_profileFileBusy = true;
    m_profileFilePending = result;
    emit profileFileChanged();
    post({}, [this, path, result](akko::Board &kb, Snapshot &s) mutable {
        const int profile = kb.profile();
        const auto d = akko::readProfile(kb, profile);
        storeProfile(s, d, profile);
        QString error;
        if (writeFile(path, profileFileJson(d, profile, kb.firmwareVersion(), kb.model()), &error)) {
            result["ok"] = true;
        } else {
            result["refusal"] = "unwritable";
            result["detail"] = error;
        }
        QMetaObject::invokeMethod(this, [this, result] { profileFileDone(result); }, Qt::QueuedConnection);
    });
}

void Backend::restoreProfileFile(const QUrl &file)
{
    restoreFrom(localPath(file), "restore", "profile");
}

void Backend::restoreKeyboardFile(const QUrl &file)
{
    restoreFrom(localPath(file), "restore", "keyboard");
}

void Backend::undoRestore()
{
    if (!m_undoBackup.isEmpty())
        restoreFrom(m_undoBackup, "undo", {});
}

// scope: what the file must hold ("profile" or "keyboard"); empty = either (an automatic backup).
void Backend::restoreFrom(const QString &path, const QString &action, const QString &scope)
{
    if (m_profileFileBusy || path.isEmpty())
        return;
    QVariantMap result{{"action", action}, {"file", path}, {"ok", false}, {"scope", scope}};
    auto refuse = [&](const QString &refusal, const QString &detail) {
        result["refusal"] = refusal;
        result["detail"] = detail;
        profileFileDone(result);
    };
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return refuse("unreadable", f.errorString());
    const QByteArray bytes = f.readAll();
    const bool keyboardFile = bytes.contains(QByteArray("\"") + kKeyboardFileFormat + "\"");
    result["scope"] = keyboardFile ? "keyboard" : "profile";
    if (scope == "keyboard" && !keyboardFile)
        return refuse("notKeyboard", {});
    if (m_profileBackupDir.isEmpty())
        return refuse("backupFailed", "no folder for automatic backups");
    if (keyboardFile) {
        // Checked against the board read last; the worker checks the board it finds again.
        const auto read = parseKeyboardFile(bytes, model());
        if (!read.data)
            return refuse(read.refusal == "notProfile" ? "notKeyboard" : read.refusal, read.detail);
        return restoreKeyboardFrom(*read.data, result);
    }
    const auto read = parseProfileFile(bytes, model());
    if (!read.data)
        return refuse(read.refusal, read.detail);

    m_profileFileBusy = true;
    m_profileFilePending = result;
    emit profileFileChanged();
    const akko::ProfileData want = *read.data;
    const QString dir = m_profileBackupDir;
    const akko::Model *fileModel = &model();
    post({}, [this, want, dir, result, fileModel](akko::Board &kb, Snapshot &s) mutable {
        auto report = [this](const QVariantMap &r) {
            QMetaObject::invokeMethod(this, [this, r] { profileFileDone(r); }, Qt::QueuedConnection);
        };
        if (&kb.model() != fileModel) {  // another keyboard since the file was read
            result["refusal"] = "otherDevice";
            result["detail"] = QString::fromStdString(kb.model().name);
            return report(result);
        }
        const int profile = kb.profile();
        const auto now = akko::readProfile(kb, profile);
        storeProfile(s, now, profile);
        std::vector<akko::RestoreStep> steps;
        try {
            steps = akko::planRestore(want, now, kb.model());
        } catch (const akko::Error &e) {
            result["refusal"] = "badValue";
            result["detail"] = QString::fromStdString(e.what());
            return report(result);
        }
        result["changes"] = int(steps.size());
        if (steps.empty()) {
            result["ok"] = true;
            return report(result);
        }
        const QString backup = writeAutoBackup(dir, now, profile, kb.firmwareVersion(), kb.model());
        if (backup.isEmpty()) {
            result["refusal"] = "backupFailed";
            result["detail"] = "couldn't write in " + dir;
            return report(result);
        }
        result["backup"] = backup;
        // The undo histories describe the profile before: they go.
        s.travelUndo.clear();
        s.travelRedo.clear();
        s.advancedUndo.clear();
        s.advancedRedo.clear();
        s.colorUndo.clear();
        s.colorRedo.clear();
        try {
            akko::applyRestore(kb, profile, want, steps);
        } catch (const std::exception &e) {
            result["refusal"] = "failed";
            result["detail"] = QString::fromUtf8(e.what());
            report(result);
            throw;  // the batch fails: the error shows and everything is read again
        }
        // Everything again, so the pages show only what the board kept.
        const auto after = akko::readProfile(kb, profile);
        storeProfile(s, after, profile);
        for (const auto &c : after.colors)
            s.colorsWritten.push_back({profile, c});
        result["ok"] = true;
        result["matches"] = after == expected(want, now);
        report(result);
    });
}

// ---- the whole keyboard ----------------------------------------------------

namespace {

// Keeps the whole keyboard as it is now in dir, like writeAutoBackup.
QString writeKeyboardBackup(const QString &dir, const akko::KeyboardData &d, std::uint16_t firmware,
                            const akko::Model &model)
{
    if (!QDir().mkpath(dir))
        return {};
    const QString path = QDir(dir).filePath(
        QStringLiteral("keyboard-%1.json").arg(QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz")));
    QString error;
    if (!writeFile(path, keyboardFileJson(d, firmware, model), &error))
        return {};
    const auto old = QDir(dir).entryInfoList({"keyboard-*.json"}, QDir::Files, QDir::Time);
    for (qsizetype i = Backend::kAutoBackups; i < old.size(); ++i)
        QFile::remove(old[i].filePath());
    return path;
}

// What the active profile holds after a whole-keyboard read, so the pages show it too.
void storeKeyboard(Snapshot &s, const akko::KeyboardData &d)
{
    if (d.active < 0 || d.active >= int(d.profiles.size()))
        return;
    s.profileNames.clear();
    for (const auto &p : d.profiles)
        s.profileNames.push_back(p.name);
    storeProfile(s, d.profiles[std::size_t(d.active)], d.active);
}

akko::KeyboardData expectedKeyboard(akko::KeyboardData want, const akko::KeyboardData &now)
{
    for (std::size_t p = 0; p < want.profiles.size() && p < now.profiles.size(); ++p)
        want.profiles[p] = expected(want.profiles[p], now.profiles[p]);
    return want;
}

void dropUndo(Snapshot &s)
{
    s.travelUndo.clear();
    s.travelRedo.clear();
    s.advancedUndo.clear();
    s.advancedRedo.clear();
    s.colorUndo.clear();
    s.colorRedo.clear();
}

// The active profile as the pages hold it, in the form a whole-keyboard read gives.
akko::ProfileData profileOf(const Snapshot &s, const akko::Model &m)
{
    akko::ProfileData d;
    if (m.profileNames() && s.profile < int(s.profileNames.size()))
        d.name = s.profileNames[std::size_t(s.profile)];
    d.lighting = s.lighting;
    d.winKeyLock = m.has(akko::BaseSetting::WinKeyLock) && s.base.winKeyLock;
    for (int layer = 0; layer < std::min(m.layerCount(), akko::kLayerCount); ++layer)
        d.keymap[std::size_t(layer)] = s.keymap[std::size_t(layer)];
    d.travel = s.travel;
    d.colors = s.colors;
    d.advanced = s.advanced;
    d.macros = s.macros;
    return d;
}

}  // namespace

QString Backend::keyboardFileName() const
{
    QString name = QString::fromStdString(model().id);
    return QStringLiteral("magnetar-%1-%2.json").arg(name, QDate::currentDate().toString(Qt::ISODate));
}

void Backend::saveKeyboardFile(const QUrl &file)
{
    const QString path = localPath(file);
    if (m_profileFileBusy || path.isEmpty())
        return;
    QVariantMap result{{"action", "save"}, {"file", path}, {"ok", false}, {"scope", "keyboard"}};
    m_profileFileBusy = true;
    m_profileFilePending = result;
    emit profileFileChanged();
    post({}, [this, path, result](akko::Board &kb, Snapshot &s) mutable {
        const auto d = akko::readKeyboard(kb);
        storeKeyboard(s, d);
        QString error;
        if (writeFile(path, keyboardFileJson(d, kb.firmwareVersion(), kb.model()), &error)) {
            result["ok"] = true;
        } else {
            result["refusal"] = "unwritable";
            result["detail"] = error;
        }
        QMetaObject::invokeMethod(this, [this, result] { profileFileDone(result); }, Qt::QueuedConnection);
    });
}

void Backend::restoreKeyboardFrom(const akko::KeyboardData &want, QVariantMap result)
{
    m_profileFileBusy = true;
    m_profileFilePending = result;
    emit profileFileChanged();
    const QString dir = m_profileBackupDir;
    const akko::Model *fileModel = &model();
    post({}, [this, want, dir, result, fileModel](akko::Board &kb, Snapshot &s) mutable {
        auto report = [this](const QVariantMap &r) {
            QMetaObject::invokeMethod(this, [this, r] { profileFileDone(r); }, Qt::QueuedConnection);
        };
        if (&kb.model() != fileModel) {  // another keyboard since the file was read
            result["refusal"] = "otherDevice";
            result["detail"] = QString::fromStdString(kb.model().name);
            return report(result);
        }
        const auto now = akko::readKeyboard(kb);
        storeKeyboard(s, now);
        akko::KeyboardPlan plan;
        try {
            plan = akko::planKeyboard(want, now, kb.model());
        } catch (const akko::Error &e) {
            result["refusal"] = "badValue";
            result["detail"] = QString::fromStdString(e.what());
            return report(result);
        }
        result["changes"] = int(plan.size());
        if (plan.empty()) {
            result["ok"] = true;
            return report(result);
        }
        const QString backup = writeKeyboardBackup(dir, now, kb.firmwareVersion(), kb.model());
        if (backup.isEmpty()) {
            result["refusal"] = "backupFailed";
            result["detail"] = "couldn't write in " + dir;
            return report(result);
        }
        result["backup"] = backup;
        dropUndo(s);
        bool restarting = false;
        try {
            restarting = akko::applyKeyboard(kb, want, plan, now.active);
        } catch (const std::exception &e) {
            result["refusal"] = "failed";
            result["detail"] = QString::fromUtf8(e.what());
            report(result);
            throw;  // the batch fails: the error shows and everything is read again
        }
        result["ok"] = true;
        if (restarting) {
            // The polling rate went last and the keyboard restarts: it is read again when back.
            s.restarting = true;
            result["matches"] = true;
            return report(result);
        }
        const auto after = akko::readKeyboard(kb);
        storeKeyboard(s, after);
        for (const auto &c : after.profiles[std::size_t(after.active)].colors)
            s.colorsWritten.push_back({after.active, c});
        result["matches"] = akko::sameKeyboard(after, expectedKeyboard(want, now), kb.model());
        report(result);
    });
}

// ---- last known state, offline copy, reconcile ------------------------------

void Backend::setOfflineDir(const QString &dir)
{
    m_store = std::make_shared<OfflineStore>(dir);
    m_worker->setStateDir(dir.toStdString());
    m_worker->setOffline([store = m_store](const std::string &wanted) -> std::unique_ptr<Session> {
        const akko::Model *m = akko::findModel(wanted);
        return m ? store->open(*m) : nullptr;
    });
    emit offlineChanged();
    refresh();
}

QDateTime Backend::lastKnownTime() const
{
    return m_store ? m_store->lastKnownTime(model()) : QDateTime();
}

void Backend::updateAppChanged()
{
    const bool changed = m_store && m_offline && m_store->appChanged(model());
    if (changed == m_appChanged)
        return;
    m_appChanged = changed;
    emit offlineChanged();
}

void Backend::resetToLastKnown()
{
    if (!m_store || !m_offline || m_profileFileBusy)
        return;
    const akko::Model &m = model();
    if (const auto copy = m_store->appCopy(m); copy && !m_profileBackupDir.isEmpty()) {
        const QString backup = writeKeyboardBackup(m_profileBackupDir, *copy, 0, m);
        if (!backup.isEmpty()) {
            m_undoBackup = backup;
            emit profileFileChanged();
        }
    }
    m_store->dropAppCopy(m);
    m_worker->invalidateKeymap();
    refresh();
    updateAppChanged();
}

void Backend::startCapture()
{
    m_capturePending = false;
    m_capturing = true;
    const akko::Model *expectedModel = m_state.model;
    post({}, [this, expectedModel](akko::Board &kb, Snapshot &s) {
        if (s.offline || &kb.model() != expectedModel) {
            QMetaObject::invokeMethod(this, [this] {
                m_capturing = false;
                m_capturePending = true;
            }, Qt::QueuedConnection);
            return;
        }
        const auto board = akko::readKeyboard(kb);
        storeKeyboard(s, board);
        QMetaObject::invokeMethod(this, [this, board, expectedModel] { captured(board, expectedModel); },
                                  Qt::QueuedConnection);
    });
}

void Backend::captured(const akko::KeyboardData &board, const akko::Model *m)
{
    m_capturing = false;
    if (!m_store || m != m_state.model || !m_connected) {
        m_capturePending = true;
        return;
    }
    // The lighting never asks: it always follows the board, whatever changed it.
    const auto known = m_store->lastKnown(*m);
    const auto copy = m_store->appCopy(*m);
    const bool appChanged = copy && (!known || !akko::sameKeyboardExceptLighting(*copy, *known, *m));
    const bool boardChanged = known && !akko::sameKeyboardExceptLighting(board, *known, *m);
    const bool boardHasCopy = copy && akko::sameKeyboardExceptLighting(board, *copy, *m);
    if ((!appChanged && !boardChanged) || boardHasCopy)
        return acceptKeyboard(board, m);
    m_pendingBoard = board;
    m_pendingModel = m;
    m_reconcile = appChanged && boardChanged ? "both" : appChanged ? "appChanged" : "keyboardChanged";
    m_reconcileError.clear();
    emit reconcileChanged();
}

void Backend::acceptKeyboard(const akko::KeyboardData &board, const akko::Model *m, bool stateIsCurrent)
{
    m_store->setLastKnown(*m, board);
    m_store->dropAppCopy(*m);
    m_lastKnown = board;
    m_lastKnownModel = m;
    m_lastKnownSave.stop();
    m_pendingBoard.reset();
    m_reconcileBusy = false;
    m_reconcileError.clear();
    m_reconcile.clear();
    emit reconcileChanged();
    updateAppChanged();
    emit offlineChanged();
    if (stateIsCurrent)
        trackLastKnown(m_state);
}

void Backend::reconcileFailed(const QString &detail)
{
    m_reconcileBusy = false;
    m_reconcileError = detail;
    emit reconcileChanged();
}

void Backend::reconcileLoad()
{
    if (m_pendingBoard && !m_reconcileBusy)
        acceptKeyboard(*m_pendingBoard, m_pendingModel);
}

std::optional<akko::KeyboardData> Backend::reconcileState(const QString &state) const
{
    if (!m_pendingBoard)
        return std::nullopt;
    if (state == QLatin1String("keyboard"))
        return m_pendingBoard;
    if (state == QLatin1String("app"))
        return m_store->appCopy(*m_pendingModel);
    if (state == QLatin1String("lastKnown"))
        return m_store->lastKnown(*m_pendingModel);
    return std::nullopt;
}

QString Backend::reconcileFileName(const QString &state) const
{
    const QString kind = state == QLatin1String("lastKnown") ? QStringLiteral("last-known") : state;
    return QStringLiteral("magnetar-%1-%2-%3.json")
        .arg(QString::fromStdString(model().id), kind, QDate::currentDate().toString(Qt::ISODate));
}

void Backend::reconcileExport(const QString &state, const QUrl &file)
{
    if (!m_pendingBoard || m_reconcileBusy)
        return;
    const auto data = reconcileState(state);
    QString error;
    const QString path = localPath(file);
    if (!data || path.isEmpty() || !writeFile(path, keyboardFileJson(*data, 0, *m_pendingModel), &error))
        return reconcileFailed(error.isEmpty() ? QStringLiteral("nothing to save") : error);
    if (!m_reconcileError.isEmpty()) {
        m_reconcileError.clear();
        emit reconcileChanged();
    }
}

void Backend::reconcileWrite(const QString &state)
{
    if (!m_pendingBoard || m_reconcileBusy || state == QLatin1String("keyboard"))
        return;
    const akko::Model *m = m_pendingModel;
    const auto stored = reconcileState(state);
    if (!stored)
        return reconcileFailed("nothing to write");
    m_reconcileBusy = true;
    m_reconcileError.clear();
    emit reconcileChanged();
    const QString dir = m_profileBackupDir;
    post({}, [this, stored = *stored, m, dir](akko::Board &kb, Snapshot &s) {
        auto fail = [this](const QString &detail) {
            QMetaObject::invokeMethod(this, [this, detail] { reconcileFailed(detail); }, Qt::QueuedConnection);
        };
        if (s.offline || &kb.model() != m)
            return fail(QStringLiteral("keyboard not found"));
        const auto now = akko::readKeyboard(kb);
        storeKeyboard(s, now);
        const auto want = akko::withLightingOf(stored, now);  // the lighting stays the board's
        akko::KeyboardPlan plan;
        try {
            plan = akko::planKeyboard(want, now, *m);
        } catch (const akko::Error &e) {
            return fail(QString::fromStdString(e.what()));
        }
        if (!plan.empty()) {
            if (!dir.isEmpty()) {
                const QString backup = writeKeyboardBackup(dir, now, kb.firmwareVersion(), *m);
                if (backup.isEmpty())
                    return fail("couldn't write in " + dir);
                QMetaObject::invokeMethod(this, [this, backup] {
                    m_undoBackup = backup;
                    emit profileFileChanged();
                }, Qt::QueuedConnection);
            }
            dropUndo(s);
            if (akko::applyKeyboard(kb, want, plan, now.active)) {
                s.restarting = true;  // polling rate: read again when the keyboard is back
                QMetaObject::invokeMethod(this, [this, want, m] { acceptKeyboard(want, m, false); }, Qt::QueuedConnection);
                return;
            }
        }
        const auto after = akko::readKeyboard(kb);
        storeKeyboard(s, after);
        for (const auto &c : after.profiles[std::size_t(after.active)].colors)
            s.colorsWritten.push_back({after.active, c});
        QMetaObject::invokeMethod(this, [this, after, m] { acceptKeyboard(after, m, false); }, Qt::QueuedConnection);
    });
}

void Backend::trackLastKnown(const Snapshot &s)
{
    if (!m_store || !m_lastKnown || m_lastKnownModel != s.model || !s.model || s.offline || m_capturing
        || !m_reconcile.isEmpty())
        return;
    const akko::Model &m = *s.model;
    akko::KeyboardData next = *m_lastKnown;
    // Keys a macro deletion rebound on the other profiles: never read again while connected.
    for (const auto &k : s.otherProfileKeys)
        if (k.profile >= 0 && k.profile < int(next.profiles.size()) && k.layer >= 0 && k.layer < akko::kLayerCount)
            for (auto &[id, action] : next.profiles[std::size_t(k.profile)].keymap[std::size_t(k.layer)])
                if (id == k.key)
                    action = k.action;
    const bool whole = s.keymapProfile == s.profile && s.travelProfile == s.profile
        && s.advancedProfile == s.profile && s.colorsProfile == s.profile && s.macrosProfile == s.profile
        && s.profileCount == int(next.profiles.size()) && s.profile >= 0 && s.profile < s.profileCount;
    if (!whole) {  // not all read yet: only the other profiles' keys are taken
        if (next != *m_lastKnown) {
            m_lastKnown = std::move(next);
            m_lastKnownSave.start();
        }
        return;
    }
    next.profiles[std::size_t(s.profile)] = profileOf(s, m);
    if (m.macrosShared)  // one set of macros for every profile: a change on one is on all
        for (auto &p : next.profiles)
            p.macros = next.profiles[std::size_t(s.profile)].macros;
    if (m.profileNames())
        for (std::size_t p = 0; p < next.profiles.size() && p < s.profileNames.size(); ++p)
            next.profiles[p].name = s.profileNames[p];
    next.base = s.base;
    next.base.winKeyLock = false;
    next.unknownSettings.clear();
    next.active = s.profile;
    if (next == *m_lastKnown)
        return;
    m_lastKnown = std::move(next);
    m_lastKnownSave.start();
}

void Backend::saveLastKnown()
{
    if (m_store && m_lastKnown && m_lastKnownModel) {
        m_store->setLastKnown(*m_lastKnownModel, *m_lastKnown);
        emit offlineChanged();
    }
}
