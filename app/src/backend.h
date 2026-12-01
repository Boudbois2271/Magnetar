// SPDX-License-Identifier: GPL-3.0-or-later
// The keyboard as QML sees it: its state as properties, changes as invokable actions.
// Every action runs on the DeviceWorker; the properties only ever show what was read back
// from the board.
#pragma once

#include "device_worker.h"
#include "keyboard.h"
#include "lights.h"

#include <QDateTime>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QElapsedTimer>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>

class ReportListener;
class OfflineStore;
class EffectKeyListener;

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY connectionChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    Q_PROPERTY(QString errorKind READ errorKind NOTIFY connectionChanged)
    Q_PROPERTY(QString errorDetail READ errorDetail NOTIFY connectionChanged)
    Q_PROPERTY(int profile READ profile NOTIFY stateChanged)
    Q_PROPERTY(int profileCount READ profileCount NOTIFY stateChanged)
    // Name stored for each profile, "" for the stock name (QML shows "Profile N" then).
    Q_PROPERTY(QStringList profileNames READ profileNames NOTIFY stateChanged)
    Q_PROPERTY(int maxProfileName READ maxProfileName NOTIFY modelChanged)
    Q_PROPERTY(int effect READ effect NOTIFY stateChanged)
    Q_PROPERTY(bool rainbow READ rainbow NOTIFY stateChanged)
    Q_PROPERTY(QString color READ color NOTIFY stateChanged)
    Q_PROPERTY(int brightness READ brightness NOTIFY stateChanged)
    Q_PROPERTY(int maxBrightness READ maxBrightness NOTIFY modelChanged)
    Q_PROPERTY(int maxSpeed READ maxSpeed NOTIFY modelChanged)
    Q_PROPERTY(int speed READ speed NOTIFY stateChanged)
    Q_PROPERTY(bool lightsOn READ lightsOn NOTIFY stateChanged)
    Q_PROPERTY(QString firmware READ firmware NOTIFY stateChanged)
    Q_PROPERTY(QString devicePath READ devicePath NOTIFY stateChanged)
    // Settings page (Base Functions). pollingRate in Hz; restarting while the keyboard restarts
    // after a polling-rate change.
    Q_PROPERTY(bool winKeyLock READ winKeyLock NOTIFY stateChanged)
    Q_PROPERTY(bool comboOptimization READ comboOptimization NOTIFY stateChanged)
    Q_PROPERTY(bool adaptiveCalibration READ adaptiveCalibration NOTIFY stateChanged)
    Q_PROPERTY(int pollingRate READ pollingRate NOTIFY stateChanged)
    Q_PROPERTY(QVariantList pollingRates READ pollingRates NOTIFY modelChanged)
    Q_PROPERTY(bool restarting READ restarting NOTIFY connectionChanged)
    // The other Base Functions settings, by their features.baseSettings name ("debounce",
    // "wasdSwap", "antiMistouch", "rtStability", "idleSleepBt", "idleSleep24g", "deepSleepBt",
    // "deepSleep24g") → the board's value (flags 0 or 1; ms, RT stability level, seconds).
    Q_PROPERTY(QVariantMap baseValues READ baseValues NOTIFY stateChanged)
    // Keys page. layout: [{id, x, y, w}] in quarter key widths. keymap: one object per layer,
    // key ID (as a string) → action info (see actionInfo).
    Q_PROPERTY(QVariantList layout READ layout CONSTANT)
    Q_PROPERTY(bool keymapReady READ keymapReady NOTIFY stateChanged)
    Q_PROPERTY(QVariantList keymap READ keymap NOTIFY stateChanged)
    Q_PROPERTY(bool travelReady READ travelReady NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap travel READ travel NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap travelLimits READ travelLimits CONSTANT)
    Q_PROPERTY(bool canUndoTravel READ canUndoTravel NOTIFY stateChanged)
    Q_PROPERTY(bool canRedoTravel READ canRedoTravel NOTIFY stateChanged)
    // Advanced keys page: one record per advanced key (see advancedKeys()), and the editors' limits.
    Q_PROPERTY(bool advancedReady READ advancedReady NOTIFY stateChanged)
    Q_PROPERTY(QVariantList advancedKeys READ advancedKeys NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap advancedLimits READ advancedLimits CONSTANT)
    Q_PROPERTY(bool canUndoAdvanced READ canUndoAdvanced NOTIFY stateChanged)
    Q_PROPERTY(bool canRedoAdvanced READ canRedoAdvanced NOTIFY stateChanged)
    // Colour tab: key ID (string) → "#rrggbb", the colours the Custom effect shows.
    Q_PROPERTY(bool colorsReady READ colorsReady NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap keyColors READ keyColors NOTIFY stateChanged)
    Q_PROPERTY(bool canUndoColors READ canUndoColors NOTIFY stateChanged)
    Q_PROPERTY(bool canRedoColors READ canRedoColors NOTIFY stateChanged)
    // The board's key colours differ from the copy saved for this profile (see setColorBackupFile).
    Q_PROPERTY(bool savedColorsDiffer READ savedColorsDiffer NOTIFY stateChanged)
    Q_PROPERTY(int customEffect READ customEffect NOTIFY modelChanged)
    // Macros page: the active profile's macros, in blob order (see macros()), and the storage.
    Q_PROPERTY(bool macrosReady READ macrosReady NOTIFY stateChanged)
    Q_PROPERTY(QVariantList macros READ macros NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap macroStorage READ macroStorage NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap macroLimits READ macroLimits CONSTANT)
    // A macro save or delete is on its way: until its batch is read back, saveMacro() and
    // deleteMacro() refuse another (Save pressed twice would save twice).
    Q_PROPERTY(bool macroBusy READ macroBusy NOTIFY macroBusyChanged)
    // Calibration page. calibrating: a session is running (the keys don't type). calibrationDepth:
    // key ID (string) → how far down the key has been this session, 0-100 % of its stored travel.
    // calibrationFull: keys at kCalibrationFull % or more. calibrationSaved: keys whose stored
    // bottom changed at the last Finish, -1 before the first.
    Q_PROPERTY(bool calibrating READ calibrating NOTIFY calibrationChanged)
    Q_PROPERTY(QVariantMap calibrationDepth READ calibrationDepth NOTIFY calibrationChanged)
    Q_PROPERTY(int calibrationFull READ calibrationFull NOTIFY calibrationChanged)
    Q_PROPERTY(int calibrationSaved READ calibrationSaved NOTIFY calibrationChanged)
    Q_PROPERTY(int calibrationFullPercent READ calibrationFullPercent CONSTANT)
    // Profile backup (Settings): a save or restore is running; what the last one did (see
    // profileFileResult()); a restore can be undone from its automatic backup.
    Q_PROPERTY(bool profileFileBusy READ profileFileBusy NOTIFY profileFileChanged)
    Q_PROPERTY(QVariantMap profileFileResult READ profileFileResult NOTIFY profileFileChanged)
    Q_PROPERTY(bool canUndoRestore READ canUndoRestore NOTIFY profileFileChanged)
    // The keyboard's model (akko::Model): what the pages offer follows it. Before the first read,
    // the chosen model, else the first one Magnetar knows. boardName: the connected board's name,
    // else the chosen model's, else "Akko TAC75 HE" (product names: never translated).
    Q_PROPERTY(QString boardName READ boardName NOTIFY modelChanged)
    Q_PROPERTY(QString modelId READ modelId NOTIFY modelChanged)
    Q_PROPERTY(QString modelName READ modelName NOTIFY modelChanged)  // the model's, connected or not
    Q_PROPERTY(QString usbId READ usbId NOTIFY modelChanged)  // "38ee:0016"
    // The board's effects, [{id, name}], name in English (KeyNames.effectName translates it).
    Q_PROPERTY(QVariantList effects READ effects NOTIFY modelChanged)
    Q_PROPERTY(QStringList layerNames READ layerNames NOTIFY modelChanged)  // English
    // What the board has: profileNames, travel, perKeyColors, mural, visualiser (Mural or
    // bands), visualiserBands, calibration, layerReset, macros (bools), and the lists
    // advancedTypes ("toggle", … as in advancedKeys), actionKinds ("key", … as in actionInfo),
    // baseSettings ("winKeyLock", "pollingRate", "comboOptimization", "adaptiveCalibration", and
    // baseValues' names), baseSettingMax (name → the largest value), rtStabilityStepMs.
    Q_PROPERTY(QVariantMap features READ features NOTIFY modelChanged)
    // The effect key that switches to the Visualiser (effectKeyCode); the board's effects below it.
    Q_PROPERTY(int visualiserEffectKey READ visualiserEffectKey CONSTANT)
    // Which keyboard to talk to: "" = automatic (the first plugged in), else a model id. Kept
    // in the settings file; a change reconnects at once.
    Q_PROPERTY(QString keyboardChoice READ keyboardChoice WRITE setKeyboardChoice NOTIFY keyboardChoiceChanged)
    // Every model Magnetar knows, [{id, name, plugged}], plugged = one is plugged in now.
    Q_PROPERTY(QVariantList keyboards READ keyboards NOTIFY keyboardsChanged)
    // Offline: the chosen keyboard isn't plugged in and the pages edit the app's own copy of it
    // (setOfflineDir); connected stays false. editable: connected or offline.
    Q_PROPERTY(bool offline READ offline NOTIFY connectionChanged)
    Q_PROPERTY(bool editable READ editable NOTIFY connectionChanged)
    // The app's copy differs from the keyboard's last known state; when that state was taken
    // (invalid: none for this model).
    Q_PROPERTY(bool appChanged READ appChanged NOTIFY offlineChanged)
    Q_PROPERTY(QDateTime lastKnownTime READ lastKnownTime NOTIFY offlineChanged)
    // After plugging in: "" (nothing to decide), "appChanged" (the app's copy has changes the
    // board doesn't), "keyboardChanged" (the board differs from its last known state, the app's
    // copy doesn't) or "both". The lighting is left out: it always follows the board. Settled by
    // reconcileWrite / reconcileLoad; reconcileExport leaves it open.
    Q_PROPERTY(QString reconcile READ reconcile NOTIFY reconcileChanged)
    Q_PROPERTY(bool reconcileBusy READ reconcileBusy NOTIFY reconcileChanged)
    Q_PROPERTY(QString reconcileError READ reconcileError NOTIFY reconcileChanged)  // English detail

