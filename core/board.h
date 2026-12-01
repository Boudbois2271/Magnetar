// SPDX-License-Identifier: GPL-3.0-or-later
// A keyboard Magnetar can configure, whatever protocol it speaks: the interface the CLI and the
// app use, and the values it takes and returns. Magnetar's own types are the canonical model
// (Action and key IDs from keymap.h, KeyTravel units, AdvancedKey, Macro, KeyColor, calibration
// samples, Lighting below): a backend for another board translates its wire format to and from
// them. What differs per board (effects, ranges, layers, what exists at all) is in its Model
// (models.h). Today's backends: ByTechBoard (bytech_board.h).
#pragma once

#include "advanced.h"
#include "calibration.h"
#include "keymap.h"
#include "macro.h"
#include "travel.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akko {

struct Model;

// A music visualiser stream (Board::streamBands) kept on between sessions, so the board doesn't
// show its own effect each time the app lets go of the lock. Filled and read by the board.
struct BandsHold {
    bool held = false;                  // an earlier streamBands left the music effect on
    std::vector<std::uint8_t> restore;  // the board's own: what puts the lighting back; empty = nothing
};

// The lighting of the active profile, in Magnetar's terms. The layout is the BY Tech board's
// 7-byte 04 01 block, which every backend maps to: Effect is an id from Model::effects,
// ColorMode 0 is the fixed colour below and 7 or more a rainbow, Red/Green/Blue the colour,
// Brightness 0..Model::maxBrightness, Speed 0..Model::maxSpeed.
struct Lighting {
    enum : std::size_t { Effect, ColorMode, Red, Green, Blue, Brightness, Speed };
    std::array<std::uint8_t, 7> bytes{};

    std::uint8_t &operator[](std::size_t i) { return bytes[i]; }
    std::uint8_t operator[](std::size_t i) const { return bytes[i]; }
    bool rainbow() const { return bytes[ColorMode] >= 7; }
    bool operator==(const Lighting &) const = default;
};

// One key's colour for the per-key colour effect (Model::customEffect), or one Mural LED.
struct KeyColor {
    std::uint16_t key = 0;
    std::array<std::uint8_t, 3> rgb{};

    bool operator==(const KeyColor &) const = default;
};

// Base Functions settings, one value each. Which ones a board has: Model::baseSettings.
enum class BaseSetting : std::uint8_t {
    WinKeyLock,           // 1 on: the Win key does nothing
    PollingRate,          // a polling-rate code (Model::pollingRates); the keyboard restarts after a change
    ComboOptimization,    // 1 on (stock)
    AdaptiveCalibration,  // 1 on (stock)
    Debounce,             // ms, 0..Model::maxDebounce
    WasdSwap,             // 1 on: W A S D and the arrow keys swap
    AntiMistouch,         // 1 on
    RtStability,          // Rapid Trigger stability, 0 off..Model::maxRtStability (Model::rtStabilityStepMs each)
    // Sleep times, seconds, 0 = never, 0..65535. Idle = lights off; deep = the board sleeps. The
    // board keeps one pair per wireless mode (Bluetooth, 2.4 GHz).
    IdleSleepBt,
    IdleSleep24g,
    DeepSleepBt,
    DeepSleep24g,
};

struct BaseFunctions {
    bool winKeyLock = false;
    std::uint8_t pollingRate = 0;  // code: index into Model::pollingRates
    bool comboOptimization = true;
    bool adaptiveCalibration = true;
    int debounce = 0;
    bool wasdSwap = false;
    bool antiMistouch = false;
    int rtStability = 0;
    int idleSleepBt = 0, idleSleep24g = 0, deepSleepBt = 0, deepSleep24g = 0;

    bool operator==(const BaseFunctions &) const = default;
};

// One setting's value in b (flags as 0 or 1, the polling rate as its code), and the same the
// other way round. Values are taken as given: range checks are the board's.
int baseValue(const BaseFunctions &b, BaseSetting s);
void setBaseValue(BaseFunctions &b, BaseSetting s, int value);

// Why a board can't store this profile name (empty: it can): printable ASCII only, 1 to
// maxLength characters (Model::maxProfileName). An empty name would need the stock name, a
// write never captured.
std::string profileNameProblem(std::string_view name, std::size_t maxLength);

// "v1.08" for 0x0108, as the vendor app's Device Info page writes it.
std::string formatFirmware(std::uint16_t version);

// Every call talks to the board and throws Error when it doesn't answer or doesn't keep a write.
// Writes are read back and return what the board has. A call for something the board's Model
// says it lacks throws Error before sending anything.
class Board {
public:
    virtual ~Board() = default;

    // What this board is and can do.
    virtual const Model &model() const = 0;

    virtual int profile() = 0;       // 0-based active profile
    virtual int profileCount() = 0;  // Model::profileCountFallback when the board doesn't say
    virtual void setProfile(int index) = 0;
    // The name stored for profile `index` (0-based), nullopt for the stock name.
    virtual std::optional<std::string> profileName(int index) = 0;
    // Throws before sending anything if profileNameProblem() objects, and after writing if the
    // read-back differs.
    virtual std::optional<std::string> setProfileName(int index, std::string_view name) = 0;

    virtual Lighting lighting() = 0;
    virtual void setLighting(const Lighting &l) = 0;
    // Switch effect. The board may load that effect's own stored colour and speed, so read
    // lighting() again afterwards.
    virtual void setEffect(int effect) = 0;

    // Firmware version, e.g. 0x0108 for v1.08.
    virtual std::uint16_t firmwareVersion() = 0;

