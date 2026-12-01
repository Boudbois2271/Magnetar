// SPDX-License-Identifier: GPL-3.0-or-later
#include "profile.h"

#include "bytech_board.h"
#include "models.h"

#include <algorithm>
#include <map>
#include <set>

namespace akko {

ProfileData readProfile(Board &kb, int profile)
{
    const Model &m = kb.model();
    ProfileData d;
    if (m.profileNames())
        d.name = kb.profileName(profile);
    d.lighting = kb.lighting();
    if (m.has(BaseSetting::WinKeyLock))
        d.winKeyLock = kb.baseFunctions().winKeyLock;
    for (int layer = 0; layer < std::min(m.layerCount(), kLayerCount); ++layer)
        d.keymap[layer] = kb.readLayer(layer);
    if (m.travel)
        d.travel = kb.readTravel();
    if (m.perKeyColors)
        d.colors = kb.readColors();
    if (!m.advancedTypes.empty())
        d.advanced = kb.readAdvancedKeys();
    if (m.macros)
        d.macros = kb.readMacros();
    return d;
}

bool capturedActionForm(const Action &a)
{
    switch (actionKind(a)) {
    case ActionKind::Key: {
        const auto c = keyCombo(a);
        try {
            return comboAction(c->modifiers, c->keys) == a;
        } catch (const Error &) {
            return false;
        }
    }
    case ActionKind::Mouse: return a[1] >= 1 && a[1] <= 5 && a[2] == 0x01 && a[3] == 0x00;
    case ActionKind::Consumer: return a[1] == 0x00 && (a[2] || a[3]);
    case ActionKind::Macro:
        return (a[1] == 0x01 && a[2] >= 1) || ((a[1] == 0x02 || a[1] == 0x04) && a[2] == 0x00);
    case ActionKind::Lighting: return a[1] <= 4 && a[2] <= 2 && a[3] == 0x00;
    case ActionKind::Layer: return (a[1] == 0x00 || a[1] == 0x01) && a[2] == 0x00 && a[3] == 0x00;
    case ActionKind::Special: return true;  // only 11 00 00 00 maps to Special
    case ActionKind::Unbound: return true;
    case ActionKind::System: return a == kLightingToggle;  // Magnetar offers it under Action
    default: return false;
    }
}

namespace {

std::string hexKey(std::uint16_t key)
{
    static const char *digits = "0123456789abcdef";
    std::string s;
    for (int shift = key > 0xff ? 12 : 4; shift >= 0; shift -= 4)
        s += digits[(key >> shift) & 0xf];
    return s;
}

const std::set<std::uint16_t> &allKeys()
{
    static const std::set<std::uint16_t> keys = [] {
        std::set<std::uint16_t> s;
        for (const auto &k : layout())
            s.insert(k.id);
        return s;
    }();
    return keys;
}

// The entries by key, after checking they are exactly the keyboard's 83 keys.
template <typename T, typename KeyOf>
std::map<std::uint16_t, T> byKey(const std::vector<T> &entries, KeyOf keyOf, const std::string &what)
{
    std::map<std::uint16_t, T> m;
    for (const auto &e : entries) {
        const std::uint16_t k = keyOf(e);
        if (!allKeys().count(k))
            throw Error(what + ": no key " + hexKey(k) + " on this keyboard");
        if (!m.emplace(k, e).second)
            throw Error(what + ": key " + hexKey(k) + " twice");
    }
    if (m.size() != allKeys().size())
        throw Error(what + ": " + std::to_string(allKeys().size() - m.size()) + " keys missing");
    return m;
}

}  // namespace

std::vector<RestoreStep> planRestore(const ProfileData &want, const ProfileData &now)
{
    return planRestore(want, now, *findModel(kModelTac75heV2));
}

std::vector<RestoreStep> planRestore(const ProfileData &want, const ProfileData &now, const Model &model)
{
    using Kind = RestoreStep::Kind;
    std::vector<RestoreStep> steps;

    // Everything is checked before the first step is planned, so a refused file sends nothing.
    // What the model doesn't have is neither read (readProfile) nor written.
    if (model.profileNames() && want.name && want.name != now.name) {
        if (const auto p = profileNameProblem(*want.name, model.maxProfileName); !p.empty())
            throw Error("profile name: " + p);
        steps.push_back({Kind::Name});
    }

    auto normalized = [](const std::vector<Macro> &ms) {
        std::vector<Macro> out;
        for (const auto &m : ms)
            out.push_back(normalizedMacro(m));
        return out;
    };
    if (model.macros && normalized(want.macros) != normalized(now.macros)) {
        if (const auto p = macrosProblem(want.macros, model.macroNamesOptional); !p.empty())
            throw Error("macros: " + p);
        steps.push_back({Kind::Macros});
    }

    for (int layer = 0; layer < std::min(model.layerCount(), kLayerCount); ++layer) {
        const auto first = [](const auto &e) { return e.first; };
        const std::string layerName = model.layerNames[std::size_t(layer)] + " layer";
        const auto w = byKey(want.keymap[layer], first, layerName);
        const auto n = byKey(now.keymap[layer], first, layerName);
        for (const auto &[key, entry] : w) {
            const Action &a = entry.second;
            if (n.at(key).second == a)
                continue;
            if (!capturedActionForm(a) && a != model.factoryAction(layer, key))
                throw Error(layerName + ": key " + hexKey(key) + ": action " + actionHex(a) +
                            " is not a form captured from the vendor app");
            RestoreStep s{Kind::Key};
            s.layer = layer;
            s.key = key;
            s.action = a;
            steps.push_back(s);
        }
    }

    // Advanced keys: records the board doesn't hold exactly are written (their keys cleared
    // first by setAdvanced); records the file doesn't have are cleared (a SOCD pair whole).
    std::set<std::uint16_t> used;
    for (const auto &a : want.advanced) {
        if (!model.has(a.type))
            throw Error("advanced keys: this keyboard has no type " + std::to_string(int(a.type)) + " advanced keys");
        for (auto id : advancedKeyIds(a)) {
            if (!allKeys().count(id))
                throw Error("advanced keys: no key " + hexKey(id) + " on this keyboard");
            if (!used.insert(id).second)
                throw Error("advanced keys: two on key " + hexKey(id));
        }
    }
    RestoreStep clear{Kind::ClearAdvanced};
    for (const auto &a : now.advanced)
        if (std::find(want.advanced.begin(), want.advanced.end(), a) == want.advanced.end())
            clear.keys.push_back(a.key);
    RestoreStep write{Kind::Advanced};
    for (const auto &a : want.advanced)
        if (std::find(now.advanced.begin(), now.advanced.end(), a) == now.advanced.end()) {
            if (const auto p = advancedProblem(a); !p.empty())
                throw Error("advanced keys: " + p);
            write.advanced.push_back(a);
        }

    const auto travelKey = [](const KeyTravel &t) { return t.key; };
    const auto wt = model.travel ? byKey(want.travel, travelKey, "travel") : std::map<std::uint16_t, KeyTravel>{};
    const auto nt = model.travel ? byKey(now.travel, travelKey, "travel") : std::map<std::uint16_t, KeyTravel>{};
    std::vector<RestoreStep> travel;
    for (auto part : {TravelPart::Actuation, TravelPart::RapidTrigger, TravelPart::DeadZones}) {
        RestoreStep s{Kind::Travel};
        s.part = part;
        for (const auto &[key, t] : wt) {
            if (samePart(t, nt.at(key), part))
                continue;
            if (const auto p = travelProblem(t, part); !p.empty())
                throw Error("travel: key " + hexKey(key) + ": " + p);
            s.travel.push_back(t);
        }
        if (!s.travel.empty())
            travel.push_back(std::move(s));
    }

    const auto colorKey = [](const KeyColor &c) { return c.key; };
    const auto wc = model.perKeyColors ? byKey(want.colors, colorKey, "key colours") : std::map<std::uint16_t, KeyColor>{};
    const auto nc = model.perKeyColors ? byKey(now.colors, colorKey, "key colours") : std::map<std::uint16_t, KeyColor>{};
    RestoreStep colors{Kind::Colors};
    for (const auto &[key, c] : wc)
        if (c != nc.at(key))
            colors.colors.push_back(c);

    const auto &l = want.lighting;
    if (l.bytes != now.lighting.bytes
        && (!model.effect(l[Lighting::Effect]) || l[Lighting::ColorMode] > 7
            || l[Lighting::Brightness] > model.maxBrightness || l[Lighting::Speed] > model.maxSpeed))
        throw Error("lighting: a value out of range");

    if (!clear.keys.empty())
        steps.push_back(std::move(clear));
    if (!write.advanced.empty())
        steps.push_back(std::move(write));
    for (auto &s : travel)
        steps.push_back(std::move(s));
    if (!colors.colors.empty())
        steps.push_back(std::move(colors));
    if (model.has(BaseSetting::WinKeyLock) && want.winKeyLock != now.winKeyLock)
        steps.push_back({Kind::WinKeyLock});
    // 04 02 loads the new effect's own colour and speed, so the whole block follows it.
    if (l[Lighting::Effect] != now.lighting[Lighting::Effect])
        steps.push_back({Kind::Effect});
    if (l.bytes != now.lighting.bytes)
        steps.push_back({Kind::Lighting});
    return steps;
}

void applyRestore(Board &kb, int profile, const ProfileData &want, const std::vector<RestoreStep> &steps)
{
    using Kind = RestoreStep::Kind;
    for (const auto &s : steps) {
        switch (s.kind) {
        case Kind::Name:
            if (kb.setProfileName(profile, *want.name) != want.name)
                throw Error("the keyboard didn't keep the profile name");
            break;
        case Kind::Macros: kb.writeMacros(want.macros); break;
        case Kind::Key: kb.setKey(s.layer, s.key, s.action); break;
        case Kind::ClearAdvanced: kb.clearAdvanced(s.keys); break;
        case Kind::Advanced: kb.setAdvanced(s.advanced); break;
        case Kind::Travel: kb.setTravel(s.part, s.travel); break;
        case Kind::Colors: kb.setColors(s.colors); break;
        case Kind::WinKeyLock: kb.setBaseSetting(BaseSetting::WinKeyLock, want.winKeyLock ? 1 : 0); break;
        case Kind::Effect: kb.setEffect(want.lighting[Lighting::Effect]); break;
        case Kind::Lighting:
            kb.setLighting(want.lighting);
            if (kb.lighting().bytes != want.lighting.bytes)
                throw Error("the keyboard didn't keep the lighting");
            break;
        }
    }
}

}  // namespace akko
