// SPDX-License-Identifier: GPL-3.0-or-later
#include "device_worker.h"

#include "device.h"

#include <algorithm>
#include <exception>
#include <string_view>

namespace {

class HidrawSession : public Session {
public:
    explicit HidrawSession(const std::string &wanted) : connection_(wanted) {}
    akko::Board &board() override { return connection_.board(); }
    std::string path() const override { return connection_.path(); }
    akko::FoundBoard found() const override { return connection_.found(); }

private:
    akko::Connection connection_;
};

// akko::chooseBoard falls back to Automatic (the v2 first) when the wanted one isn't there: a
// session on another board than the one picked is refused, as if no keyboard were plugged in.
SessionFactory onlyWanted(SessionFactory open)
{
    return [open = std::move(open)](const std::string &wanted) {
        auto session = open(wanted);
        if (!wanted.empty() && session->board().model().id != wanted && session->found().identity != wanted)
            throw akko::Error("keyboard not found (is it plugged in?)");
        return session;
    };
}

}  // namespace

SessionFactory hidrawSessions()
{
    return [](const std::string &wanted) { return std::make_unique<HidrawSession>(wanted); };
}

DeviceWorker::DeviceWorker(SessionFactory sessions, std::function<void(const Snapshot &)> onState,
                           std::function<void(const std::string &)> onError)
    : sessions_(onlyWanted(std::move(sessions))), onState_(std::move(onState)), onError_(std::move(onError)),
      thread_([this] { loop(); })
{
}

DeviceWorker::~DeviceWorker()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        queue_.clear();
    }
    wake_.notify_all();
    thread_.join();
}

void DeviceWorker::post(const std::string &key, Action action, bool readOnly)
{
    {
        std::lock_guard lock(mutex_);
        auto waiting = key.empty() ? queue_.end()
                                   : std::find_if(queue_.begin(), queue_.end(),
                                                  [&](const Item &i) { return i.key == key; });
        if (waiting != queue_.end()) {
            waiting->action = std::move(action);
            waiting->readOnly = readOnly;
        } else
            queue_.push_back({key, std::move(action), readOnly});
    }
    wake_.notify_one();
}

void DeviceWorker::invalidateKeymap()
{
    std::lock_guard lock(mutex_);
    keymapStale_ = true;
}

void DeviceWorker::setWanted(std::string wanted)
{
    {
        std::lock_guard lock(mutex_);
        if (wanted == wanted_)
            return;
        wanted_ = std::move(wanted);
        keymapStale_ = true;
        ++muralGeneration_;  // a slice on the other board ends now
    }
    wake_.notify_one();
}

void DeviceWorker::setOffline(SessionFactory offline)
{
    std::lock_guard lock(mutex_);
    offline_ = std::move(offline);
}

void DeviceWorker::setStateDir(std::string dir)
{
    std::lock_guard lock(mutex_);
    stateDir_ = std::move(dir);
    macrosStale_ = true;
}

std::unique_ptr<Session> DeviceWorker::open(const std::string &wanted)
{
    try {
        auto session = sessions_(wanted);
        std::string dir;
        {
            std::lock_guard lock(mutex_);
            dir = stateDir_;
        }
        if (!dir.empty())
            session->board().setMacroNamesFile(dir + "/" + session->board().model().id + "-macro-names.txt");
        return session;
    } catch (const akko::Error &e) {
        SessionFactory offline;
        {
            std::lock_guard lock(mutex_);
            offline = offline_;
        }
        if (wanted.empty() || !offline || std::string_view(e.what()).substr(0, 18) != "keyboard not found")
            throw;
        if (auto copy = offline(wanted))
            return copy;
        throw;
    }
}

void DeviceWorker::setMural(MuralSource source, BandSource bands)
{
    {
        std::lock_guard lock(mutex_);
        mural_ = std::move(source);
        bands_ = std::move(bands);
        ++muralGeneration_;
    }
    wake_.notify_one();
}

