// SPDX-License-Identifier: GPL-3.0-or-later
// The older TAC75 HE (RongYuan RY5088, USB 3151:502d) as a Board: the codec of rongyuan_protocol.h
// and rongyuan_map.h on top of feature reports, mapped to Magnetar's canonical types (board.h) so
// the app and the CLI treat it like the BY Tech board. Every write is DOCUMENTED only
// (akko-protocol-3151.md): none has been sent to a board by this code yet.
//
// What maps how (details per method below):
// - Profiles 0-3, no names. Lighting: Effect = LED mode 0-25, ColorMode 7 = the board's colour
//   mode 7 (rainbow, per monsgeek-akko-linux's code), anything else = 0 (one colour).
// - Layers: 0 Default = keymatrix layer 0, 1 Fn = the Windows Fn table, of the active profile.
//   Configs Magnetar has no action for are kept as rawAction() and written back unchanged.
// - Travel in Magnetar's 0.005 mm units; dead zones = the top (fb) and bottom (06) tables.
// - Per-key colours = user picture slot kUserpicSlot, shown by effect 13 (User picture).
// - Advanced keys: DKS (two points) and Snap Tap pairs as SOCD "last input wins".
// - Macros = the 16 slots, key steps only; the repeat count lives in the macro. The firmware
//   keeps no names: they go in the file setMacroNamesFile() names, per slot and steps.
// - Calibration: rest, then bottom; see calibrate() for how progress maps to samples.
// - Visualiser: the board's own music effect fed 16 bands (streamBands); no Mural.
#pragma once

#include "board.h"
#include "rongyuan_map.h"
#include "rongyuan_protocol.h"
#include "transport.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akko {

// How long the backend waits, in ms. Reads and 04 are measured on our board (akko-protocol-3151.md,
// "Timing"): an idle board answers in ~1 ms; after 04 it is busy up to 43 ms (a request sent then
// waits in its buffer) and reads the old profile's tables for up to ~15 ms. The write delays are
// not measured: a margin over monsgeek-akko-linux's wired timings (30 ms between magnetism
// writes, 250 ms after a flash commit). Tests pass zeros.
struct RongYuanTiming {
    int answerMs = 100;        // GET_FEATURE back to back for this long, then the request is sent again
    int reads = 3;             // GET_FEATURE calls per request at least, however short answerMs
    int confirmReads = 2;      // an answer counts once this many GETs in a row read the same bytes
    int retries = 3;           // requests sent again when no answer came
    int sameAsRequestMs = 50;  // an answer equal to the request is taken after this (below answerMs)
    int writeDelayMs = 30;     // after a write that doesn't commit
    int commitDelayMs = 250;   // after a write that saves to flash or a polling-rate change
    int profileDelayMs = 50;   // after 04, before anything else is sent
    int bandsGapMs = 20;      // between music band frames (~50 Hz)
    int restCalibrationMs = 2000;  // keys up, rest calibration running
    int calibrationPollMs = 200;   // between progress reads while calibrating the bottom
};

class RongYuanBoard : public Board {
public:
    explicit RongYuanBoard(Transport &transport, RongYuanTiming timing = RongYuanTiming());

    // The slot used for per-key colours, and how a config Magnetar has no action for is carried
    // through the Board API: {0xe0 | type, b1, b2, b3} for types below 0x20 (no Magnetar action
    // starts with e0-ff except kUnbound), setKey() writing it back as it was.
    static constexpr int kUserpicSlot = 0;
    static Action rawAction(const ry::Config &c);
    static std::optional<ry::Config> rawConfig(const Action &a);

    const Model &model() const override;

    // One request and its answer: setFeature, then getFeature back to back until an answer comes.
    // The board answers in the request's own buffer, so until it gets to the request (up to
    // 43 ms when busy) a GET reads the request itself back. An answer must echo the command
    // (echo) or differ from the request (paged reads, which answer raw data), must not be the
    // last write, and must read the same confirmReads times in a row (never half written). An
    // echoed answer equal to the request (84 on profile 1) is taken after sameAsRequestMs only.
    ry::Frame query(const ry::Frame &request, bool echo, const std::string &what);
    // One write; the board sends nothing back for it. Waits commitDelayMs when it commits.
    void send(const ry::Frame &frame, bool commit);

    int profile() override;       // 84
    int profileCount() override;  // 4, no I/O
    void setProfile(int index) override;  // 04, profileDelayMs, then 84 read back
    std::optional<std::string> profileName(int index) override;  // always nullopt: no names
    std::optional<std::string> setProfileName(int index, std::string_view name) override;  // throws

