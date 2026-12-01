// SPDX-License-Identifier: GPL-3.0-or-later
#include "cli.h"
#include "bytech_board.h"
#include "lights.h"
#include "models.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <unistd.h>

namespace fs = std::filesystem;

namespace akko::cli {

namespace {

const char *const kUsage =
    "usage: magctl [-h] [--keyboard KEYBOARD]\n"
    "               {status,profile,brightness,color,on,off,toggle,keymap,key,settings,boards} ...\n";

// Every model's brightness range, "0-20 on v2, 0-4 on v1".
std::string brightnessRanges()
{
    std::string out;
    for (const Model &m : models()) {
        const std::string alias = m.id.substr(m.id.rfind('-') + 1);
        out += (out.empty() ? "" : ", ") + std::string("0-") + std::to_string(m.maxBrightness) + " on " + alias;
    }
    return out;
}

std::string help()
{
    return std::string(kUsage) +
    "\n"
    "Akko TAC75 HE profile/lighting control\n"
    "\n"
    "options:\n"
    "  --keyboard KEYBOARD\n"
    "                the keyboard to use when several are plugged in: v1, v2, a model ID\n"
    "                (tac75he-v1, tac75he-v2) or a board's identity from 'boards';\n"
    "                default $MAGCTL_KEYBOARD, else the first one found\n"
    "\n"
    "commands:\n"
    "  status        print state as JSON (default)\n"
    "  profile N     switch onboard profile (1-based)\n"
    "  brightness N  set brightness (" + brightnessRanges() + ")\n"
    "  color VALUE   set color #rrggbb, or 'rainbow'\n"
    "  on            lighting on\n"
    "  off           lighting off\n"
    "  toggle        lighting toggle\n"
    "  keymap LAYER [reset]\n"
    "                print a layer of the active profile (default, fn, fn1);\n"
    "                reset puts default or fn back to factory\n"
    "  key LAYER KEY [ACTION]\n"
    "                print or set one key; KEY = hex key ID (e.g. 2a for Caps),\n"
    "                ACTION = 4 hex bytes ('00 00 00 29'), 'factory' or 'unbound'\n"
    "  settings [NAME VALUE]\n"
    "                print or set Base Functions: win-key-lock, combo-optimization,\n"
    "                adaptive-calibration (on/off), polling-rate (Hz; the keyboard restarts);\n"
    "                v1: debounce (ms), wasd-swap, anti-mistouch (on/off), rt-stability\n"
    "                (0 off to 5, 25 ms each), idle-sleep-bt, idle-sleep-24g, deep-sleep-bt,\n"
    "                deep-sleep-24g (seconds, 0 = never)\n"
    "  boards        list the supported keyboards plugged in\n"
    "\n"
    "Every command prints the keyboard state as one line of JSON.\n";
}

const char *const kChoices = "status, profile, brightness, color, on, off, toggle, keymap, key, settings, boards";

Parsed parseCommand(const std::vector<std::string> &args);

Parsed usageError(const std::string &what)
{
    return {std::nullopt, std::string(kUsage) + "magctl: error: " + what + "\n", 2};
}

// Python's int(): surrounding whitespace, an optional sign, digits. Huge values saturate,
// which gives the same results here (brightness clamps, profile is out of range).
std::optional<int> parseInt(const std::string &text)
{
    std::size_t i = 0, end = text.size();
    while (i < end && std::isspace(static_cast<unsigned char>(text[i])))
        ++i;
    while (end > i && std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    bool negative = false;
    if (i < end && (text[i] == '+' || text[i] == '-'))
        negative = text[i++] == '-';
    if (i == end)
        return std::nullopt;
    long long v = 0;
    for (; i < end; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(text[i])))
            return std::nullopt;
        v = std::min<long long>(v * 10 + (text[i] - '0'), INT_MAX);
    }
    return static_cast<int>(negative ? -v : v);
}

std::string lower(std::string s)
{
    for (auto &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string statusJson(Board &kb, const std::string &stateFile)
{
    // Same reads, in the same order, as the Python tool.
    const Lighting l = kb.lighting();
    const int profile = kb.profile() + 1;
    const int count = kb.profileCount();
    char buf[320];
    std::snprintf(buf, sizeof buf,
                  "{\"connected\": true, \"profile\": %d, \"profileCount\": %d, \"effect\": %d, "
                  "\"rainbow\": %s, \"color\": \"#%02x%02x%02x\", \"brightness\": %d, "
                  "\"maxBrightness\": %d, \"on\": %s, \"lastBrightness\": %d}\n",
                  profile, count, l[Lighting::Effect], l.rainbow() ? "true" : "false", l[Lighting::Red],
                  l[Lighting::Green], l[Lighting::Blue], l[Lighting::Brightness], kb.model().maxBrightness,
                  l[Lighting::Brightness] > 0 ? "true" : "false", lastBrightnessOr(stateFile, kb.model().maxBrightness));
    return buf;
}

// ---- keymap ----------------------------------------------------------------

const char *const kLayerNames[kLayerCount] = {"default", "fn", "fn1"};

std::optional<int> parseLayer(const std::string &text)
{
    const std::string l = lower(text);
    for (int i = 0; i < kLayerCount; ++i)
        if (l == kLayerNames[i])
            return i;
    return std::nullopt;
}

// A key ID as akko-protocol.md writes it ("2a"), with or without 0x; only the board's 83 keys.
std::optional<std::uint16_t> parseKeyId(const std::string &text)
{
    std::string h = lower(text);
    if (h.rfind("0x", 0) == 0)
        h = h.substr(2);
    if (h.empty() || h.size() > 4 || !std::all_of(h.begin(), h.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }))
        return std::nullopt;
    const auto id = static_cast<std::uint16_t>(std::stoul(h, nullptr, 16));
    for (const auto &k : layout())
        if (k.id == id)
            return id;
    return std::nullopt;
}

// "00 00 00 29", "00000029" or "unbound", normalised to actionHex() form.
std::optional<Action> parseActionText(const std::string &text)
{
    const std::string t = lower(text);
    if (t == "unbound")
        return kUnbound;
    std::string digits;
    for (char c : t)
        if (c != ' ')
            digits += c;
    if (digits.size() != 8 || !std::all_of(digits.begin(), digits.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }))
        return std::nullopt;
    // Spaces, if any, must split the bytes as actionHex() does.
    if (t.find(' ') != std::string::npos && t.size() != 11)
        return std::nullopt;
    Action a;
    for (int i = 0; i < 4; ++i)
        a[i] = static_cast<std::uint8_t>(std::stoul(digits.substr(2 * i, 2), nullptr, 16));
    return a;
}

// Only the action forms seen written by the vendor app (akko-protocol.md, Units): system (07),
// profile (09) and select-effect (08 09) keys are GUESS and are refused, except as a key's
// factory action ('factory'), which puts back what the board shipped with.
bool capturedAction(const Action &a)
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
    default: return false;
    }
}

