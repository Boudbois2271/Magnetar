// SPDX-License-Identifier: GPL-3.0-or-later
#include "models.h"

#include "bytech_board.h"
#include "rongyuan_board.h"
#include "frame.h"

#include <algorithm>

namespace akko {

namespace {

std::vector<EffectInfo> effects(std::initializer_list<const char *> names, int first = 0)
{
    std::vector<EffectInfo> out;
    int id = first;
    for (const char *n : names)
        out.push_back({id++, n});
    return out;
}

// TAC75 HE v2: everything here is KNOWN or SEEN, see akko-protocol.md.
Model tac75heV2()
{
    Model m;
    m.id = std::string(kModelTac75heV2);
    m.name = "Akko TAC75 HE v2";
    m.vendorId = 0x38EE;
    m.productId = 0x0016;
    m.configDescriptor = std::string("\x06\x60\xff", 3);  // Usage Page (Vendor 0xFF60)
    m.configInterface = 2;
    m.transport = TransportKind::Reports;
    m.configReportId = kReportId;
    m.reportLength = kFrameLen;
    // Usage Page (Consumer), Usage (Consumer Control), Collection (Application)
    m.consumerDescriptor = std::string("\x05\x0c\x09\x01\xa1\x01", 6);
    m.consumerReportId = 0x04;
    m.keyCount = kKeyCount;
    m.layerNames = {"Default", "Fn", "Fn1"};
    m.maxProfiles = 8;
    m.profileCountFallback = 3;
    m.maxProfileName = kMaxProfileName;
    m.maxBrightness = kMaxBrightness;
    m.maxSpeed = kMaxSpeed;
    m.effects = effects({"Off", "Steady", "Breathing", "Dream rainbow", "Instant trigger", "Walking in the rain",
                         "Rainbow wheel", "Ripple", "Starry night", "Snow trail", "Endless flow", "Flowing water",
                         "Shadow follow", "Sine wave", "Left-right scan", "Spinning windmill", "Colorful waterfall",
                         "Blossom prosperity", "Spinning storm", "Custom (per-key colors)"});
    m.customEffect = kEffectCustom;
    for (int code = 0; akko::pollingRateHz(code); ++code)
        m.pollingRates.push_back(akko::pollingRateHz(code));
    m.baseSettings = {BaseSetting::WinKeyLock, BaseSetting::PollingRate, BaseSetting::ComboOptimization,
                      BaseSetting::AdaptiveCalibration};
    m.actionKinds = {ActionKind::Key,    ActionKind::Mouse,    ActionKind::Consumer, ActionKind::Macro,
                     ActionKind::System, ActionKind::Lighting, ActionKind::Layer};
    m.advancedTypes = {AdvancedType::Toggle, AdvancedType::ModTap,     AdvancedType::Dks,
                       AdvancedType::Socd,   AdvancedType::MultiPoint, AdvancedType::Release};
    m.travel = m.perKeyColors = m.mural = m.calibration = m.layerReset = m.macros = true;
    m.open = [](Transport &t) -> std::unique_ptr<Board> { return std::make_unique<ByTechBoard>(t); };
    return m;
}

// TAC75 HE v1: PROVISIONAL until checked on our board. Identification is DECODED from our
// board's sysfs (akko-protocol-3151.md); the rest is DOCUMENTED from monsgeek-akko-linux's
// docs/PROTOCOL.md and code (RY5088 family) and what RongYuanBoard maps (rongyuan_board.h).
Model tac75heV1()
{
    Model m;
    m.id = std::string(kModelTac75heV1);
    m.name = "Akko TAC75 HE v1";
    m.vendorId = 0x3151;
    m.productId = 0x502D;  // never 502a: the bootloader
    // Usage Page (Vendor 0xFFFF), Usage (0x02): one 64-byte feature report, no report ID.
    m.configDescriptor = std::string("\x06\xff\xff\x09\x02", 5);
    m.configDescriptorAtStart = true;
    m.configInterface = 2;
    m.transport = TransportKind::Feature;
    m.configReportId = 0;
    m.reportLength = 64;
    m.consumerDescriptor = std::string("\x05\x0c\x09\x01\xa1\x01", 6);  // then 85 03 on our board
    m.consumerReportId = 0x03;
    m.keyCount = kKeyCount;            // same case and switches as v2; key IDs translated by the backend
    m.layerNames = {"Default", "Fn"};  // keymatrix layer 0 and the Windows Fn table
    m.maxProfiles = ry::kProfileCount;
    m.profileCountFallback = ry::kProfileCount;
    m.maxProfileName = 0;  // no profile names documented
    m.maxBrightness = ry::kMaxBrightness;
    m.maxSpeed = ry::kMaxSpeed;
    // LED modes 0-25. 20 and 22 render bands the host streams (visualiserBands), 21 a colour it
    // streams; they show nothing on their own.
    m.effects = effects({"Off", "Constant", "Breathing", "Neon", "Wave", "Ripple", "Raindrop", "Snake", "Reactive",
                         "Converge", "Sine wave", "Kaleidoscope", "Line wave", "User picture", "Laser",
                         "Circle wave", "Rainbow", "Rain down", "Meteor", "Reactive off", "Music patterns",
                         "Screen sync", "Music bars", "Train", "Fireworks", "Per-key animation"});
    m.customEffect = ry::kModeUserPicture;
    m.pollingRates.assign(ry::pollingRates().begin(), ry::pollingRates().end());
    // Debounce, sleep and the 09 options: DOCUMENTED (monsgeek-akko-linux), never sent yet.
    m.baseSettings = {BaseSetting::PollingRate, BaseSetting::Debounce,     BaseSetting::WasdSwap,
                      BaseSetting::AntiMistouch, BaseSetting::RtStability, BaseSetting::IdleSleepBt,
                      BaseSetting::IdleSleep24g, BaseSetting::DeepSleepBt, BaseSetting::DeepSleep24g};
    m.maxDebounce = ry::kMaxDebounceMs;
    m.maxRtStability = ry::kMaxRtStability;
    m.rtStabilityStepMs = ry::kRtStabilityStepMs;
    // Lighting: brightness, speed and direction ± and colour cycle only; Layer: Fn only (no Fn1).
    m.actionKinds = {ActionKind::Key,   ActionKind::Mouse,    ActionKind::Consumer,
                     ActionKind::Macro, ActionKind::Lighting, ActionKind::Layer};
    // Mod-Tap and Toggle exist (key modes 3-5), but where their actions live isn't documented.
    m.advancedTypes = {AdvancedType::Dks, AdvancedType::Socd};
    m.travel = true;
    // `fb` is no top dead zone on ours: its values drift on their own (akko-protocol-3151.md).
    m.topDeadZone = false;
    m.perKeyColors = true;
    m.mural = false;
    m.visualiserBands = int(ry::kMusicBands);
    m.calibration = true;
    m.layerReset = true;  // writes back the tables read on our board
    m.macros = true;
    m.macrosShared = true;  // 0b/8b carry no profile
    m.macroNamesOptional = true;  // in the names file (RongYuanBoard::setMacroNamesFile)
    m.provisional = true;
    m.open = [](Transport &t) -> std::unique_ptr<Board> { return std::make_unique<RongYuanBoard>(t); };
    m.factory = &RongYuanBoard::factoryAction;
    return m;
}

const std::vector<Model> &registry()
{
    static const std::vector<Model> all{tac75heV2(), tac75heV1()};
    return all;
}

}  // namespace

const EffectInfo *Model::effect(int id) const
{
    const auto it = std::find_if(effects.begin(), effects.end(), [&](const EffectInfo &e) { return e.id == id; });
    return it == effects.end() ? nullptr : &*it;
}

int Model::pollingRateHz(int code) const
{
    return (code >= 0 && code < int(pollingRates.size())) ? pollingRates[std::size_t(code)] : 0;
}

int Model::pollingRateCode(int hz) const
{
    const auto it = std::find(pollingRates.begin(), pollingRates.end(), hz);
    return it == pollingRates.end() ? -1 : int(it - pollingRates.begin());
}

bool Model::has(BaseSetting s) const
{
    return std::find(baseSettings.begin(), baseSettings.end(), s) != baseSettings.end();
}

int Model::baseSettingMax(BaseSetting s) const
{
    switch (s) {
    case BaseSetting::PollingRate: return std::max(0, int(pollingRates.size()) - 1);
    case BaseSetting::Debounce: return maxDebounce;
    case BaseSetting::RtStability: return maxRtStability;
    case BaseSetting::IdleSleepBt:
    case BaseSetting::IdleSleep24g:
    case BaseSetting::DeepSleepBt:
    case BaseSetting::DeepSleep24g: return 0xFFFF;
    default: return 1;
    }
}

bool Model::has(ActionKind k) const
{
    return std::find(actionKinds.begin(), actionKinds.end(), k) != actionKinds.end();
}

Action Model::factoryAction(int layer, std::uint16_t key) const
{
    return factory ? factory(layer, key) : akko::factoryAction(layer, key);
}

bool Model::has(AdvancedType t) const
{
    return std::find(advancedTypes.begin(), advancedTypes.end(), t) != advancedTypes.end();
}

std::span<const Model> models()
{
    return registry();
}

const Model *findModel(std::string_view id)
{
    for (const Model &m : registry())
        if (m.id == id)
            return &m;
    return nullptr;
}

const Model *findModel(std::uint16_t vendorId, std::uint16_t productId)
{
    for (const Model &m : registry())
        if (m.vendorId == vendorId && m.productId == productId)
            return &m;
    return nullptr;
}

std::unique_ptr<Board> openBoard(const Model &model, Transport &transport)
{
    if (!model.open)
        throw Error(model.name + " is not supported yet");
    return model.open(transport);
}

}  // namespace akko
