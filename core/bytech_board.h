// SPDX-License-Identifier: GPL-3.0-or-later
// The BY Tech board (TAC75 HE v2, 38ee:0016): its commands, on top of any Transport. Only KNOWN
// writes live here (see the status labels in akko-protocol.md). Wire bytes stay in this class:
// everything it takes and returns is in Magnetar's terms (board.h).
#pragma once

#include "board.h"
#include "frame.h"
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

// BY Tech facts, also in the v2 entry of models.cpp. Code that holds a Board reads them from
// its model() instead.
constexpr int kMaxBrightness = 20;
constexpr int kMaxSpeed = 4;
constexpr int kEffectCustom = 0x13;  // per-key colours from 06 00 (effect IDs are hex in akko-protocol.md)
// Profile names (1a PP / 9a PP): `n, ASCII name[n]` in one 56-byte area, so at most 55 characters.
// Seen: letters, digits, space; the vendor app's own limit is unknown.
constexpr std::size_t kMaxProfileName = 55;

// BY Tech's polling-rate codes 0-6 <-> Hz: 00 1000 (stock), 01 500, 02 250, 03 125, 04 8000,
// 05 4000, 06 2000 (the v2 model's pollingRates). pollingRateHz() is 0 and pollingRateCode() -1
// for anything else. Code holding a Board uses Model::pollingRateHz / pollingRateCode.
int pollingRateHz(int code);
int pollingRateCode(int hz);

class ByTechBoard : public Board {
public:
    explicit ByTechBoard(Transport &transport) : t_(transport) {}

    const Model &model() const override;

    // Send one frame and wait for the matching answer. Returns the answer's 63 bytes
    // (report ID stripped), so payload[n] is at index 6 + n. Writes are echoed back.
    Frame transact(std::uint8_t cmd, std::uint8_t sub, std::span<const std::uint8_t> payload = {},
                   int timeoutMs = 1000, int retries = 2);
    // The same for one packet of a multi-packet exchange; the answer must carry the same index.
    Frame transactPacket(std::uint8_t cmd, std::uint8_t sub, std::uint8_t packetCount, std::uint8_t packetIndex,
                         std::span<const std::uint8_t> payload = {}, int timeoutMs = 1000, int retries = 2,
                         std::uint8_t arg = 0);

    int profile() override;       // 0-based active profile (90 00)
    int profileCount() override;  // from 82 0f; 3 when the answer is missing or implausible
    void setProfile(int index) override;
    // 9a PP: the name stored for profile `index` (0-based), nullopt for the stock name (all ff).
    std::optional<std::string> profileName(int index) override;
    // 1a PP, then 9a PP read back; returns the board's name. Throws before sending anything if
    // profileNameProblem() objects, and after writing if the read-back differs.
    std::optional<std::string> setProfileName(int index, std::string_view name) override;

    Lighting lighting() override;  // 84 01
    void setLighting(const Lighting &l) override;
    // 04 02: switch effect. The board loads that effect's own stored colour and speed,
    // so read lighting() again afterwards.
    void setEffect(int effect) override;

    // 82 02: firmware version, e.g. 0x0108 for the v1.08 the vendor app shows.
    std::uint16_t firmwareVersion() override;

    // Base Functions: the four 84 xx reads the vendor app's page makes.
    BaseFunctions baseFunctions() override;
    // 04 xx, then 84 xx read back; returns the board's value. Throws before sending anything for a
    // value out of range (0-1, polling-rate codes 0-6), and after writing if the read-back differs.
    // A polling-rate change restarts the keyboard right after the read-back.
    std::uint8_t setBaseSetting(BaseSetting setting, std::uint8_t value) override;

    // Keymap of the active profile. Layer 0 Default, 1 Fn, 2 Fn1.
    // readLayer: 10 × 83 LL, 9 keys per packet, in keyReadOrder(), like the vendor app.
    std::vector<std::pair<std::uint16_t, Action>> readLayer(int layer) override;
    Action readKey(int layer, std::uint16_t key) override;  // single-key 83 LL
    // 03 LL, then reads the key back (as the vendor app does) and returns what the board has.
    // Throws if the read-back differs from what was sent.
    Action setKey(int layer, std::uint16_t key, const Action &action) override;
    // 11 LL 01: back to the factory keymap, then the whole layer read again, as the vendor app
    // does. Default (0), Fn (1) and Fn1 (2); any other layer throws before sending anything.
    std::vector<std::pair<std::uint16_t, Action>> resetLayer(int layer) override;