Parsed parseKeymap(Command cmd, const std::vector<std::string> &args)
{
    const bool key = cmd.kind == Command::Key;
    if (args.size() < (key ? 3u : 2u))
        return usageError(std::string("the following arguments are required: ") + (key ? "layer, key" : "layer"));
    const auto layer = parseLayer(args[1]);
    if (!layer)
        return usageError("argument layer: invalid choice: '" + args[1] + "' (choose from default, fn, fn1)");
    cmd.layer = *layer;

    if (!key) {
        if (args.size() > 3)
            return usageError("unrecognized arguments: " + args[3]);
        if (args.size() == 3) {
            if (lower(args[2]) != "reset")
                return usageError("argument action: invalid choice: '" + args[2] + "' (choose from reset)");
            // 11 02 (Fn1) was never captured.
            if (cmd.layer == 2)
                return usageError("only the default and fn layers can be reset");
            cmd.value = "reset";
        }
        return {cmd, {}, 0};
    }

    const auto id = parseKeyId(args[2]);
    if (!id)
        return usageError("argument key: no such key ID: '" + args[2] + "' (hex, e.g. 2a; see akko-protocol.md)");
    cmd.key = *id;
    if (args.size() == 3)
        return {cmd, {}, 0};

    // The action may come as one argument or as four bytes.
    std::string text;
    for (std::size_t i = 3; i < args.size(); ++i)
        text += (text.empty() ? "" : " ") + args[i];
    if (lower(text) == "factory") {
        cmd.value = "factory";
        return {cmd, {}, 0};
    }
    const auto action = parseActionText(text);
    if (!action)
        return usageError("argument action: invalid action: '" + text +
                          "' (4 hex bytes like '00 00 00 29', 'factory' or 'unbound')");
    if (!capturedAction(*action))
        return usageError("argument action: " + actionHex(*action) +
                          " is not a form captured from the vendor app, so it is not sent");
    cmd.value = actionHex(*action);
    return {cmd, {}, 0};
}