public:
    // settingsFile: the app's QSettings (INI), where the keyboard choice is kept; empty = none.
    explicit Backend(SessionFactory sessions = hidrawSessions(), const QString &stateFile = {},
                     const QString &settingsFile = {}, QObject *parent = nullptr);
    ~Backend() override;

    bool connected() const { return m_connected; }
    bool ready() const { return m_ready; }
    // "notFound", "permission", "busy", "noResponse" or "other", so QML can say it in the
    // user's language; errorDetail is the core's own English message.
    QString errorKind() const { return m_errorKind; }
    QString errorDetail() const { return m_errorDetail; }
    int profile() const { return m_state.profile + 1; }
    int profileCount() const { return m_state.profileCount; }
    QStringList profileNames() const;
    int maxProfileName() const { return int(model().maxProfileName); }
    int effect() const { return m_state.lighting[akko::Lighting::Effect]; }
    bool rainbow() const { return m_state.lighting.rainbow(); }
    QString color() const;
    int brightness() const { return m_state.lighting[akko::Lighting::Brightness]; }
    int maxBrightness() const { return model().maxBrightness; }
    int maxSpeed() const { return model().maxSpeed; }
    int speed() const { return m_state.lighting[akko::Lighting::Speed]; }
    bool lightsOn() const { return brightness() > 0; }
    QString firmware() const;
    QString devicePath() const { return QString::fromStdString(m_state.path); }

    bool winKeyLock() const { return m_state.base.winKeyLock; }
    bool comboOptimization() const { return m_state.base.comboOptimization; }
    bool adaptiveCalibration() const { return m_state.base.adaptiveCalibration; }
    int pollingRate() const { return model().pollingRateHz(m_state.base.pollingRate); }
    QVariantList pollingRates() const;  // Hz, ascending
    QVariantMap baseValues() const;
    bool restarting() const { return m_restarting; }

    QVariantList layout() const;
    bool keymapReady() const { return m_state.keymapProfile >= 0; }
    QVariantList keymap() const { return m_keymap; }

    // Travel of the active profile, in mm: key id (string) → actuation, rapidTrigger, press,
    // release, deadZones, deadTop, deadBottom.
    bool travelReady() const { return m_state.travelProfile >= 0; }
    QVariantMap travel() const { return m_travel; }
    QVariantMap travelLimits() const;  // min/max in mm for the page's sliders, and the step
    bool canUndoTravel() const { return !m_state.travelUndo.empty(); }
    bool canRedoTravel() const { return !m_state.travelRedo.empty(); }

    // Advanced keys of the active profile, as read from the board. Each record: {type: "toggle" |
    // "modTap" | "dks" | "socd" | "multiPoint" | "release", key, and by type: action (Toggle,
    // Release, Mod-Tap hold), tap, holdMs; depths [4 × mm] and rows [4 × {action, pattern,
    // stages}] (DKS; pattern indexes advancedLimits().dksPatterns, -1 when the stages match none,
    // stages = the bytes as hex); key2 and mode ("neutral" | "lastInput" |
    // "key1" | "key2") for SOCD; points [3 × {action, depth}] for Multi-Point. Actions are codes
    // as in actionInfo, "" for an empty slot.
    bool advancedReady() const { return m_state.advancedProfile >= 0; }
    QVariantList advancedKeys() const { return m_advanced; }
    bool canUndoAdvanced() const { return !m_state.advancedUndo.empty(); }
    bool canRedoAdvanced() const { return !m_state.advancedRedo.empty(); }
    bool colorsReady() const { return m_state.colorsProfile >= 0; }
    QVariantMap keyColors() const { return m_colors; }
    bool canUndoColors() const { return !m_state.colorUndo.empty(); }
    bool canRedoColors() const { return !m_state.colorRedo.empty(); }
    bool savedColorsDiffer() const;
    int customEffect() const { return model().customEffect; }
    QVariantMap advancedLimits() const;  // holdMs and depth ranges, step, the vendor app's defaults, DKS row patterns

    // Macros of the active profile, as read from the board. Each record: {name, size (bytes in
    // the blob), steps: [{press, usage, delay, kind}]}; kind 0 = key (usage = HID keyboard
    // usage), 32 = mouse button (usage = button, 1 left), anything else a step kept as read;
    // delay in ms after the step. The board keeps 1 ms on the last step.
    bool macrosReady() const { return m_state.macrosProfile >= 0; }
    QVariantList macros() const { return m_macros; }
    QVariantMap macroStorage() const;  // {used, max} in bytes
    QVariantMap macroLimits() const;   // name length, standard delay, max delay, max repeat, step kinds
    bool macroBusy() const { return m_macroBusy; }

    // The model the pages follow (see boardName).
    const akko::Model &model() const;
    QString boardName() const;
    QString modelId() const { return QString::fromStdString(model().id); }
    QString modelName() const { return QString::fromStdString(model().name); }
    int visualiserEffectKey() const;
    QString usbId() const;
    QVariantList effects() const;
    QStringList layerNames() const;
    QVariantMap features() const;
    QString keyboardChoice() const { return m_keyboardChoice; }
    // An id from keyboards, or "" for automatic; anything else is ignored.
    void setKeyboardChoice(const QString &id);
    QVariantList keyboards() const;
    // Looks again at what is plugged in (keyboards); the Settings page calls it when shown.
    Q_INVOKABLE void findKeyboards();
    // What findKeyboards() looks at: akko::findBoards() by default. Tests pass their own.
    void setBoardFinder(std::function<std::vector<akko::FoundBoard>()> finder);

    bool offline() const { return m_offline; }
    bool editable() const { return m_connected || m_offline; }
    bool appChanged() const { return m_appChanged; }
    QDateTime lastKnownTime() const;
    QString reconcile() const { return m_reconcile; }
    bool reconcileBusy() const { return m_reconcileBusy; }
    QString reconcileError() const { return m_reconcileError; }
    // Where the last known state and the app's copy of each model are kept. Without it (the
    // default) neither is kept: no offline editing, no reconcile.
    void setOfflineDir(const QString &dir);
    // Offline: the app's copy goes back to the last known state (the copy as it was is kept as an
    // automatic backup first: Undo restore).
    Q_INVOKABLE void resetToLastKnown();
    // During a reconcile, `state` = "keyboard", "app" (the app's copy) or "lastKnown".
    // Export: that state to this file; the question stays open. Write ("app" or "lastKnown"):
    // that state is written to the keyboard, its lighting kept (the keyboard as it was kept as an
    // automatic backup first: Undo restore). Load: the keyboard's state is taken, the app's copy
    // dropped. Write and Load settle it.
    Q_INVOKABLE QString reconcileFileName(const QString &state) const;
    Q_INVOKABLE void reconcileExport(const QString &state, const QUrl &file);
    Q_INVOKABLE void reconcileWrite(const QString &state);
    Q_INVOKABLE void reconcileLoad();

    Q_INVOKABLE void refresh();
    // A udev watch is running (HotplugWatch): "not found" is then retried only every 10 s, as a
    // fallback, and keyboardAdded() reconnects at once.
    void setHotplugWatched(bool watched) { m_hotplugWatched = watched; }
    void keyboardAdded();  // the keyboard's node appeared: read it if we aren't connected
    // A keyboard node went away: if it's the one we talk to, show "not connected" now, without
    // waiting for the next read to fail.
    void keyboardRemoved(const QString &node);
    // The board reported a new brightness on its own (fe 0b, Fn shortcut): show it.
    void brightnessReported(int value);
    // The board reported another change on its own (Fn shortcut): show the reported value now,
    // then read the board again (reads only) after an effect, colour or profile change, which
    // also changes what the report doesn't carry (an effect brings its own colour, brightness
    // and speed; a profile everything).
    void boardReported(const akko::BoardReport &report);
    // Shows what the listener hears and keeps it open: it's (re)opened after every successful
    // read of the board, so a node that went away and came back while we still looked connected
    // (a missed unplug, USB re-enumeration after suspend) is listened to again. When the listener
    // loses its node, the board is read at once to find out whether it's still there.
    void setReportListener(ReportListener *listener);
    // Effect keys (keymap.h) heard while the app runs: (re)opened like the report listener.
    void setEffectKeyListener(EffectKeyListener *listener);
    Q_INVOKABLE void reload();  // refresh, keymap included (Ctrl+R)

    // What an action is, for QML to name it: {code: "00 01 19 00", kind: "key" | "mouse" |
    // "consumer" | "macro" | "system" | "lighting" | "profile" | "layer" | "special" | "unbound" | "unknown",
    // modifiers, keys: [usages], value}. value = mouse button, consumer usage, macro index,
    // layer, profile (0-based), the last byte for system, gg << 8 | oo for lighting. A macro also has loop
    // ("times" | "untilKeyPressed" | "whileHeld", "" if unknown) and count. An effect key (a
    // consumer action, keymap.h) also has effect: 0–19 the board's, 20 Visualiser.
    Q_INVOKABLE QVariantMap actionInfo(const QString &code) const;
    Q_INVOKABLE QVariantMap factoryAction(int layer, int key) const;
    // Action codes for the picker; an empty string when the input can't be encoded.
    Q_INVOKABLE QString keyCode(int usage) const;
    Q_INVOKABLE QString comboCode(int modifiers, const QVariantList &keys) const;
    Q_INVOKABLE QString mouseCode(int button) const;
    Q_INVOKABLE QString consumerCode(int usage) const;
    Q_INVOKABLE QString layerCode(int layer) const;
    Q_INVOKABLE QString unboundCode() const;
    // 08 gg oo 00: target 0 effect, 1 direction, 2 colour, 3 brightness, 4 speed; step 0 cycle,
    // 1 increase (direction: left), 2 decrease (direction: right).
    Q_INVOKABLE QString lightingCode(int target, int step) const;
    // 07 00 00 0b: lighting on/off (the factory Fn+L).
    Q_INVOKABLE QString lightingToggleCode() const;
    // 02 00 00 nn: the key switches to that effect while Magnetar runs (0–19 the board's, 20 Visualiser).
    Q_INVOKABLE QString effectKeyCode(int effect) const;
    // Writes the action, the drawing then shows the board's read-back. False (nothing sent) for
    // a bad layer, key or code.
    Q_INVOKABLE bool setKeyAction(int layer, int key, const QString &code);
    // The same action on each of these keys. False (nothing sent) if any of them is bad.
    Q_INVOKABLE bool setKeyActions(int layer, const QVariantList &keys, const QString &code);
    Q_INVOKABLE bool restoreKeyDefault(int layer, int key);
    // The whole layer back to the factory keymap (11 LL), then read again. Default, Fn and Fn1;
    // false, and nothing sent, for any other layer.
    Q_INVOKABLE bool resetLayer(int layer);

    // Changes one part of the travel on these keys and keeps the rest of each key as it is.
    // change holds fields of one part only, in mm: {actuation}, {rapidTrigger, press, release}
    // or {deadZones, deadTop, deadBottom}. Turning Rapid Trigger on for a key at 0 / 0 gives it
    // 0.005 / 0.005, as the vendor app does. False, and nothing sent, if it isn't valid.
    Q_INVOKABLE bool changeTravel(const QVariantList &keys, const QVariantMap &change);
    // Puts back what the last change still in the history replaced. Called again, the one before.
    Q_INVOKABLE void undoTravel();
    // Sends back what the last Undo took away, the most recent first. A new change drops what is
    // left to redo.
    Q_INVOKABLE void redoTravel();

    // True when the record (same shape as advancedKeys) can be saved.
    Q_INVOKABLE bool advancedValid(const QVariantMap &record) const;
    // Saves these records in one go: whatever their keys hold now is cleared first (both keys of
    // a SOCD pair), then the page shows the board's read-back. False, and nothing sent, if one
    // isn't valid or two share a key.
    Q_INVOKABLE bool saveAdvanced(const QVariantList &records);
    // Removes these keys' advanced keys (a SOCD pair whole, from either key).
    Q_INVOKABLE bool removeAdvanced(const QVariantList &keys);
    // Puts back what the last save or removal still in the history replaced: its keys are
    // cleared, then the records they held before are saved again. Called again, the one before.
    Q_INVOKABLE void undoAdvanced();
    // Saves back what the last Undo took away, the most recent first. A new save or removal
    // drops what is left to redo.
    Q_INVOKABLE void redoAdvanced();

    // Gives these keys one colour for the Custom effect (kept whatever effect is on), then the
    // page shows the board's read-back. False, and nothing sent, for a bad key or colour.
    Q_INVOKABLE bool setKeyColors(const QVariantList &keys, const QString &color);
    // Puts back the colours the last change still in the history replaced; called again, the one
    // before (20 at most, this profile only).
    Q_INVOKABLE void undoColors();
    // Writes back what the last Undo took away. A new change drops what is left to redo.
    Q_INVOKABLE void redoColors();
    // Keeps a copy of each profile's key colours in this INI file: made from the first full read,
    // then following every colour the app writes. Empty (the default): no copy is kept.
    void setColorBackupFile(const QString &file);
    // Writes the saved copy's colours on the keys where the board differs (one change, undoable).
    Q_INVOKABLE void restoreSavedColors();
    // Takes the board's colours as the saved copy for this profile.
    Q_INVOKABLE void keepBoardColors();

    // True when the record ({name, steps}, as in macros) can be stored on its own.
    Q_INVOKABLE bool macroValid(const QVariantMap &record) const;
    // Replaces macro `index`, or adds the record after the others for -1, then the page shows
    // the board's read-back. Keys bound to macros keep their index. False, and nothing sent, if
    // the record isn't valid, the index doesn't exist, or the macros wouldn't fit the storage.
    Q_INVOKABLE bool saveMacro(int index, const QVariantMap &record);
    // Removes macro `index`: keys bound to it are unbound, keys bound to later macros follow
    // their macro, and the keymap shows the read-back. False, and nothing sent, for a bad index.
    Q_INVOKABLE bool deleteMacro(int index);
    // Action code that runs macro `index`: loop "times" (count 1–255), "untilKeyPressed" or
    // "whileHeld". Empty when it can't be encoded.
    Q_INVOKABLE QString macroCode(int index, const QString &loop, int count = 1) const;
    // HID usage of the physical key behind a key event's nativeScanCode (Linux), 0 if none, so
    // recording doesn't depend on the keyboard layout.
    Q_INVOKABLE int usageForScanCode(int nativeScanCode) const;

    Q_INVOKABLE void setProfile(int profile);  // 1-based, like the UI
    // Stores a profile's name (1-based); false (and nothing sent) if the board can't store it.
    // The names are read back after writing.
    Q_INVOKABLE bool renameProfile(int profile, const QString &name);
    Q_INVOKABLE void setEffect(int effect);
    Q_INVOKABLE bool setColor(const QString &color);  // false (and nothing sent) if it isn't a colour
    Q_INVOKABLE void setRainbow(bool on);
    Q_INVOKABLE void setBrightness(int value);
    Q_INVOKABLE void setSpeed(int value);
    Q_INVOKABLE void setLightsOn(bool on);
    Q_INVOKABLE void toggleLights();

    Q_INVOKABLE void setWinKeyLock(bool on);
    Q_INVOKABLE void setComboOptimization(bool on);
    Q_INVOKABLE void setAdaptiveCalibration(bool on);
    // The keyboard restarts after the change; restarting stays true until it has been read
    // again. False, and nothing sent, for a rate it doesn't have.
    Q_INVOKABLE bool setPollingRate(int hz);
    // One of baseValues' settings. False, and nothing sent, for one the model lacks or a value
    // out of its range.
    Q_INVOKABLE bool setBaseValue(const QString &name, int value);

    // How long the keyboard takes to come back after a polling-rate change (measured ~1 s on
    // Linux), and how long to keep waiting before showing the error.
    static constexpr int kRestartWaitMs = 1200;
    static constexpr int kRestartGiveUpMs = 10000;
    // After the last of a burst of Fn reports (a cycle key held or pressed again and again).
    static constexpr int kReportReadMs = 400;
    static constexpr int kRetryMs = 3000;
    static constexpr int kHotplugFallbackMs = 10000;
    // After a plug-in, "no permission" is udev still at work until this long, retried this often.
    static constexpr int kPlugGraceMs = 3000;
    static constexpr int kPlugRetryMs = 250;

    bool calibrating() const { return m_calibrating; }
    QVariantMap calibrationDepth() const { return m_calibrationDepth; }
    int calibrationFull() const;
    int calibrationSaved() const { return m_calibrationSaved; }
    static constexpr int kCalibrationFull = 95;
    int calibrationFullPercent() const { return kCalibrationFull; }
    // Start reads the stored calibration and starts the session; Finish stores, for every key
    // moved, the lowest point it reached (the vendor app's only way out). Both do nothing when
    // already in that state.
    Q_INVOKABLE void startCalibration();
    Q_INVOKABLE void finishCalibration();

    static QString classifyError(const QString &message);

    // Streams Mural colours, or visualiser bands on a board without Mural, between actions while
    // set (see DeviceWorker::setMural); both empty stops.
    void setMural(DeviceWorker::MuralSource source, DeviceWorker::BandSource bands = {})
    {
        m_worker->setMural(std::move(source), std::move(bands));
    }

    // Profile backup. saveProfileFile reads the whole active profile again and writes it to the
    // file (JSON, see docs/profile-file.md). restoreProfileFile checks the file, reads the
    // profile, keeps it as an automatic backup in setProfileBackupDir(), writes what differs
    // (akko::planRestore order), then everything is read again. undoRestore restores that
    // automatic backup. Files are local paths or file: URLs.
    bool profileFileBusy() const { return m_profileFileBusy; }
    // {action: "save" | "restore" | "undo", scope: "profile" | "keyboard", ok, file, changes (writes
    // sent), backup (the automatic backup's path), refusal ("notProfile" | "notKeyboard" |
    // "otherDevice" | "newerVersion" | "badValue" | "unreadable" | "backupFailed" | "failed"),
    // detail (English)}; empty before the first.
    QVariantMap profileFileResult() const { return m_profileFileResult; }
    bool canUndoRestore() const { return !m_undoBackup.isEmpty(); }
    // A file name for Save: the profile's name (or "profile-N") and today's date.
    Q_INVOKABLE QString profileFileName() const;
    Q_INVOKABLE void saveProfileFile(const QUrl &file);
    Q_INVOKABLE void restoreProfileFile(const QUrl &file);
    // The whole keyboard (every profile and the global settings, profile_file.h) to a file and
    // back, the same way; results carry scope "keyboard". A file name: the model and the date.
    Q_INVOKABLE QString keyboardFileName() const;
    Q_INVOKABLE void saveKeyboardFile(const QUrl &file);
    Q_INVOKABLE void restoreKeyboardFile(const QUrl &file);
    Q_INVOKABLE void undoRestore();
    // Where automatic backups go (kept: the newest kAutoBackups). Empty (the default): a restore
    // is refused, since it couldn't be undone.
    void setProfileBackupDir(const QString &dir) { m_profileBackupDir = dir; }
    static constexpr int kAutoBackups = 20;