    Lighting lighting() override;  // 87
    // 07 from the current 87 (direction nibble kept; effect 13 gets kUserpicSlot), then 87 read
    // back. Throws before sending for an unknown effect, brightness or speed above 4.
    void setLighting(const Lighting &l) override;
    void setEffect(int effect) override;

    std::uint16_t firmwareVersion() override;  // 8f, e.g. 0x0502

    // 83 polling rate (code = index into Model::pollingRates, 8000 … 125 Hz), 86 debounce,
    // 89 options (WASD swap, anti-mistouch, RT stability), 91 sleep times.
    BaseFunctions baseFunctions() override;
    // 03, 06, 09 or 11, then that one read back. 09 and 11 carry several settings: the current
    // set is read first and written back with only this one changed (os and fnLayer as read).
    int setBaseSetting(BaseSetting setting, int value) override;

    // Default = keymatrix layer 0 (8 pages), Fn = Windows Fn table (8 pages), active profile.
    // An empty Fn entry (00 00 00 00) is transparent: the key does what it does on Default, so
    // it reads as the Default layer's action, as on the v2, whose Fn layer holds a copy.
    std::vector<std::pair<std::uint16_t, Action>> readLayer(int layer) override;
    Action readKey(int layer, std::uint16_t key) override;  // the page holding the key
    // 0a (commit) or 10, then the key read back. A macro bound "Times n" writes n into the
    // macro's repeat count first (the board keeps it there, shared by every key bound to it).
    // On Fn, the Default layer's action keeps an empty entry empty (and empties one that is empty
    // at the factory), an unchanged entry isn't written, and Unbound throws unless the key is
    // unbound on Default too: an empty Fn entry falls through.
    Action setKey(int layer, std::uint16_t key, const Action &action) override;
    // No reset command exists: writes back the layer as read on our board (factoryConfig()),
    // only the keys that differ, then reads the layer again.
    std::vector<std::pair<std::uint16_t, Action>> resetLayer(int layer) override;
    static ry::Config factoryConfig(int layer, int index);
    // Model::factory: factoryConfig() as an Action, an empty Fn entry as Default's factory action.
    static Action factoryAction(int layer, std::uint16_t key);