std::string keyId(std::uint16_t key)
{
    char buf[8];
    std::snprintf(buf, sizeof buf, "%02x", key);
    return buf;
}

std::string keyJson(std::uint16_t key, const Action &action, const Action &factory)
{
    return "\"key\": \"" + keyId(key) + "\", \"action\": \"" + actionHex(action) + "\", \"factory\": \"" +
           actionHex(factory) + "\"";
}

// The v2 has three layers, the v1 two: the parser knows all three names, the board decides.
void checkLayer(Board &kb, int layer)
{
    if (layer >= kb.model().layerCount())
        throw Error(kb.model().name + " has no " + kLayerNames[layer] + " layer");
}

std::string runKey(Board &kb, const Command &cmd)
{
    checkLayer(kb, cmd.layer);
    const int profile = kb.profile() + 1;
    const Action factory = kb.model().factoryAction(cmd.layer, cmd.key);
    // Read first: the answer shows what was there, and an unchanged key is not written.
    Action now = kb.readKey(cmd.layer, cmd.key);
    if (!cmd.value.empty()) {
        const Action want = cmd.value == "factory" ? factory : *parseAction(cmd.value);
        if (actionKind(want) == ActionKind::Macro) {
            const std::size_t count = kb.readMacros().size();
            if (want[3] >= count)
                throw Error("no macro " + std::to_string(want[3] + 1) + " on this profile (it has " +
                            std::to_string(count) + ")");
        }
        if (want != now)
            now = kb.setKey(cmd.layer, cmd.key, want);
    }
    return "{\"connected\": true, \"profile\": " + std::to_string(profile) + ", \"layer\": \"" +
           kLayerNames[cmd.layer] + "\", " + keyJson(cmd.key, now, factory) + "}\n";
}

std::string runKeymap(Board &kb, const Command &cmd)
{
    checkLayer(kb, cmd.layer);
    const int profile = kb.profile() + 1;
    const auto read = cmd.value == "reset" ? kb.resetLayer(cmd.layer) : kb.readLayer(cmd.layer);
    // Printed in layout order (rows top to bottom), not the read order.
    std::string keys;
    for (const auto &k : layout()) {
        const auto it = std::find_if(read.begin(), read.end(), [&](const auto &r) { return r.first == k.id; });
        if (it == read.end())
            throw Error("incomplete keymap read on layer " + std::to_string(cmd.layer));
        keys += (keys.empty() ? "{" : ", {") + keyJson(k.id, it->second, kb.model().factoryAction(cmd.layer, k.id)) + "}";
    }
    return "{\"connected\": true, \"profile\": " + std::to_string(profile) + ", \"layer\": \"" +
           kLayerNames[cmd.layer] + "\", \"keys\": [" + keys + "]}\n";
}

// ---- Base Functions ----------------------------------------------------------

