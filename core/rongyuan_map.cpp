// SPDX-License-Identifier: GPL-3.0-or-later
#include "rongyuan_map.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace akko::ry {

namespace {

// Layer 0 of our board (akko-capture-3151-reads1.txt, GET_KEYMATRIX l0 p0-p5), matched to
// Magnetar's IDs by each key's factory usage on the BY Tech board (keymap.cpp kFactoryDefault).
// Indexes 11, 29, 35, 47, 53 and 90 on are empty; 10 and 75 are the ISO keys (see the header).
constexpr KeyPosition kPositions[] = {
    {0, 0x01, 0x29, "Esc"},      {1, 0x0e, 0x35, "`"},        {2, 0x1c, 0x2b, "Tab"},
    {3, 0x2a, 0x39, "Caps"},     {4, 0x37, 0xe1, "LShift"},   {5, 0x43, 0xe0, "LCtrl"},
    {6, 0x02, 0x3a, "F1"},       {7, 0x0f, 0x1e, "1"},        {8, 0x1d, 0x14, "Q"},
    {9, 0x2b, 0x04, "A"},        {12, 0x03, 0x3b, "F2"},      {13, 0x10, 0x1f, "2"},
    {14, 0x1e, 0x1a, "W"},       {15, 0x2c, 0x16, "S"},       {16, 0x38, 0x1d, "Z"},
    {17, 0x44, 0xe3, "LWin"},    {18, 0x04, 0x3c, "F3"},      {19, 0x11, 0x20, "3"},
    {20, 0x1f, 0x08, "E"},       {21, 0x2d, 0x07, "D"},       {22, 0x39, 0x1b, "X"},
    {23, 0x45, 0xe2, "LAlt"},    {24, 0x05, 0x3d, "F4"},      {25, 0x12, 0x21, "4"},
    {26, 0x20, 0x15, "R"},       {27, 0x2e, 0x09, "F"},       {28, 0x3a, 0x06, "C"},
    {30, 0x06, 0x3e, "F5"},      {31, 0x13, 0x22, "5"},       {32, 0x21, 0x17, "T"},
    {33, 0x2f, 0x0a, "G"},       {34, 0x3b, 0x19, "V"},       {36, 0x07, 0x3f, "F6"},
    {37, 0x14, 0x23, "6"},       {38, 0x22, 0x1c, "Y"},       {39, 0x30, 0x0b, "H"},
    {40, 0x3c, 0x05, "B"},       {41, 0x46, 0x2c, "Space"},   {42, 0x08, 0x40, "F7"},
    {43, 0x15, 0x24, "7"},       {44, 0x23, 0x18, "U"},       {45, 0x31, 0x0d, "J"},
    {46, 0x3d, 0x11, "N"},       {48, 0x09, 0x41, "F8"},      {49, 0x16, 0x25, "8"},
    {50, 0x24, 0x0c, "I"},       {51, 0x32, 0x0e, "K"},       {52, 0x3e, 0x10, "M"},
    {54, 0x0a, 0x42, "F9"},      {55, 0x17, 0x26, "9"},       {56, 0x25, 0x12, "O"},
    {57, 0x33, 0x0f, "L"},       {58, 0x3f, 0x36, ","},       {59, 0x47, 0xe6, "RAlt"},
    {60, 0x0b, 0x43, "F10"},     {61, 0x18, 0x27, "0"},       {62, 0x26, 0x13, "P"},
    {63, 0x34, 0x33, ";"},       {64, 0x40, 0x37, "."},       {65, 0x48, 0x00, "Fn"},
    {66, 0x0c, 0x44, "F11"},     {67, 0x19, 0x2d, "-"},       {68, 0x27, 0x2f, "["},
    {69, 0x35, 0x34, "'"},       {70, 0x41, 0x38, "/"},       {71, 0x49, 0xe4, "RCtrl"},
    {72, 0x0d, 0x45, "F12"},     {73, 0x1a, 0x2e, "="},       {74, 0x28, 0x30, "]"},
    {76, 0x42, 0xe5, "RShift"},  {77, 0x4c, 0x50, "Left"},    {78, 0x63, 0x4c, "Delete"},
    {79, 0x1b, 0x2a, "Backspace"}, {80, 0x29, 0x31, "\\"},    {81, 0x36, 0x28, "Enter"},
    {82, 0x4a, 0x52, "Up"},      {83, 0x4b, 0x51, "Down"},    {84, 0x62, 0x49, "Insert"},
    {85, 0x64, 0x4a, "Home"},    {86, 0x66, 0x4b, "PgUp"},    {87, 0x67, 0x4e, "PgDn"},
    {88, 0x65, 0x4d, "End"},     {89, 0x4d, 0x4f, "Right"},
};
static_assert(std::size(kPositions) == kKeyCount);

std::uint8_t u8(int v)
{
    return static_cast<std::uint8_t>(v);
}

bool liveUsage(std::uint8_t u)
{
    return u >= 0x04;  // 01-03 are HID error codes: the board sends nothing for them
}

// Lighting keys: the factory Fn table of each board puts these on the same keys (↑ ↓, - =,
// ← →, \), which is how the bytes are paired. Magnetar's side: keymap.h lightingAction().
struct LightingPair {
    Config config;
    LightingTarget target;
    LightingStep step;
};
constexpr LightingPair kLighting[] = {
    {{0x0d, 0x02, 0x01, 0x00}, LightingTarget::Brightness, LightingStep::Increase},  // Fn+↑
    {{0x0d, 0x02, 0x02, 0x00}, LightingTarget::Brightness, LightingStep::Decrease},  // Fn+↓
    {{0x0d, 0x03, 0x02, 0x00}, LightingTarget::Speed, LightingStep::Increase},       // Fn+=
    {{0x0d, 0x03, 0x01, 0x00}, LightingTarget::Speed, LightingStep::Decrease},       // Fn+-
    {{0x0d, 0x05, 0x00, 0x01}, LightingTarget::Direction, LightingStep::Increase},   // Fn+→
    {{0x0d, 0x05, 0x00, 0x02}, LightingTarget::Direction, LightingStep::Decrease},   // Fn+←
    {{0x0d, 0x05, 0x01, 0x00}, LightingTarget::Colour, LightingStep::Cycle},         // Fn+\ .
};

}  // namespace

