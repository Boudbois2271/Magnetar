// SPDX-License-Identifier: GPL-3.0-or-later
// A keyboard that lives in memory: the app's own copy of a board that isn't plugged in, so its
// pages can be used offline. It starts from a whole-keyboard read (keyboard.h) and takes the same
// calls as the real board, with the same checks where they are cheap. What only the hardware can
// do (calibration, live lighting) throws Error.
#pragma once

#include "board.h"
#include "keyboard.h"

namespace akko {

class MemoryBoard : public Board {
public:
    MemoryBoard(const Model &model, KeyboardData data);

    const KeyboardData &data() const { return data_; }
    // Bumped by every call that changes something (switching profile included).
    unsigned revision() const { return revision_; }

    const Model &model() const override { return model_; }

    int profile() override { return data_.active; }
    int profileCount() override { return int(data_.profiles.size()); }
    void setProfile(int index) override;
    std::optional<std::string> profileName(int index) override;
    std::optional<std::string> setProfileName(int index, std::string_view name) override;

    Lighting lighting() override { return active().lighting; }
    void setLighting(const Lighting &l) override;
    void setEffect(int effect) override;  // keeps the colour and speed: the board's own per effect aren't known

    std::uint16_t firmwareVersion() override { return 0; }

    BaseFunctions baseFunctions() override;
    std::uint8_t setBaseSetting(BaseSetting setting, std::uint8_t value) override;  // no restart

    std::vector<std::pair<std::uint16_t, Action>> readLayer(int layer) override;
    Action readKey(int layer, std::uint16_t key) override;
    Action setKey(int layer, std::uint16_t key, const Action &action) override;
    std::vector<std::pair<std::uint16_t, Action>> resetLayer(int layer) override;

    std::vector<KeyTravel> readTravel(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    std::vector<KeyTravel> setTravel(TravelPart part, std::span<const KeyTravel> keys) override;

    std::vector<KeyColor> readColors(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    std::vector<KeyColor> setColors(std::span<const KeyColor> keys) override;

    std::vector<std::uint16_t> advancedKeyList() override;
    AdvancedKey readAdvanced(std::uint16_t key) override;
    std::vector<AdvancedKey> readAdvancedKeys() override;
    std::vector<AdvancedKey> setAdvanced(const AdvancedKey &a) override;
    std::vector<AdvancedKey> setAdvanced(std::span<const AdvancedKey> records) override;
    std::vector<AdvancedKey> clearAdvanced(std::uint16_t key) override;
    std::vector<AdvancedKey> clearAdvanced(std::span<const std::uint16_t> keys) override;

    std::vector<Macro> readMacros() override;
    std::vector<Macro> writeMacros(std::span<const Macro> macros) override;
    MacroDeletion deleteMacro(int index) override;

    // Hardware only: these throw Error("<name> is not plugged in").
    std::vector<KeyCalibration> readCalibration(std::span<const std::uint16_t> keys = keyReadOrder()) override;
    void calibrate(const std::function<bool()> &keepGoing,
                   const std::function<void(std::span<const CalibrationSample>)> &onSamples) override;
    void streamMural(const std::function<bool()> &keepGoing,
                     const std::function<bool(std::vector<KeyColor> &)> &nextColors) override;
    void streamBands(const std::function<bool()> &keepGoing,
                     const std::function<bool(std::array<std::uint8_t, 16> &)> &nextBands,
                     BandsHold *hold = nullptr) override;
    void endBands(BandsHold &hold) override { hold = {}; }

private:
    ProfileData &active() { return data_.profiles.at(std::size_t(data_.active)); }
    std::vector<std::pair<std::uint16_t, Action>> &layerOf(int layer);
    [[noreturn]] void unplugged() const;
    [[noreturn]] void lacks(const std::string &what) const;

    const Model &model_;
    KeyboardData data_;
    unsigned revision_ = 0;
};

}  // namespace akko