bool DeviceWorker::streamSlice(const MuralSource &source, const BandSource &bands, unsigned generation)
{
    try {
        std::string wanted;
        {
            std::lock_guard lock(mutex_);
            wanted = wanted_;
        }
        const auto session = sessions_(wanted);
        akko::Board &kb = session->board();
        const auto end = std::chrono::steady_clock::now() + kMuralSlice;
        bool first = true;  // a new session starts from the current colours, not from dark
        const auto keepGoing = [&] {
            std::lock_guard lock(mutex_);
            return !stopping_ && queue_.empty() && muralGeneration_ == generation
                && std::chrono::steady_clock::now() < end;
        };
        if (kb.model().mural && source)
            kb.streamMural(keepGoing, [&](std::vector<akko::KeyColor> &colors) {
                return source(colors) || std::exchange(first, false);
            });
        else if (kb.model().visualiserBands > 0 && bands) {
            heldWanted_ = wanted;
            kb.streamBands(keepGoing, [&](std::array<std::uint8_t, 16> &levels) {
                return bands(levels) || std::exchange(first, false);
            }, &bandsHold_);
            bool goesOn;
            {
                std::lock_guard lock(mutex_);
                goesOn = bandsGoOn();
            }
            if (!goesOn)
                kb.endBands(bandsHold_);  // stopped or interrupted: lighting back in this session
        } else
            return false;  // nothing this board can show
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

void DeviceWorker::endHeldBands()
{
    try {
        const auto session = sessions_(heldWanted_);
        session->board().endBands(bandsHold_);
    } catch (const std::exception &) {
    }
    bandsHold_ = {};
}

void DeviceWorker::loop()
{
    for (;;) {
        std::deque<Item> batch;
        bool keymapStale = false, macrosStale = false;
        std::string wanted;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty() || mural_ || bands_ || bandsHold_.held; });
            if (bandsHold_.held && !bandsGoOn()) {
                // The band stream left on stops before anything else uses the board.
                lock.unlock();
                endHeldBands();
                continue;
            }
            if (stopping_)
                return;
            if (queue_.empty()) {
                // Nothing to do but the Mural: one slice, then a gap long enough for anyone
                // waiting on the lock to get it. Actions and changes cut both short.
                const auto source = mural_;
                const auto bands = bands_;
                const unsigned generation = muralGeneration_;
                lock.unlock();
                const bool ok = streamSlice(source, bands, generation);
                lock.lock();
                wake_.wait_for(lock, ok ? kMuralGap : kMuralRetry, [&] {
                    return stopping_ || !queue_.empty() || muralGeneration_ != generation;
                });
                continue;
            }
            batch.swap(queue_);
            keymapStale = std::exchange(keymapStale_, false);
            macrosStale = std::exchange(macrosStale_, false);
            wanted = wanted_;
        }
        Snapshot &s = state_;
        try {
            const auto session = open(wanted);
            akko::Board &kb = session->board();
            akko::FoundBoard found = session->found();
            found.model = &kb.model();
            if (s.model && (found.model != s.model || found.identity != s.found.identity))
                s = Snapshot{};  // another keyboard: nothing read from the last one applies
            s.found = found;
            s.offline = session->offline();
            if (keymapStale)
                s.keymapProfile = s.travelProfile = s.advancedProfile = s.colorsProfile = s.macrosProfile = -1;
            if (macrosStale)
                s.macrosProfile = -1;
            s.restarting = false;
            for (auto &item : batch) {
                item.action(kb, s);
                if (s.restarting)
                    break;
            }
            if (s.restarting) {
                // The board is about to drop off USB: don't touch it again in this session.
                s.keymapProfile = s.travelProfile = s.advancedProfile = s.colorsProfile = s.macrosProfile = -1;
                onState_(s);
                continue;
            }
            // A band stream held on through a read-only batch: the board shows the music
            // effect, not the lighting it goes back to, so the one read before stays.
            if (!bandsHold_.held || heldWanted_ != wanted)
                s.lighting = kb.lighting();
            s.base = kb.baseFunctions();
            s.profile = kb.profile();
            s.profileCount = kb.profileCount();
            s.firmware = kb.firmwareVersion();
            s.model = &kb.model();
            s.path = session->path();
            // What the model lacks isn't read: it stays empty, "read" so the pages don't wait.
            const akko::Model &m = kb.model();
            if (s.keymapProfile < 0 || s.profileNames.size() != std::size_t(s.profileCount)) {
                s.profileNames.clear();
                for (int p = 0; p < s.profileCount; ++p)
                    s.profileNames.push_back(m.profileNames() ? kb.profileName(p) : std::nullopt);
            }
            if (s.keymapProfile != s.profile) {
                for (int layer = 0; layer < akko::kLayerCount; ++layer)
                    s.keymap[layer] = layer < m.layerCount() ? kb.readLayer(layer) : LayerMap{};
                s.keymapProfile = s.profile;
            }
            if (s.travelProfile != s.profile) {
                s.travel = m.travel ? kb.readTravel() : std::vector<akko::KeyTravel>{};
                s.travelProfile = s.profile;
            }
            if (s.advancedProfile != s.profile) {
                s.advanced = m.advancedTypes.empty() ? std::vector<akko::AdvancedKey>{} : kb.readAdvancedKeys();
                s.advancedProfile = s.profile;
            }
            if (s.colorsProfile != s.profile) {
                s.colors = m.perKeyColors ? kb.readColors() : std::vector<akko::KeyColor>{};
                s.colorsProfile = s.profile;
            }
            if (s.macrosProfile != s.profile) {
                s.macros = m.macros ? kb.readMacros() : std::vector<akko::Macro>{};
                s.macrosProfile = s.profile;
            }
            if (!s.travelUndo.empty() && s.travelUndo.back().profile != s.profile)
                s.travelUndo.clear();
            if (!s.travelRedo.empty() && s.travelRedo.back().profile != s.profile)
                s.travelRedo.clear();
            if (!s.advancedUndo.empty() && s.advancedUndo.back().profile != s.profile)
                s.advancedUndo.clear();
            if (!s.advancedRedo.empty() && s.advancedRedo.back().profile != s.profile)
                s.advancedRedo.clear();
            if (!s.colorUndo.empty() && s.colorUndo.back().profile != s.profile)
                s.colorUndo.clear();
            if (!s.colorRedo.empty() && s.colorRedo.back().profile != s.profile)
                s.colorRedo.clear();
            onState_(s);
            s.colorsWritten.clear();  // the backend has them now
            s.otherProfileKeys.clear();
        } catch (const std::exception &e) {
            // A failed batch is dropped: the user sees the error and the real state on retry,
            // keymap and travel included.
            s.keymapProfile = s.travelProfile = s.advancedProfile = s.colorsProfile = s.macrosProfile = -1;
            onError_(e.what());
        }
    }
}