// Every polling rate some supported keyboard has, ascending, for the parse-time check; the
// connected keyboard's own list is checked when the command runs.
std::vector<int> knownPollingRates()
{
    std::vector<int> rates;
    for (const Model &m : models())
        for (int hz : m.pollingRates)
            if (std::find(rates.begin(), rates.end(), hz) == rates.end())
                rates.push_back(hz);
    std::sort(rates.begin(), rates.end());
    return rates;
}

std::string joinRates(const std::vector<int> &rates)
{
    std::string out;
    for (int hz : rates)
        out += (out.empty() ? "" : ", ") + std::to_string(hz);
    return out;
}

struct SettingName {
    const char *name;
    BaseSetting setting;
};
constexpr SettingName kSettings[] = {
    {"win-key-lock", BaseSetting::WinKeyLock},
    {"combo-optimization", BaseSetting::ComboOptimization},
    {"adaptive-calibration", BaseSetting::AdaptiveCalibration},
    {"polling-rate", BaseSetting::PollingRate},
    {"debounce", BaseSetting::Debounce},
    {"wasd-swap", BaseSetting::WasdSwap},
    {"anti-mistouch", BaseSetting::AntiMistouch},
    {"rt-stability", BaseSetting::RtStability},
    {"idle-sleep-bt", BaseSetting::IdleSleepBt},
    {"idle-sleep-24g", BaseSetting::IdleSleep24g},
    {"deep-sleep-bt", BaseSetting::DeepSleepBt},
    {"deep-sleep-24g", BaseSetting::DeepSleep24g},
};

bool isFlag(BaseSetting s)
{
    return s == BaseSetting::WinKeyLock || s == BaseSetting::ComboOptimization || s == BaseSetting::AdaptiveCalibration
           || s == BaseSetting::WasdSwap || s == BaseSetting::AntiMistouch;
}



// "idle-sleep-24g" → "idleSleep24g".
std::string jsonName(const std::string &name)
{
    std::string out;
    for (std::size_t i = 0; i < name.size(); ++i)
        out += name[i] == '-' && i + 1 < name.size() ? char(std::toupper(static_cast<unsigned char>(name[++i]))) : name[i];
    return out;
}

Parsed parseSettings(Command cmd, const std::vector<std::string> &args)
{
    if (args.size() == 1)
        return {cmd, {}, 0};
    if (args.size() == 2)
        return usageError("the following arguments are required: value");
    if (args.size() > 3)
        return usageError("unrecognized arguments: " + args[3]);
    const std::string name = lower(args[1]);
    const auto it = std::find_if(std::begin(kSettings), std::end(kSettings),
                                 [&](const SettingName &s) { return name == s.name; });
    if (it == std::end(kSettings))
        return usageError("argument name: invalid choice: '" + args[1] +
                          "' (choose from win-key-lock, combo-optimization, adaptive-calibration, polling-rate, "
                          "debounce, wasd-swap, anti-mistouch, rt-stability, idle-sleep-bt, idle-sleep-24g, "
                          "deep-sleep-bt, deep-sleep-24g)");
    cmd.value = it->name;
    const std::string value = lower(args[2]);
    if (it->setting == BaseSetting::PollingRate) {
        const auto hz = parseInt(args[2]);
        const auto rates = knownPollingRates();
        if (!hz || std::find(rates.begin(), rates.end(), *hz) == rates.end())
            return usageError("argument value: invalid polling rate: '" + args[2] + "' (choose from " +
                              joinRates(rates) + ")");
        cmd.number = *hz;
    } else if (!isFlag(it->setting)) {
        const auto n = parseInt(args[2]);
        if (!n || *n < 0)
            return usageError("argument value: invalid number: '" + args[2] + "'");
        cmd.number = *n;  // its range is the board's
    } else if (value == "on" || value == "off") {
        cmd.number = value == "on";
    } else {
        return usageError("argument value: invalid choice: '" + args[2] + "' (choose from on, off)");
    }
    return {cmd, {}, 0};
}