    virtual BaseFunctions baseFunctions() = 0;
    // Returns the board's value. Throws before sending anything for a setting the model lacks or
    // a value out of range (Model::baseSettingMax), and after writing if the read-back differs.
    // A polling-rate change restarts the keyboard right after the read-back.
    virtual int setBaseSetting(BaseSetting setting, int value) = 0;

    // Keymap of the active profile, layers numbered as Model::layerNames.
    virtual std::vector<std::pair<std::uint16_t, Action>> readLayer(int layer) = 0;
    virtual Action readKey(int layer, std::uint16_t key) = 0;
    // Throws if the read-back differs from what was sent.
    virtual Action setKey(int layer, std::uint16_t key, const Action &action) = 0;
    // Back to the factory keymap (Model::layerReset), then the whole layer read again.
    virtual std::vector<std::pair<std::uint16_t, Action>> resetLayer(int layer) = 0;

    // Travel of these keys (all of them by default).
    virtual std::vector<KeyTravel> readTravel(std::span<const std::uint16_t> keys = keyReadOrder()) = 0;
    // Writes one part for these keys, then reads them back. Throws before sending anything if a
    // value is out of range, and after writing if the read-back differs.
    virtual std::vector<KeyTravel> setTravel(TravelPart part, std::span<const KeyTravel> keys) = 0;

    // Per-key colours (Model::perKeyColors), shown under Model::customEffect.
    virtual std::vector<KeyColor> readColors(std::span<const std::uint16_t> keys = keyReadOrder()) = 0;
    virtual std::vector<KeyColor> setColors(std::span<const KeyColor> keys) = 0;

    // Advanced keys of the active profile (Model::advancedTypes). advancedKeyList: the IDs of
    // the keys that have one (both keys of a SOCD pair). readAdvanced: type None when it has
    // none. readAdvancedKeys: one record per advanced key (a SOCD pair once), in list order.
    virtual std::vector<std::uint16_t> advancedKeyList() = 0;
    virtual AdvancedKey readAdvanced(std::uint16_t key) = 0;
    virtual std::vector<AdvancedKey> readAdvancedKeys() = 0;
    // Clears what the record's keys hold now, writes it, reads it back and returns the board's
    // advanced keys. Throws before sending anything if advancedProblem() objects.
    virtual std::vector<AdvancedKey> setAdvanced(const AdvancedKey &a) = 0;
    // The same for several records at once. Throws before sending anything if a record is
    // refused or two records share a key.
    virtual std::vector<AdvancedKey> setAdvanced(std::span<const AdvancedKey> records) = 0;
    // Removes the key's advanced key (both keys of a SOCD pair). Returns the board's advanced keys.
    virtual std::vector<AdvancedKey> clearAdvanced(std::uint16_t key) = 0;
    virtual std::vector<AdvancedKey> clearAdvanced(std::span<const std::uint16_t> keys) = 0;

    // Macros of the active profile (Model::macros), in the board's order.
    virtual std::vector<Macro> readMacros() = 0;
    // Rewrites all macros, reads them back and returns what the board has. Throws before
    // sending anything if macrosProblem() objects. Keys bound to macros keep their index.
    virtual std::vector<Macro> writeMacros(std::span<const Macro> macros) = 0;
    // Removes macro `index` without leaving a key on the wrong macro: keys bound to it are
    // unbound first (all layers), then the macros are written without it, then keys bound to
    // later macros get their index lowered by one. keys = every keymap change, as read back.
    struct MacroDeletion {
        std::vector<Macro> macros;
        struct KeyChange {
            int layer;
            std::uint16_t key;
            Action action;
            int profile = -1;  // -1: the active profile; another one on a board whose macros
                               // are shared by every profile (Model::macrosShared)
        };
        std::vector<KeyChange> keys;
    };
    virtual MacroDeletion deleteMacro(int index) = 0;
    // Where a board whose firmware keeps no macro names keeps them: readMacros() fills them in,
    // writeMacros() and deleteMacro() update the file. Empty = no names. Other boards ignore it.
    virtual void setMacroNamesFile(std::string /*file*/) {}

    // Stored calibration of these keys (Model::calibration).
    virtual std::vector<KeyCalibration> readCalibration(std::span<const std::uint16_t> keys = keyReadOrder()) = 0;
    // A calibration session: samples handed to onSamples until keepGoing() returns false, then
    // the board stores what it saw. It is never left in calibration mode, errors included.
    virtual void calibrate(const std::function<bool()> &keepGoing,
                           const std::function<void(std::span<const CalibrationSample>)> &onSamples) = 0;

    // Live per-key colours (Model::mural) while keepGoing() returns true. nextColors(out)
    // returns true when the colours changed. The board goes back to its stored effect once
    // frames stop.
    virtual void streamMural(const std::function<bool()> &keepGoing,
                             const std::function<bool(std::vector<KeyColor> &)> &nextColors) = 0;

    // The board's own music visualiser (Model::visualiserBands) fed by the app while keepGoing()
    // returns true: nextBands(out) fills 16 band levels 0-6 and returns true when they changed.
    // The board's lighting is put back afterwards, unless a hold is given: then the music effect
    // stays on, the next streamBands with that hold (any session) goes on from there, and
    // endBands(hold) puts the lighting back. Errors put it back too and empty the hold.
    // By default: Error("<name> has no music visualiser").
    virtual void streamBands(const std::function<bool()> &keepGoing,
                             const std::function<bool(std::array<std::uint8_t, 16> &)> &nextBands,
                             BandsHold *hold = nullptr);
    // Ends a held stream: the lighting it found goes back, and the hold is emptied (also when
    // that write fails). Nothing is sent for an empty hold.
    virtual void endBands(BandsHold &hold);
};

}  // namespace akko
