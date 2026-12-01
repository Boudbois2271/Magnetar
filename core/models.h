// SPDX-License-Identifier: GPL-3.0-or-later
// The keyboards Magnetar knows, one Model per board revision: how to find it, how its
// configuration node talks, and what it can do, so the app shows only that. Adding a keyboard
// is one entry in models.cpp plus one Board class (board.h) that speaks its protocol.
#pragma once

#include "advanced.h"
#include "board.h"
#include "keymap.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akko {

class Transport;

constexpr std::string_view kModelTac75heV2 = "tac75he-v2";  // BY Tech, 38ee:0016
constexpr std::string_view kModelTac75heV1 = "tac75he-v1";  // RongYuan, 3151:502d

// How the configuration node carries requests and answers.
enum class TransportKind {
    Reports,  // an output report out, an input report back (write/read on hidraw)
    Feature,  // a feature report each way (HIDIOCSFEATURE / HIDIOCGFEATURE, Transport::setFeature)
};

struct EffectInfo {
    int id = 0;        // what Lighting::Effect holds for it
    std::string name;  // English; the app translates it
};

struct Model {
    std::string id;    // stable, used by settings and the CLI: "tac75he-v2"
    std::string name;  // shown to the user: "Akko TAC75 HE v2"
    std::uint16_t vendorId = 0, productId = 0;

    // The configuration node: the hidraw node of this board whose report descriptor contains
    // configDescriptor (or starts with it, when configDescriptorAtStart).
    std::string configDescriptor;
    bool configDescriptorAtStart = false;
    int configInterface = -1;  // its USB interface, for reference
    TransportKind transport = TransportKind::Reports;
    std::uint8_t configReportId = 0;  // 0: the node has no report IDs
    std::size_t reportLength = 64;    // bytes after the report ID
    // The Consumer Control node (media keys, Magnetar's effect keys, keymap.h): where its
    // collection starts in the descriptor, and its report ID (consumerUsage(), device.h).
    std::string consumerDescriptor;
    std::uint8_t consumerReportId = 0;

    int keyCount = 0;
    std::vector<std::string> layerNames;  // English, index = layer in the Board API
    int maxProfiles = 1;                  // the most profileCount() can return
    int profileCountFallback = 1;         // when the board doesn't say
    std::size_t maxProfileName = 0;       // characters; 0 = no profile names
    int maxBrightness = 0;
    int maxSpeed = 0;
    std::vector<EffectInfo> effects;  // the board's own effects, in the order the app lists them
    int customEffect = -1;            // the effect that shows per-key colours, -1 = none
    std::vector<int> pollingRates;    // Hz, index = BaseFunctions::pollingRate code
    std::vector<BaseSetting> baseSettings;
    int maxDebounce = 0;        // ms (BaseSetting::Debounce)
    int maxRtStability = 0;     // BaseSetting::RtStability levels above off
    int rtStabilityStepMs = 0;  // what one level adds
    std::vector<ActionKind> actionKinds;      // what a key can be set to
    std::vector<AdvancedType> advancedTypes;  // empty = no advanced keys
    bool travel = false;                      // per-key actuation, rapid trigger, dead zones
    bool topDeadZone = true;                  // travel: without it, the dead zones are the bottom one only
    bool perKeyColors = false;
    bool mural = false;        // live per-key colours streamed by the app (Board::streamMural)
    int visualiserBands = 0;   // on-board music visualiser fed by the app: bands per frame, 0 = none
    bool calibration = false;
    bool layerReset = false;
    bool macros = false;
    bool macrosShared = false;  // one set of macros for every profile (v1), not one per profile
    bool macroNamesOptional = false;  // names kept by the app, not the board (v1): a macro may have none
    // Filled from third-party docs, not checked on the board yet (akko-protocol-3151.md).
    bool provisional = false;

    // The backend: a Board talking to this model over `transport`. nullptr = not supported yet.
    std::unique_ptr<Board> (*open)(Transport &transport) = nullptr;
    // The action each key has out of the box, no I/O. nullptr = akko::factoryAction (keymap.h).
    Action (*factory)(int layer, std::uint16_t key) = nullptr;

    int layerCount() const { return int(layerNames.size()); }
    bool profileNames() const { return maxProfileName > 0; }
    const EffectInfo *effect(int id) const;    // nullptr if the board has no such effect
    int pollingRateHz(int code) const;         // 0 for an unknown code
    int pollingRateCode(int hz) const;         // -1 for a rate the board doesn't have
    bool has(BaseSetting s) const;
    int baseSettingMax(BaseSetting s) const;  // the largest value setBaseSetting takes (min 0)
    bool has(ActionKind k) const;
    bool has(AdvancedType t) const;
    Action factoryAction(int layer, std::uint16_t key) const;  // factory, or akko::factoryAction
};

// Every keyboard Magnetar knows, in the order automatic selection prefers them.
std::span<const Model> models();
const Model *findModel(std::string_view id);
const Model *findModel(std::uint16_t vendorId, std::uint16_t productId);

// A Board for this model over `transport`. Throws Error("<name> is not supported yet") for a
// model without a backend.
std::unique_ptr<Board> openBoard(const Model &model, Transport &transport);

}  // namespace akko