std::string runSettings(Board &kb, const Command &cmd)
{
    // Read first: an unchanged setting is not written (a polling-rate write restarts the keyboard).
    BaseFunctions b = kb.baseFunctions();
    bool restarting = false;
    if (!cmd.value.empty()) {
        const auto it = std::find_if(std::begin(kSettings), std::end(kSettings),
                                     [&](const SettingName &s) { return cmd.value == s.name; });
        const BaseSetting s = it->setting;
        const Model &model = kb.model();
        if (!model.has(s))
            throw Error(model.name + " has no " + it->name + " setting");
        if (s == BaseSetting::PollingRate && model.pollingRateCode(cmd.number) < 0) {
            std::vector<int> rates = model.pollingRates;
            std::sort(rates.begin(), rates.end());
            throw Error(model.name + " has no " + std::to_string(cmd.number) + " Hz polling rate (choose from " +
                        joinRates(rates) + ")");
        }
        const int want = s == BaseSetting::PollingRate ? kb.model().pollingRateCode(cmd.number) : cmd.number;
        if (want > model.baseSettingMax(s))
            throw Error(model.name + " takes " + it->name + " 0-" + std::to_string(model.baseSettingMax(s)));
        if (want != baseValue(b, s)) {
            // The read-back of the one setting stands for the others: after a polling-rate change
            // the keyboard re-enumerates and can't be read again in this session.
            setBaseValue(b, s, kb.setBaseSetting(s, want));
            restarting = s == BaseSetting::PollingRate;
        }
    }
    const auto flag = [](bool on) { return on ? "true" : "false"; };
    char buf[224];
    std::snprintf(buf, sizeof buf,
                  "{\"connected\": true, \"winKeyLock\": %s, \"pollingRate\": %d, \"comboOptimization\": %s, "
                  "\"adaptiveCalibration\": %s, \"restarting\": %s}\n",
                  flag(b.winKeyLock), kb.model().pollingRateHz(b.pollingRate), flag(b.comboOptimization),
                  flag(b.adaptiveCalibration), flag(restarting));
    // The settings only some models have (the v1's) go before "restarting", in the model's
    // order; the four above stay for every model, as they always were.
    std::string extra;
    for (const auto &[name, s] : kSettings) {
        if (s == BaseSetting::WinKeyLock || s == BaseSetting::PollingRate || s == BaseSetting::ComboOptimization
            || s == BaseSetting::AdaptiveCalibration || !kb.model().has(s))
            continue;
        const int v = baseValue(b, s);
        extra += ", \"" + jsonName(name) + "\": " + (isFlag(s) ? flag(v != 0) : std::to_string(v));
    }
    std::string out = buf;
    if (!extra.empty())
        out.insert(out.rfind(", \"restarting\""), extra);
    return out;
}

}  // namespace

Parsed parseArgs(const std::vector<std::string> &all)
{
    for (const auto &a : all)
        if (a == "-h" || a == "--help")
            return {std::nullopt, help(), 0};

    // --keyboard X or --keyboard=X, anywhere on the line.
    std::string keyboard;
    std::vector<std::string> args;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i] == "--keyboard") {
            if (i + 1 >= all.size() || all[i + 1].empty())
                return usageError("argument --keyboard: expected one argument");
            keyboard = keyboardName(all[++i]);
        } else if (all[i].rfind("--keyboard=", 0) == 0) {
            const std::string v = all[i].substr(11);
            if (v.empty())
                return usageError("argument --keyboard: expected one argument");
            keyboard = keyboardName(v);
        } else {
            args.push_back(all[i]);
        }
    }

    Parsed parsed = parseCommand(args);
    if (parsed.command)
        parsed.command->keyboard = keyboard;
    return parsed;
}

