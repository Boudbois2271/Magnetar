// SPDX-License-Identifier: GPL-3.0-or-later
#include "memory_board.h"

#include "frame.h"
#include "macro.h"
#include "models.h"

#include <algorithm>
#include <set>

namespace akko {

namespace {

bool covers(const AdvancedKey &a, std::uint16_t key)
{
    const auto ids = advancedKeyIds(a);
    return std::find(ids.begin(), ids.end(), key) != ids.end();
}

}  // namespace

MemoryBoard::MemoryBoard(const Model &model, KeyboardData data) : model_(model), data_(std::move(data))
{
    if (data_.profiles.empty())
        throw Error(model_.name + ": no profiles to edit");
    data_.active = std::clamp(data_.active, 0, int(data_.profiles.size()) - 1);
}

void MemoryBoard::unplugged() const
{
    throw Error(model_.name + " is not plugged in");
}

void MemoryBoard::lacks(const std::string &what) const
{
    throw Error(model_.name + " has no " + what);
}

void MemoryBoard::setProfile(int index)
{
    if (index < 0 || index >= profileCount())
        throw Error("no such profile: " + std::to_string(index + 1));
    data_.active = index;
    ++revision_;
}

std::optional<std::string> MemoryBoard::profileName(int index)
{
    if (index < 0 || index >= profileCount())
        throw Error("no such profile: " + std::to_string(index + 1));
    return data_.profiles[std::size_t(index)].name;
}

std::optional<std::string> MemoryBoard::setProfileName(int index, std::string_view name)
{
    if (!model_.profileNames())
        lacks("profile names");
    if (index < 0 || index >= profileCount())
        throw Error("no such profile: " + std::to_string(index + 1));
    if (const auto problem = profileNameProblem(name, model_.maxProfileName); !problem.empty())
        throw Error(problem);
    data_.profiles[std::size_t(index)].name = std::string(name);
    ++revision_;
    return data_.profiles[std::size_t(index)].name;
}

void MemoryBoard::setLighting(const Lighting &l)
{
    if (!model_.effect(l[Lighting::Effect]))
        throw Error("no such effect: " + std::to_string(l[Lighting::Effect]));
    if (l[Lighting::Brightness] > model_.maxBrightness || l[Lighting::Speed] > model_.maxSpeed)
        throw Error("brightness or speed out of range");
    active().lighting = l;
    ++revision_;
}

void MemoryBoard::setEffect(int effect)
{
    if (!model_.effect(effect))
        throw Error("no such effect: " + std::to_string(effect));
    active().lighting[Lighting::Effect] = std::uint8_t(effect);
    ++revision_;
}

BaseFunctions MemoryBoard::baseFunctions()
{
    BaseFunctions b = data_.base;
    b.winKeyLock = active().winKeyLock;
    return b;
}

std::uint8_t MemoryBoard::setBaseSetting(BaseSetting setting, std::uint8_t value)
{
    if (!model_.has(setting))
        lacks("such setting");
    const bool flag = setting != BaseSetting::PollingRate;
    if ((flag && value > 1) || (!flag && model_.pollingRateHz(value) == 0))
        throw Error("value out of range: " + std::to_string(value));
    switch (setting) {
    case BaseSetting::WinKeyLock: active().winKeyLock = value; break;
    case BaseSetting::PollingRate: data_.base.pollingRate = value; break;
    case BaseSetting::ComboOptimization: data_.base.comboOptimization = value; break;
    case BaseSetting::AdaptiveCalibration: data_.base.adaptiveCalibration = value; break;
    }
    ++revision_;
    return value;
}

std::vector<std::pair<std::uint16_t, Action>> &MemoryBoard::layerOf(int layer)
{
    if (layer < 0 || layer >= std::min(model_.layerCount(), kLayerCount))
        throw Error("no such layer: " + std::to_string(layer));
    return active().keymap[std::size_t(layer)];
}

std::vector<std::pair<std::uint16_t, Action>> MemoryBoard::readLayer(int layer)
{
    return layerOf(layer);
}

Action MemoryBoard::readKey(int layer, std::uint16_t key)
{
    for (const auto &[id, action] : layerOf(layer))
        if (id == key)
            return action;
    throw Error("no such key: " + std::to_string(key));
}

Action MemoryBoard::setKey(int layer, std::uint16_t key, const Action &action)
{
    for (auto &[id, a] : layerOf(layer))
        if (id == key) {
            a = action;
            ++revision_;
            return a;
        }
    throw Error("no such key: " + std::to_string(key));
}

std::vector<std::pair<std::uint16_t, Action>> MemoryBoard::resetLayer(int layer)
{
    if (!model_.layerReset)
        lacks("layer reset");
    auto &keys = layerOf(layer);
    for (auto &[id, a] : keys)
        a = model_.factoryAction(layer, id);
    ++revision_;
    return keys;
}

std::vector<KeyTravel> MemoryBoard::readTravel(std::span<const std::uint16_t> keys)
{
    if (!model_.travel)
        lacks("per-key travel");
    std::vector<KeyTravel> out;
    for (auto key : keys) {
        const auto &all = active().travel;
        const auto t = std::find_if(all.begin(), all.end(), [&](const KeyTravel &k) { return k.key == key; });
        if (t == all.end())
            throw Error("no such key: " + std::to_string(key));
        out.push_back(*t);
    }
    return out;
}

std::vector<KeyTravel> MemoryBoard::setTravel(TravelPart part, std::span<const KeyTravel> keys)
{
    if (!model_.travel)
        lacks("per-key travel");
    auto &all = active().travel;
    std::vector<std::uint16_t> ids;
    for (const auto &k : keys) {
        if (const auto problem = travelProblem(k, part); !problem.empty())
            throw Error(problem);
        if (std::none_of(all.begin(), all.end(), [&](const KeyTravel &t) { return t.key == k.key; }))
            throw Error("no such key: " + std::to_string(k.key));
        ids.push_back(k.key);
    }
    for (const auto &k : keys) {
        auto &t = *std::find_if(all.begin(), all.end(), [&](const KeyTravel &x) { return x.key == k.key; });
        switch (part) {
        case TravelPart::Actuation:
            t.actuation = k.actuation;
            t.actuationTail = k.actuationTail;
            break;
        case TravelPart::RapidTrigger:
            t.rapidTrigger = k.rapidTrigger;
            t.press = k.press;
            t.release = k.release;
            t.rapidTail = k.rapidTail;
            break;
        case TravelPart::DeadZones:
            t.deadZones = k.deadZones;
            t.deadTop = k.deadTop;
            t.deadBottom = k.deadBottom;
            break;
        }
    }
    ++revision_;
    return readTravel(ids);
}

std::vector<KeyColor> MemoryBoard::readColors(std::span<const std::uint16_t> keys)
{
    if (!model_.perKeyColors)
        lacks("per-key colours");
    std::vector<KeyColor> out;
    for (auto key : keys) {
        const auto &all = active().colors;
        const auto c = std::find_if(all.begin(), all.end(), [&](const KeyColor &k) { return k.key == key; });
        if (c == all.end())
            throw Error("no such key: " + std::to_string(key));
        out.push_back(*c);
    }
    return out;
}

std::vector<KeyColor> MemoryBoard::setColors(std::span<const KeyColor> keys)
{
    if (!model_.perKeyColors)
        lacks("per-key colours");
    auto &all = active().colors;
    std::vector<std::uint16_t> ids;
    for (const auto &k : keys) {
        if (std::none_of(all.begin(), all.end(), [&](const KeyColor &c) { return c.key == k.key; }))
            throw Error("no such key: " + std::to_string(k.key));
        ids.push_back(k.key);
    }
    for (const auto &k : keys)
        std::find_if(all.begin(), all.end(), [&](const KeyColor &c) { return c.key == k.key; })->rgb = k.rgb;
    ++revision_;
    return readColors(ids);
}

std::vector<std::uint16_t> MemoryBoard::advancedKeyList()
{
    std::vector<std::uint16_t> ids;
    for (const auto &a : readAdvancedKeys())
        for (auto id : advancedKeyIds(a))
            ids.push_back(id);
    return ids;
}

AdvancedKey MemoryBoard::readAdvanced(std::uint16_t key)
{
    for (const auto &a : readAdvancedKeys())
        if (covers(a, key))
            return a;
    return {};
}

std::vector<AdvancedKey> MemoryBoard::readAdvancedKeys()
{
    if (model_.advancedTypes.empty())
        lacks("advanced keys");
    return active().advanced;
}

std::vector<AdvancedKey> MemoryBoard::setAdvanced(const AdvancedKey &a)
{
    return setAdvanced(std::span<const AdvancedKey>(&a, 1));
}

std::vector<AdvancedKey> MemoryBoard::setAdvanced(std::span<const AdvancedKey> records)
{
    if (model_.advancedTypes.empty())
        lacks("advanced keys");
    std::set<std::uint16_t> keys;
    for (const auto &a : records) {
        if (!model_.has(a.type))
            lacks("such advanced key");
        if (const auto problem = advancedProblem(a); !problem.empty())
            throw Error(problem);
        for (auto id : advancedKeyIds(a))
            if (!keys.insert(id).second)
                throw Error("two advanced keys on key " + std::to_string(id));
    }
    clearAdvanced(std::vector<std::uint16_t>(keys.begin(), keys.end()));
    for (const auto &a : records)
        active().advanced.push_back(a);
    ++revision_;
    return active().advanced;
}

std::vector<AdvancedKey> MemoryBoard::clearAdvanced(std::uint16_t key)
{
    return clearAdvanced(std::span<const std::uint16_t>(&key, 1));
}

std::vector<AdvancedKey> MemoryBoard::clearAdvanced(std::span<const std::uint16_t> keys)
{
    if (model_.advancedTypes.empty())
        lacks("advanced keys");
    auto &all = active().advanced;
    std::erase_if(all, [&](const AdvancedKey &a) {
        return std::any_of(keys.begin(), keys.end(), [&](std::uint16_t k) { return covers(a, k); });
    });
    ++revision_;
    return all;
}

std::vector<Macro> MemoryBoard::readMacros()
{
    if (!model_.macros)
        lacks("macros");
    return active().macros;
}

std::vector<Macro> MemoryBoard::writeMacros(std::span<const Macro> macros)
{
    if (!model_.macros)
        lacks("macros");
    if (const auto problem = macrosProblem(macros, model_.macroNamesOptional); !problem.empty())
        throw Error(problem);
    auto &stored = active().macros;
    stored.clear();
    for (const auto &m : macros)
        stored.push_back(normalizedMacro(m));
    if (model_.macrosShared)
        for (auto &p : data_.profiles)
            p.macros = stored;  // self-assignment for the active one: harmless
    ++revision_;
    return active().macros;
}

Board::MacroDeletion MemoryBoard::deleteMacro(int index)
{
    auto macros = readMacros();
    if (index < 0 || index >= static_cast<int>(macros.size()))
        throw Error("no such macro: " + std::to_string(index + 1));
    MacroDeletion out;
    const int layers = std::min(model_.layerCount(), kLayerCount);
    // The active profile, then (macros shared by every profile) the others.
    auto rebind = [&](bool removed) {
        for (int q = 0; q < int(data_.profiles.size()); ++q) {
            const bool on = q == data_.active;
            if (!on && !model_.macrosShared)
                continue;
            for (int l = 0; l < layers; ++l)
                for (auto &[key, action] : data_.profiles[std::size_t(q)].keymap[std::size_t(l)]) {
                    const auto b = macroBinding(action);
                    if (!b || (removed ? b->index != index : b->index <= index))
                        continue;
                    Action next = kUnbound;
                    if (!removed) {
                        auto lowered = *b;
                        --lowered.index;
                        next = macroAction(lowered);
                    }
                    action = next;
                    out.keys.push_back({l, key, next, on ? -1 : q});
                }
        }
    };
    rebind(true);
    macros.erase(macros.begin() + index);
    out.macros = writeMacros(macros);
    rebind(false);
    return out;
}

std::vector<KeyCalibration> MemoryBoard::readCalibration(std::span<const std::uint16_t>)
{
    unplugged();
}

void MemoryBoard::calibrate(const std::function<bool()> &, const std::function<void(std::span<const CalibrationSample>)> &)
{
    unplugged();
}

void MemoryBoard::streamMural(const std::function<bool()> &, const std::function<bool(std::vector<KeyColor> &)> &)
{
    unplugged();
}

void MemoryBoard::streamBands(const std::function<bool()> &, const std::function<bool(std::array<std::uint8_t, 16> &)> &,
                              BandsHold *hold)
{
    if (hold)
        *hold = {};
    unplugged();
}

}  // namespace akko