// ---- Key positions ----

std::span<const KeyPosition> keyPositions()
{
    return kPositions;
}

std::optional<std::uint16_t> keyIdAt(int index)
{
    for (const auto &p : kPositions)
        if (p.index == index)
            return p.id;
    return std::nullopt;
}

std::optional<int> matrixIndex(std::uint16_t id)
{
    for (const auto &p : kPositions)
        if (p.id == id)
            return p.index;
    return std::nullopt;
}

// ---- Key configs ↔ Magnetar actions ----

std::optional<Action> toAction(const Config &c, std::span<const RyMacro> macros)
{
    switch (c[0]) {
    case config::kKey: {
        std::uint8_t mods = 0;
        std::vector<std::uint8_t> keys;
        for (int i = 1; i <= 3; ++i) {
            if (!liveUsage(c[i]))
                continue;
            if (isModifierUsage(c[i]))
                mods |= u8(1 << (c[i] - 0xe0));
            else
                keys.push_back(c[i]);
        }
        if (keys.size() > 2)
            return std::nullopt;
        if (mods == 0 && keys.empty())
            return c == Config{} ? std::optional<Action>(kUnbound) : std::nullopt;
        if (keys.size() == 2)
            return Action{0x00, mods, keys[1], keys[0]};
        if (keys.size() == 1)
            return mods ? Action{0x00, mods, keys[0], 0x00} : keyAction(keys[0]);
        return Action{0x00, mods, 0x00, 0x00};
    }
    case config::kMouse:
        if (c[1] || c[3] || c[2] < 1 || c[2] > 5)
            return std::nullopt;
        return mouseAction(c[2]);
    case config::kConsumer:
        if (c[1])
            return std::nullopt;
        return consumerAction(std::uint16_t(c[2] | c[3] << 8));
    case config::kProfile:
        if (c[1] || c[2] != 4 || c[3] >= kProfileCount)
            return std::nullopt;
        return Action{0x09, 0x00, 0x00, c[3]};
    case config::kMacro: {
        if (c[3] || c[2] >= kMacroSlots)
            return std::nullopt;
        MacroBinding b{c[2], MacroLoop::Times, 1};
        if (c[1] == 0) {
            if (c[2] < macros.size())
                b.count = std::clamp<int>(macros[c[2]].repeat, 1, kMaxMacroRepeat);
        } else if (c[1] == 1) {
            b = {c[2], MacroLoop::UntilKeyPressed, 0};
        } else if (c[1] == 2) {
            b = {c[2], MacroLoop::WhileHeld, 0};
        } else {
            return std::nullopt;
        }
        return macroAction(b);
    }
    case config::kFunction:
        if (c == Config{config::kFunction, 0x01, 0x00, 0x00})
            return layerAction(0);
        return std::nullopt;
    case config::kLighting:
        for (const auto &l : kLighting)
            if (l.config == c)
                return lightingAction(l.target, l.step);
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

std::optional<Config> toConfig(const Action &a)
{
    if (a == kUnbound)
        return Config{};
    switch (actionKind(a)) {
    case ActionKind::Key: {
        const auto combo = keyCombo(a);
        std::vector<std::uint8_t> usages;
        for (int bit = 0; bit < 8; ++bit)
            if (combo->modifiers & (1 << bit))
                usages.push_back(u8(0xe0 + bit));
        usages.insert(usages.end(), combo->keys.begin(), combo->keys.end());
        if (usages.empty() || usages.size() > 3)
            return std::nullopt;
        if (usages.size() == 1)
            return Config{config::kKey, 0x00, usages[0], 0x00};  // a lone usage sits in b2
        return Config{config::kKey, usages[0], usages[1], usages.size() == 3 ? usages[2] : u8(0)};
    }
    case ActionKind::Mouse:
        if (a[2] != 0x01 || a[3] || a[1] < 1 || a[1] > 5)
            return std::nullopt;
        return Config{config::kMouse, 0x00, a[1], 0x00};
    case ActionKind::Consumer:
        if (a[1])
            return std::nullopt;
        return Config{config::kConsumer, 0x00, a[3], a[2]};
    case ActionKind::Macro: {
        const auto b = macroBinding(a);
        if (!b || b->index >= kMacroSlots)
            return std::nullopt;
        const std::uint8_t kind = b->loop == MacroLoop::Times ? 0 : b->loop == MacroLoop::UntilKeyPressed ? 1 : 2;
        return Config{config::kMacro, kind, u8(b->index), 0x00};
    }
    case ActionKind::Profile:
        if (a[1] || a[2] || a[3] >= kProfileCount)
            return std::nullopt;
        return Config{config::kProfile, 0x00, 0x04, a[3]};
    case ActionKind::Layer:
        if (a == layerAction(0))
            return Config{config::kFunction, 0x01, 0x00, 0x00};
        return std::nullopt;  // Fn1: the board has no second Fn key
    case ActionKind::Lighting:
        for (const auto &l : kLighting)
            if (lightingAction(l.target, l.step) == a)
                return l.config;
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

// ---- Macros ----

Macro toMacro(const RyMacro &m)
{
    Macro out;
    for (const auto &e : m.events)
        out.steps.push_back({e.press, e.delayMs, e.usage, kMacroKey});
    return out;
}

std::optional<RyMacro> toRyMacro(const Macro &m, std::uint16_t repeat)
{
    RyMacro out;
    out.repeat = repeat;
    for (const auto &s : m.steps) {
        if (s.kind != kMacroKey)
            return std::nullopt;
        out.events.push_back({s.usage, s.press, s.delayMs});
    }
    return out;
}

// ---- Travel ----

std::uint16_t toMagnetarUnits(std::uint16_t raw, int unitsPerMm)
{
    return std::uint16_t(std::lround(double(raw) * 200.0 / unitsPerMm));
}

std::uint16_t toBoardUnits(std::uint16_t units, int unitsPerMm)
{
    return std::uint16_t(std::lround(double(units) * unitsPerMm / 200.0));
}

KeyTravel toTravel(std::uint16_t id, const KeyMagnetism &m)
{
    KeyTravel t;
    t.key = id;
    t.actuation = m.press;
    t.rapidTrigger = (m.mode & kRapidTrigger) != 0;
    t.press = m.rtPress;
    t.release = m.rtLift;
    t.deadZones = m.topDead != 0 || m.bottomDead != 0;
    t.deadTop = m.topDead;
    t.deadBottom = m.bottomDead;
    return t;
}

KeyMagnetism fromTravel(const KeyTravel &t, const KeyMagnetism &current)
{
    KeyMagnetism m = current;
    if (current.lift == current.press)
        m.lift = t.actuation;
    m.press = t.actuation;
    m.mode = u8(t.rapidTrigger ? current.mode | kRapidTrigger : current.mode & ~kRapidTrigger);
    m.rtPress = t.press;
    m.rtLift = t.release;
    m.topDead = t.deadZones ? t.deadTop : 0;
    m.bottomDead = t.deadZones ? t.deadBottom : 0;
    return m;
}

// ---- Advanced keys ----

namespace {

// A row byte as Magnetar's DKS stage bytes. Once at a phase = fire at that stage; "until next" =
// held from that stage to the next; "across" = held from that stage to the last one.
std::optional<std::array<std::uint8_t, kDksStages>> rowStages(std::uint8_t row)
{
    const auto phases = dksPhases(row);
    DksPattern pattern;
    int lastEnd = -1;
    for (int p = 0; p < 4; ++p) {
        DksStroke s;
        switch (phases[p]) {
        case DksAction::None: continue;
        case DksAction::Once: s = {p, p}; break;
        case DksAction::UntilNext: s = {p, p + 1}; break;
        case DksAction::Across: s = {p, 3}; break;
        }
        // "Until next" at the last phase and "across" from the last two have no stage to end at.
        const bool tooLate = (phases[p] == DksAction::UntilNext && p == 3) || (phases[p] == DksAction::Across && p >= 2);
        if (tooLate || s.from <= lastEnd)
            return std::nullopt;
        lastEnd = s.to;
        pattern.push_back(s);
    }
    return dksPatternStages(pattern);
}

std::optional<std::uint8_t> stagesRow(const std::array<std::uint8_t, kDksStages> &stages)
{
    const auto index = dksPatternIndex(stages);
    if (!index)
        return std::nullopt;
    std::array<DksAction, 4> phases{};
    for (const auto &s : dksPatterns()[*index]) {
        if (s.from < 0)
            continue;
        if (s.to == s.from)
            phases[s.from] = DksAction::Once;
        else if (s.to == s.from + 1)
            phases[s.from] = DksAction::UntilNext;
        else if (s.to == 3)
            phases[s.from] = DksAction::Across;
        else
            return std::nullopt;  // held across stages but ending before the last one
    }
    return dksRowByte(phases);
}

}  // namespace

std::optional<AdvancedKey> toAdvanced(std::uint16_t id, const RyDks &d)
{
    AdvancedKey a = makeAdvanced(AdvancedType::Dks, id);
    a.depths = {d.trigger, d.actuation, d.actuation, d.trigger};
    for (std::size_t r = 0; r < kDksRows; ++r) {
        const auto stages = rowStages(d.rows[r]);
        if (!stages)
            return std::nullopt;
        if (d.configs[r] == Config{}) {
            a.rows[r] = {kNoAction, *stages};
            continue;
        }
        const auto action = toAction(d.configs[r]);
        if (!action)
            return std::nullopt;
        a.rows[r] = {*action, *stages};
    }
    return a;
}

std::optional<RyDks> toRyDks(const AdvancedKey &a)
{
    if (a.type != AdvancedType::Dks || a.depths[2] != a.depths[1] || a.depths[3] != a.depths[0])
        return std::nullopt;
    RyDks d;
    d.trigger = a.depths[0];
    d.actuation = a.depths[1];
    for (std::size_t r = 0; r < kDksRows; ++r) {
        const auto row = stagesRow(a.rows[r].stages);
        if (!row)
            return std::nullopt;
        d.rows[r] = *row;
        if (a.rows[r].action == kNoAction)
            continue;
        const auto config = toConfig(a.rows[r].action);
        if (!config)
            return std::nullopt;
        d.configs[r] = *config;
    }
    return d;
}

AdvancedKey snapTapAsSocd(std::uint16_t id, std::uint16_t partnerId)
{
    AdvancedKey a = makeAdvanced(AdvancedType::Socd, id);
    a.key2 = partnerId;
    a.mode = SocdMode::LastInput;
    return a;
}

}  // namespace akko::ry