namespace {

Parsed parseCommand(const std::vector<std::string> &args)
{
    if (args.empty())
        return {Command{}, {}, 0};

    static const std::vector<std::pair<std::string, Command::Kind>> kinds = {
        {"status", Command::Status}, {"profile", Command::Profile}, {"brightness", Command::Brightness},
        {"color", Command::Color},   {"on", Command::On},           {"off", Command::Off},
        {"toggle", Command::Toggle}, {"keymap", Command::Keymap}, {"key", Command::Key},
        {"settings", Command::Settings}, {"boards", Command::Boards},
    };
    const auto it = std::find_if(kinds.begin(), kinds.end(), [&](auto &k) { return k.first == args[0]; });
    if (it == kinds.end())
        return usageError("argument cmd: invalid choice: '" + args[0] + "' (choose from " + kChoices + ")");

    Command cmd;
    cmd.kind = it->second;
    if (cmd.kind == Command::Keymap || cmd.kind == Command::Key)
        return parseKeymap(cmd, args);
    if (cmd.kind == Command::Settings)
        return parseSettings(cmd, args);
    const bool takesValue =
        cmd.kind == Command::Profile || cmd.kind == Command::Brightness || cmd.kind == Command::Color;
    const std::size_t want = takesValue ? 2 : 1;
    if (args.size() < want)
        return usageError(std::string("the following arguments are required: ") +
                          (cmd.kind == Command::Color ? "value" : "n"));
    if (args.size() > want) {
        std::string extra;
        for (std::size_t i = want; i < args.size(); ++i)
            extra += (extra.empty() ? "" : " ") + args[i];
        return usageError("unrecognized arguments: " + extra);
    }
    if (cmd.kind == Command::Color) {
        cmd.value = args[1];
    } else if (takesValue) {
        const auto n = parseInt(args[1]);
        if (!n)
            return usageError("argument n: invalid int value: '" + args[1] + "'");
        cmd.number = *n;
    }
    return {cmd, {}, 0};
}

}  // namespace

std::string keyboardName(const std::string &text)
{
    const std::string l = lower(text);
    for (const Model &m : models())
        if (l == m.id || l == m.id.substr(m.id.rfind('-') + 1))
            return m.id;
    return text;
}

const FoundBoard &pickBoard(std::span<const FoundBoard> boards, const std::string &wanted)
{
    const FoundBoard *b = chooseBoard(boards, wanted);
    if (!b)
        throw Error("keyboard not found (is it plugged in?)");
    if (!wanted.empty() && b->model->id != wanted && b->identity != wanted) {
        const Model *m = findModel(wanted);
        throw Error((m ? m->name : "keyboard '" + wanted + "'") + " not found (is it plugged in?)");
    }
    return *b;
}

std::string boardsJson(std::span<const FoundBoard> boards, const std::string &wanted)
{
    const FoundBoard *chosen = chooseBoard(boards, wanted);
    if (chosen && !wanted.empty() && chosen->model->id != wanted && chosen->identity != wanted)
        chosen = nullptr;
    std::string list;
    for (const FoundBoard &b : boards) {
        list += std::string(list.empty() ? "{" : ", {") + "\"model\": " + jsonString(b.model->id) +
                ", \"name\": " + jsonString(b.model->name) + ", \"identity\": " + jsonString(b.identity) +
                ", \"node\": " + jsonString(b.configNode) + ", \"supported\": " +
                (b.model->open ? "true" : "false") + ", \"selected\": " + (&b == chosen ? "true" : "false") + "}";
    }
    return "{\"boards\": [" + list + "]}\n";
}

std::string defaultStateFile()
{
    return akko::defaultStateFile();
}

std::string logFileFor(const std::string &stateFile)
{
    return (fs::path(stateFile).parent_path() / "magctl.log").string();
}

