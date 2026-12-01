// SPDX-License-Identifier: GPL-3.0-or-later
#include "keyboard.h"

#include "frame.h"
#include "macro.h"
#include "models.h"

#include <algorithm>
#include <string>

namespace akko {

namespace {

// A profile as compared: advanced keys by key, macros as the board stores them.
ProfileData comparable(ProfileData p)
{
    std::sort(p.advanced.begin(), p.advanced.end(),
              [](const AdvancedKey &a, const AdvancedKey &b) { return a.key < b.key; });
    for (auto &m : p.macros)
        m = normalizedMacro(m);
    return p;
}

}  // namespace

bool sameKeyboard(const KeyboardData &a, const KeyboardData &b, const Model &model)
{
    if (a.profiles.size() != b.profiles.size())
        return false;
    for (std::size_t p = 0; p < a.profiles.size(); ++p)
        if (comparable(a.profiles[p]) != comparable(b.profiles[p]))
            return false;
    if (model.has(BaseSetting::PollingRate) && a.base.pollingRate != b.base.pollingRate)
        return false;
    if (model.has(BaseSetting::ComboOptimization) && a.base.comboOptimization != b.base.comboOptimization)
        return false;
    if (model.has(BaseSetting::AdaptiveCalibration) && a.base.adaptiveCalibration != b.base.adaptiveCalibration)
        return false;
    return true;
}

KeyboardData withLightingOf(KeyboardData want, const KeyboardData &from)
{
    for (std::size_t p = 0; p < want.profiles.size() && p < from.profiles.size(); ++p) {
        want.profiles[p].lighting = from.profiles[p].lighting;
        want.profiles[p].colors = from.profiles[p].colors;
    }
    return want;
}

bool sameKeyboardExceptLighting(const KeyboardData &a, const KeyboardData &b, const Model &model)
{
    return sameKeyboard(withLightingOf(a, b), b, model);
}

KeyboardData readKeyboard(Board &kb)
{
    KeyboardData d;
    d.active = kb.profile();
    d.base = kb.baseFunctions();
    const int count = kb.profileCount();
    d.profiles.resize(std::size_t(std::max(count, d.active + 1)));
    // The active one first: one switch fewer.
    d.profiles[std::size_t(d.active)] = readProfile(kb, d.active);
    int current = d.active;
    for (int p = 0; p < count; ++p) {
        if (p == d.active)
            continue;
        kb.setProfile(p);
        current = p;
        d.profiles[std::size_t(p)] = readProfile(kb, p);
    }
    if (current != d.active)
        kb.setProfile(d.active);
    d.base.winKeyLock = false;  // per profile: in the profiles
    return d;
}

std::size_t KeyboardPlan::size() const
{
    std::size_t n = settings.size();
    for (const auto &p : profiles)
        n += p.size();
    return n;
}

KeyboardPlan planKeyboard(const KeyboardData &want, const KeyboardData &now, const Model &model)
{
    if (want.profiles.size() != now.profiles.size())
        throw Error(std::to_string(want.profiles.size()) + " profiles for a keyboard with "
                    + std::to_string(now.profiles.size()));
    KeyboardPlan plan;
    for (std::size_t p = 0; p < want.profiles.size(); ++p) {
        try {
            plan.profiles.push_back(planRestore(want.profiles[p], now.profiles[p], model));
        } catch (const Error &e) {
            throw Error("profile " + std::to_string(p + 1) + ": " + e.what());
        }
    }
    if (model.has(BaseSetting::ComboOptimization) && want.base.comboOptimization != now.base.comboOptimization)
        plan.settings.push_back({BaseSetting::ComboOptimization, want.base.comboOptimization});
    if (model.has(BaseSetting::AdaptiveCalibration) && want.base.adaptiveCalibration != now.base.adaptiveCalibration)
        plan.settings.push_back({BaseSetting::AdaptiveCalibration, want.base.adaptiveCalibration});
    if (model.has(BaseSetting::PollingRate) && want.base.pollingRate != now.base.pollingRate) {
        if (model.pollingRateHz(want.base.pollingRate) == 0)
            throw Error("no such polling rate code: " + std::to_string(want.base.pollingRate));
        plan.settings.push_back({BaseSetting::PollingRate, want.base.pollingRate});
    }
    return plan;
}

bool applyKeyboard(Board &kb, const KeyboardData &want, const KeyboardPlan &plan, int active)
{
    int current = kb.profile();
    for (std::size_t p = 0; p < plan.profiles.size(); ++p) {
        if (plan.profiles[p].empty())
            continue;
        if (int(p) != current) {
            kb.setProfile(int(p));
            current = int(p);
        }
        applyRestore(kb, int(p), want.profiles[p], plan.profiles[p]);
    }
    if (current != active)
        kb.setProfile(active);
    bool restarting = false;
    for (const auto &[setting, value] : plan.settings) {
        kb.setBaseSetting(setting, value);
        restarting = restarting || setting == BaseSetting::PollingRate;
    }
    return restarting;
}

}  // namespace akko