    // Travel of these keys (all 83 by default, in keyReadOrder() like the vendor app): 93 00 in
    // packets of 11 keys, 96 00 and 99 00 in packets of 7.
    std::vector<KeyTravel> readTravel(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    // Writes one part for these keys, then reads them back and returns what the board has. 13 00
    // goes in packets of 11 and 19 00 in packets of 7, as captured; 16 00 as single-packet frames
    // of up to 7 keys (the vendor sends one key per frame; 7 checked on the board). Throws before
    // sending anything if a value is out of range, and after writing if the read-back differs.
    std::vector<KeyTravel> setTravel(TravelPart part, std::span<const KeyTravel> keys) override;

    // Custom-effect colours of these keys (all 83 by default, in keyReadOrder() like the vendor
    // app): 86 00 in packets of 11 keys.
    std::vector<KeyColor> readColors(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    // 06 00 as captured: each frame a single packet of up to 8 keys, followed by a read-back of
    // those keys. Returns what the board has; throws if a read-back differs. The colours show
    // under the Custom effect (kEffectCustom), the only effect they were captured with.
    std::vector<KeyColor> setColors(std::span<const KeyColor> keys) override;

    // Advanced keys of the active profile. advancedKeyList: 92 00 with no key, the IDs of the
    // keys that have one (both keys of a SOCD pair). Past 28 IDs the rest is asked for in
    // packets, like the vendor app; if those don't add up, every other key is read on its own
    // (92 00 key), and a count that doesn't match the list's throws. readAdvanced: 92 00 with one key; type
    // None when it has none. readAdvancedKeys: both, like the vendor app, one record per
    // advanced key (a SOCD pair once), in list order.
    std::vector<std::uint16_t> advancedKeyList() override;
    AdvancedKey readAdvanced(std::uint16_t key) override;
    std::vector<AdvancedKey> readAdvancedKeys() override;
    // Clears what the record's keys hold now (12 00 type 00, as the vendor app does before every
    // save; a SOCD pair is cleared on both keys), writes it, reads it back and returns the
    // board's advanced keys. Throws before sending anything if advancedProblem() objects, and
    // after writing if the read-back differs.
    std::vector<AdvancedKey> setAdvanced(const AdvancedKey &a) override;
    // The same for several records at once (one list read before, one after): all the keys they
    // occupy are cleared first, then each record is written. Throws before sending anything if
    // a record is refused or two records share a key.
    std::vector<AdvancedKey> setAdvanced(std::span<const AdvancedKey> records) override;
    // Removes the key's advanced key (both keys of a SOCD pair). Returns the board's advanced keys.
    std::vector<AdvancedKey> clearAdvanced(std::uint16_t key) override;
    std::vector<AdvancedKey> clearAdvanced(std::span<const std::uint16_t> keys) override;

    // Macros of the active profile, in blob order (85 00 as the vendor app reads them: 2 bytes
    // for the directory size, the directory, then the blob in packets of 56).
    std::vector<Macro> readMacros() override;
    // Rewrites the whole blob (05 00 in packets of 56; no macros = one empty packet), last
    // step's delay set to 1 ms as the vendor app does, then reads it back and returns what the
    // board has. Throws before sending anything if macrosProblem() objects, and after writing
    // if the read-back differs. Keys bound to macros keep their index.
    std::vector<Macro> writeMacros(std::span<const Macro> macros) override;
    // Removes macro `index` (Board::deleteMacro): keys bound to it are unbound first (all
    // layers), then the blob is written without it, then keys bound to later macros get their
    // index lowered by one.
    MacroDeletion deleteMacro(int index) override;

    // Stored calibration of these keys (all 83 by default, in keyReadOrder() like the vendor app):
    // 94 05 in packets of 9 keys. The vendor app sends it when calibration starts.
    std::vector<KeyCalibration> readCalibration(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    // A calibration session as the vendor app runs it, after readCalibration(): 94 00 now and every
    // second (the keys don't type meanwhile), each 94 02 report handed to onSamples, until
    // keepGoing() returns false; then Finish (94 04), which stores the lowest value each moved key
    // reached as its new bottom. The vendor app has no cancel: leaving also sends Finish. So does
    // this on an error, so the keyboard is never left in calibration mode.
    void calibrate(const std::function<bool()> &keepGoing,
                   const std::function<void(std::span<const CalibrationSample>)> &onSamples) override;

    // A Mural session (08 04): sends the colours nextColors() gives, as one frame of up to 6
    // packets, while keepGoing() returns true. nextColors(out) returns true when the colours
    // changed: that frame goes out at once (32 ms apart at most, the vendor app's animation
    // rate); otherwise the last frame is sent again every second, as the vendor app does. Frames
    // are not echoed and nothing is sent at the end: the board goes back to its stored effect
    // once frames stop.
    void streamMural(const std::function<bool()> &keepGoing,
                     const std::function<bool(std::vector<KeyColor> &)> &nextColors) override;

private:
    // advancedKeyList(); records already read on the way (per-key reads past 28) go in found.
    std::vector<std::uint16_t> listAdvanced(std::vector<AdvancedKey> &found);

    // Sends 12 00 type 00 for each key that has an advanced key, and for the other key of a
    // SOCD pair it is part of.
    void clearKeys(std::span<const std::uint16_t> keys, const std::vector<AdvancedKey> &current);

    // Sends a per-key request (key IDs, or full entries) in packets of perPacket keys and
    // hands each answer entry for a key of that packet to onEntry(frame, offset).
    void perKey(std::uint8_t cmd, std::size_t perPacket, std::size_t entryLen, std::span<const std::uint16_t> keys,
                const std::function<void(std::vector<std::uint8_t> &, std::uint16_t)> &encode,
                const std::function<void(const Frame &, std::size_t)> &onEntry, std::uint8_t sub = 0x00);

    Transport &t_;
};

}  // namespace akko