std::string execute(Board &kb, const Command &cmd, const std::string &stateFile)
{
    switch (cmd.kind) {
    case Command::Status:
        break;
    case Command::Profile: {
        const int count = kb.profileCount();
        if (cmd.number < 1 || cmd.number > count)
            throw Error("profile must be 1.." + std::to_string(count));
        kb.setProfile(cmd.number - 1);
        break;
    }
    case Command::Brightness:
        setBrightness(kb, cmd.number, stateFile);
        break;
    case Command::Color: {
        // Read first, as the Python tool did: a bad colour fails after the read, not before.
        Lighting l = kb.lighting();
        if (lower(cmd.value) == "rainbow") {
            l[Lighting::ColorMode] = 7;
        } else {
            const auto rgb = parseColor(cmd.value);
            l[Lighting::ColorMode] = 0;
            l[Lighting::Red] = rgb[0];
            l[Lighting::Green] = rgb[1];
            l[Lighting::Blue] = rgb[2];
        }
        kb.setLighting(l);
        break;
    }
    case Command::On:
    case Command::Off:
    case Command::Toggle:
        switchLights(kb, cmd.kind == Command::On    ? LightsAction::On
                         : cmd.kind == Command::Off ? LightsAction::Off
                                                    : LightsAction::Toggle,
                     stateFile);
        break;
    case Command::Keymap:
        return runKeymap(kb, cmd);
    case Command::Key:
        return runKey(kb, cmd);
    case Command::Settings:
        return runSettings(kb, cmd);
    case Command::Boards:
        throw Error("'boards' doesn't talk to a keyboard (use boardsJson)");
    }
    return statusJson(kb, stateFile);
}

std::string jsonString(const std::string &utf8)
{
    std::string out = "\"";
    char buf[8];
    const auto escape = [&](unsigned cp) {
        std::snprintf(buf, sizeof buf, "\\u%04x", cp);
        out += buf;
    };
    for (std::size_t i = 0; i < utf8.size();) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if (c < 0x80) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20 || c == 0x7f)
                    escape(c);
                else
                    out += static_cast<char>(c);
            }
            ++i;
            continue;
        }
        // Decode one UTF-8 sequence; anything malformed becomes U+FFFD.
        const int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 0;
        unsigned cp = len == 4 ? c & 0x07 : len == 3 ? c & 0x0F : c & 0x1F;
        bool ok = len > 0 && i + len <= utf8.size();
        for (int k = 1; ok && k < len; ++k) {
            const unsigned char cc = static_cast<unsigned char>(utf8[i + k]);
            ok = (cc & 0xC0) == 0x80;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok || cp > 0x10FFFF) {
            escape(0xFFFD);
            ++i;
            continue;
        }
        if (cp >= 0x10000) {  // surrogate pair, as Python writes it
            cp -= 0x10000;
            escape(0xD800 + (cp >> 10));
            escape(0xDC00 + (cp & 0x3FF));
        } else {
            escape(cp);
        }
        i += len;
    }
    return out + "\"";
}

std::string errorJson(const std::string &message)
{
    return "{\"connected\": false, \"error\": " + jsonString(message) + "}\n";
}

void logCall(const std::string &logFile, const std::vector<std::string> &args, const std::string &result,
             double elapsedMs)
{
    try {
        const fs::path path(logFile);
        fs::create_directories(path.parent_path());
        std::error_code ec;
        if (fs::exists(path, ec) && fs::file_size(path, ec) > 256 * 1024)
            fs::rename(path, path.string() + ".1", ec);

        const auto now = std::chrono::system_clock::now();
        const std::time_t secs = std::chrono::system_clock::to_time_t(now);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
        std::tm tm{};
        localtime_r(&secs, &tm);
        char stamp[16];
        std::strftime(stamp, sizeof stamp, "%H:%M:%S", &tm);

        std::string argv;
        for (const auto &a : args.empty() ? std::vector<std::string>{"status"} : args)
            argv += (argv.empty() ? "" : " ") + a;

        char line[64];
        std::snprintf(line, sizeof line, "%s.%03lld pid=%d ppid=%d ", stamp, static_cast<long long>(ms),
                      static_cast<int>(getpid()), static_cast<int>(getppid()));
        char tail[32];
        std::snprintf(tail, sizeof tail, " (%.0f ms)\n", elapsedMs);

        std::ofstream out(path, std::ios::app);
        out << line << argv << " -> " << result << tail;
    } catch (...) {
        // Logging is best effort, as in the Python tool.
    }
}

}  // namespace akko::cli