signals:
    void profileFileChanged();
    void connectionChanged();
    void stateChanged();
    void calibrationChanged();
    void modelChanged();
    void keyboardChoiceChanged();
    void keyboardsChanged();
    void offlineChanged();
    void reconcileChanged();
    void macroBusyChanged();

private:
    void post(const std::string &key, DeviceWorker::Action action);
    void applyState(const Snapshot &s);
    void applyError(const QString &message);
    void updateColorBackup(const Snapshot &s);
    void saveColorBackup(int profile);
    void restoreFrom(const QString &path, const QString &action, const QString &scope);
    void restoreKeyboardFrom(const akko::KeyboardData &want, QVariantMap result);
    void profileFileDone(QVariantMap result);
    // Reads the whole board after a new connection, then captured() compares.
    void startCapture();
    void captured(const akko::KeyboardData &board, const akko::Model *model);
    // The board's state becomes the last known state and the app's; the app's copy goes.
    // stateIsCurrent = false after a write: the shown state is still the one from before it, and
    // tracking it would put the old keys back as the last known state (saved if the app quits
    // before the read-back). The read-back's state is tracked when it comes.
    void acceptKeyboard(const akko::KeyboardData &board, const akko::Model *model, bool stateIsCurrent = true);
    void reconcileFailed(const QString &detail);
    std::optional<akko::KeyboardData> reconcileState(const QString &state) const;
    // Follows what the app reads and writes into the last known state.
    void trackLastKnown(const Snapshot &s);
    void saveLastKnown();
    void updateAppChanged();

    std::string m_stateFile;
    Snapshot m_state;
    QVariantList m_keymap;
    QVariantMap m_travel;
    QVariantList m_advanced;
    QVariantMap m_colors;
    QString m_colorBackupFile;
    std::map<int, std::vector<akko::KeyColor>> m_colorBackup;  // profile (0-based) → saved colours
    QVariantList m_macros;
    bool m_connected = false;
    bool m_ready = false;
    QString m_errorKind;
    QString m_errorDetail;
    QTimer m_retry;
    bool m_hotplugWatched = false;
    bool m_restarting = false;
    QPointer<ReportListener> m_reports;
    QPointer<EffectKeyListener> m_effectKeys;
    QTimer m_restartWait;  // single shot: read the keyboard again
    QTimer m_reportRead;   // single shot: read the board once a burst of Fn reports is over
    QElapsedTimer m_restartClock;
    QElapsedTimer m_plugClock;  // since the last keyboardAdded()
    // Calibration session, shared with the worker: stop asks it to Finish.
    struct CalibrationRun {
        std::atomic<bool> stop{false};
    };
    std::shared_ptr<CalibrationRun> m_calibrationRun;
    bool m_calibrating = false;
    std::map<std::uint16_t, akko::KeyCalibration> m_calibrationBefore;
    QVariantMap m_calibrationDepth;
    int m_calibrationSaved = -1;
    QString m_profileBackupDir;
    bool m_profileFileBusy = false;
    bool m_macroBusy = false;
    std::atomic<bool> m_macroRan{false};  // the busy macro write ran (set on the worker)
    void postMacro(DeviceWorker::Action action);
    void endMacroBusy();
    QVariantMap m_profileFileResult;
    QVariantMap m_profileFilePending;  // the running one, reported as failed if its batch fails
    QString m_undoBackup;
    QString m_settingsFile;
    QString m_keyboardChoice;
    std::function<std::vector<akko::FoundBoard>()> m_findBoards;
    std::vector<akko::FoundBoard> m_plugged;
    std::shared_ptr<OfflineStore> m_store;
    bool m_offline = false;
    bool m_appChanged = false;
    bool m_capturePending = true;  // read the whole board at the next connection
    bool m_capturing = false;
    std::optional<akko::KeyboardData> m_lastKnown;  // followed while connected, once captured
    const akko::Model *m_lastKnownModel = nullptr;
    QTimer m_lastKnownSave;  // single shot: write it once a burst of changes is over
    QString m_reconcile;
    bool m_reconcileBusy = false;
    QString m_reconcileError;
    std::optional<akko::KeyboardData> m_pendingBoard;  // what the board held at the capture
    const akko::Model *m_pendingModel = nullptr;
    std::unique_ptr<DeviceWorker> m_worker;  // destroyed first, in ~Backend
};