    // e5 tables 00 01 02 03 06 fb 07, all keys at once.
    std::vector<KeyTravel> readTravel(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    // Per-key 65 writes of what changes (as the vendor app writes them, the last one commits),
    // then read back. Actuation moves the release point with it while they were equal.
    std::vector<KeyTravel> setTravel(TravelPart part, std::span<const KeyTravel> keys) override;

    // User picture kUserpicSlot: 8c × 6 to read, 0c × 7 to write the whole picture.
    std::vector<KeyColor> readColors(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    std::vector<KeyColor> setColors(std::span<const KeyColor> keys) override;

    // Key mode table (07) and Snap Tap partners (09): a key in mode 2 is a DKS key, two keys
    // naming each other are a Snap Tap pair. DKS keys are read from 04, 00, 0a and keymatrix
    // layers 0-3. A DKS Magnetar can't show throws, like an unreadable record on the BY Tech board.
    std::vector<std::uint16_t> advancedKeyList() override;
    AdvancedKey readAdvanced(std::uint16_t key) override;
    std::vector<AdvancedKey> readAdvancedKeys() override;
    // DKS: trigger point (04), rows (08), actuation (00, shared with Travel), mode 2 (07), then
    // the four row actions on keymatrix layers 0-3 (an empty first row keeps the key's own
    // layer-0 action, which a DKS key also sends). SOCD: "last input wins" only, both partners
    // (09). Clearing: DKS keys back to mode 0 (Rapid Trigger kept) and layer 1 emptied; Snap Tap
    // partners set to none. Layer 0 is left as it is.
    std::vector<AdvancedKey> setAdvanced(const AdvancedKey &a) override;
    std::vector<AdvancedKey> setAdvanced(std::span<const AdvancedKey> records) override;
    std::vector<AdvancedKey> clearAdvanced(std::uint16_t key) override;
    std::vector<AdvancedKey> clearAdvanced(std::span<const std::uint16_t> keys) override;

    // Slot i = macro i, up to the last slot in use: not erased, and a repeat count or steps (a
    // macro with no steps is written with repeat 1, an emptied slot with repeat 0).
    // Names come from the names file, for slots that still hold the steps they were saved with.
    std::vector<Macro> readMacros() override;
    // At most 16 macros of key steps, each ≤ 256 bytes encoded; only the slots that change are
    // written (0b, last page commits), emptied slots included. Slot repeat counts are kept.
    std::vector<Macro> writeMacros(std::span<const Macro> macros) override;
    MacroDeletion deleteMacro(int index) override;
    // One line per named macro, "slot steps name"; written whole (temp file, then rename).
    void setMacroNamesFile(std::string file) override { namesFile_ = std::move(file); }

    // There is no stored calibration to read on this board: values are in progress units, rest
    // = ry::kCalibrated and bottom = 0, or 1 for keys pressed to the bottom during this object's
    // last calibrate() (so a before/after comparison counts them).
    std::vector<KeyCalibration> readCalibration(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    // 1c 01, restCalibrationMs with keys up, 1c 00; then 1e 01 and the e5 fe progress (0 to
    // kCalibrated per key) read every calibrationPollMs, handed over as samples with
    // lowest = kCalibrated - progress, until keepGoing() returns false; then 1e 00. 1c 00 / 1e 00
    // are sent on errors too.
    void calibrate(const std::function<bool()> &keepGoing,
                   const std::function<void(std::span<const CalibrationSample>)> &onSamples) override;

    void streamMural(const std::function<bool()> &keepGoing,
                     const std::function<bool(std::vector<KeyColor> &)> &nextColors) override;  // throws
    // Music bars (effect 22) in the board's rainbow at the current brightness, unless a music
    // effect (20, 22) is already on; then 0d frames every bandsGapMs while keepGoing(), the last
    // bands again when nextBands() has nothing new. The lighting is put back afterwards, or by
    // endBands() with a hold. A held stream reads the lighting again: still a music effect = goes
    // on with no write; anything else (set in between by someone else) = what goes back later,
    // and Music bars again.
    void streamBands(const std::function<bool()> &keepGoing,
                     const std::function<bool(std::array<std::uint8_t, 16> &)> &nextBands,
                     BandsHold *hold = nullptr) override;
    void endBands(BandsHold &hold) override;

private:
    struct Magnetism {
        std::vector<std::uint16_t> press, lift, rtPress, rtLift, bottomDead, topDead;
        std::vector<std::uint8_t> mode;
    };
    std::vector<ry::Frame> readPages(const std::function<ry::Frame(int)> &request, int pages, const std::string &what);
    std::vector<std::uint16_t> readU16(std::uint8_t sub);
    std::vector<std::uint8_t> readU8(std::uint8_t sub);
    Magnetism readMagnetism();
    std::uint16_t unitsFromBoard(std::uint16_t raw);
    std::uint16_t unitsToBoard(std::uint16_t units);
    void writeMagnetism(const std::vector<std::pair<std::uint8_t, std::pair<int, std::vector<std::uint8_t>>>> &writes);

    ry::Led readLed();
    int readBaseSetting(BaseSetting setting);  // only the command that holds it
    ry::KbOptions readKbOptions();             // 89
    ry::SleepTimes readSleep();                // 91
    std::array<ry::Config, ry::kKeymatrixPages * ry::kKeysPerPage> readConfigs(int layer, int profile);
    ry::Config readConfig(int layer, int profile, int index);
    void writeConfig(int layer, int profile, int index, const ry::Config &c, bool commit);
    Action toBoardAction(const ry::Config &c, int layer);

    std::optional<ry::RyMacro> readSlot(int slot);  // nullopt: erased or empty
    std::vector<std::optional<ry::RyMacro>> readSlots();
    void writeSlot(int slot, const ry::RyMacro &m);
    void applyNames(std::vector<Macro> &macros) const;
    void storeNames(const std::vector<Macro> &macros) const;  // throws if the file can't be written
    std::string namesFile_;

    std::vector<std::uint8_t> readUserpic();

    std::vector<AdvancedKey> advancedFrom(const std::vector<std::uint8_t> &modes, const std::vector<std::uint8_t> &partners,
                                          std::span<const std::uint16_t> only);
    void clearKeys(std::span<const std::uint16_t> keys, const std::vector<AdvancedKey> &current);

    Transport &t_;
    RongYuanTiming timing_;
    // The active profile as last read (84) or set (04) through this object, which lives one
    // session with the lock held: the reads and writes that address a profile's tables use it
    // instead of asking 84 each time (50 ms each on profile 1, sameAsRequestMs). -1: not known.
    int activeProfile_ = -1;
    int activeProfile();
    void sendThenWait(const ry::Frame &frame, int delayMs);

    std::vector<std::uint8_t> lastWrite_;
    std::optional<std::uint16_t> firmware_;
    std::vector<std::uint16_t> calibrated_;  // keys that reached the bottom in the last calibrate()
};

}  // namespace akko
