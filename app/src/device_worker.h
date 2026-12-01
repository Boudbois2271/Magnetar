// SPDX-License-Identifier: GPL-3.0-or-later
// Runs keyboard work off the UI thread. Each batch of queued actions opens one session (the
// shared lock plus the device), runs the actions in order, reads the keyboard's state back and
// closes the session again. So the lock is only held for a moment, and the bar widget and
// magctl keep working while the app is open.
// With a Mural source set, the worker streams it (08 04) whenever nothing is queued, in slices of
// about a second, letting go of the lock between slices and as soon as an action is queued. A
// board without Mural frames but with an on-board music visualiser (Model::visualiserBands) gets
// the band source instead (Board::streamBands), with its music effect kept on between slices
// (BandsHold) and put back only when the stream stops: the gap shows no effect of the board's own.
// Which keyboard a session opens: the one setWanted() names (a model id; while it isn't plugged in,
// sessions fail with "keyboard not found", or open the app's own copy of it: setOffline()), or the
// first plugged in.
#pragma once

#include "board.h"
#include "device.h"
#include "models.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// An open connection to the keyboard. The real one is akko::Connection; tests pass a fake.
class Session {
public:
    virtual ~Session() = default;
    virtual akko::Board &board() = 0;
    virtual std::string path() const = 0;
    // The keyboard this session talks to: its nodes and where it is plugged. Fakes default to
    // their path, with no consumer node; the worker fills in the model from board().
    virtual akko::FoundBoard found() const { return {nullptr, path(), {}, path()}; }
    // The app's own copy of a keyboard that isn't plugged in (an akko::MemoryBoard), not the board.
    virtual bool offline() const { return false; }
};

// Opens a session on the keyboard `wanted` names (a model id, akko::chooseBoard), or on the
// first one plugged in when it is empty.
using SessionFactory = std::function<std::unique_ptr<Session>(const std::string &wanted)>;

// The real thing: takes the lock, then finds and opens the keyboard, or throws akko::Error.
SessionFactory hidrawSessions();

using LayerMap = std::vector<std::pair<std::uint16_t, akko::Action>>;

// What the app shows, read from the keyboard after every batch. The keymap (30 frames), the
// travel (32 frames), the advanced keys (1 + one per key), the per-key colours (8 frames) and
// the macros are only read again when the profile changed, after an error, or when asked;
// writes update them from their read-back.
struct Snapshot {
    bool offline = false;  // read from the app's own copy (Session::offline), not the board
    int profile = 0;  // 0-based
    int profileCount = 0;
    // Each profile's name, nullopt = stock. Read when everything is read again (and when the
    // count changes); a rename stores its read-back here.
    std::vector<std::optional<std::string>> profileNames;
    akko::Lighting lighting;
    akko::BaseFunctions base;  // Base Functions settings, read with every batch
    std::uint16_t firmware = 0;
    const akko::Model *model = nullptr;  // the board read last
    akko::FoundBoard found;              // and its nodes (found.model = model)
    // Set by an action after which the keyboard restarts (a polling-rate change): the rest of
    // the batch is dropped, nothing more is read and everything is read again next batch.
    bool restarting = false;
    std::string path;
    int keymapProfile = -1;  // profile the keymap below was read from, -1 = not read
    std::array<LayerMap, akko::kLayerCount> keymap;
    int travelProfile = -1;               // same, for the travel below
    std::vector<akko::KeyTravel> travel;  // all 83 keys, in keyReadOrder()

    // What each recent travel change replaced, oldest first, so they can be undone in turn: the
    // part it changed and those keys' values before. Kept in memory only, at most
    // kTravelUndoDepth entries (the oldest goes first).
    struct TravelUndo {
        int profile;
        akko::TravelPart part;
        std::vector<akko::KeyTravel> before;
    };
    static constexpr std::size_t kTravelUndoDepth = 20;
    std::vector<TravelUndo> travelUndo;
    // What each undo replaced, in the same form, so it can be redone; emptied by a new change.
    // Same depth, same lifetime.
    std::vector<TravelUndo> travelRedo;

    int advancedProfile = -1;                // same, for the advanced keys below
    std::vector<akko::AdvancedKey> advanced;  // in the board's list order

    // What each recent advanced-key save or removal replaced, oldest first, so they can be
    // undone in turn: every key it touched, and the records that covered any of them before.
    // Kept in memory only, at most kAdvancedUndoDepth entries (the oldest goes first).
    struct AdvancedUndo {
        int profile;
        std::vector<std::uint16_t> keys;
        std::vector<akko::AdvancedKey> before;
    };
    static constexpr std::size_t kAdvancedUndoDepth = 20;
    std::vector<AdvancedUndo> advancedUndo;
    // What each undo replaced, in the same form, so it can be redone; emptied by a new save or
    // removal. Same depth, same lifetime.
    std::vector<AdvancedUndo> advancedRedo;

    int colorsProfile = -1;              // same, for the per-key colours below
    std::vector<akko::KeyColor> colors;  // Custom effect colours, all 83 keys in keyReadOrder()

    // What each recent colour change replaced, oldest first, so they can be undone in turn: the
    // keys it wrote, with the colours they had before. Same depth and lifetime as AdvancedUndo.
    struct ColorUndo {
        int profile;
        std::vector<akko::KeyColor> before;  // in keyReadOrder()
    };
    static constexpr std::size_t kColorUndoDepth = 20;
    std::vector<ColorUndo> colorUndo;
    std::vector<ColorUndo> colorRedo;  // what each undo replaced; emptied by a new change
    // The read-back of every colour write since the last state the worker sent, with the profile
    // it was written to: the app's saved copy takes these in (Backend::applyState).
    std::vector<std::pair<int, akko::KeyColor>> colorsWritten;
    // Keys a macro deletion rebound on profiles other than the active one (macros shared by every
    // profile, Model::macrosShared): the backend puts them in the last known state. Cleared like
    // colorsWritten once the backend has them.
    std::vector<akko::Board::MacroDeletion::KeyChange> otherProfileKeys;

    int macrosProfile = -1;           // same, for the macros below (they are per profile)
    std::vector<akko::Macro> macros;  // in blob order
};

class DeviceWorker {
public:
    // An action may update the snapshot it gets (a key write stores its read-back there).
    using Action = std::function<void(akko::Board &, Snapshot &)>;

    // Both callbacks run on the worker thread.
    DeviceWorker(SessionFactory sessions, std::function<void(const Snapshot &)> onState,
                 std::function<void(const std::string &)> onError);
    ~DeviceWorker();
    DeviceWorker(const DeviceWorker &) = delete;
    DeviceWorker &operator=(const DeviceWorker &) = delete;

    // Queue an action. An action still waiting with the same key is replaced instead, so
    // dragging a slider sends only the latest value. An empty key never replaces anything.
    // readOnly: the action writes nothing, so a band stream held on (BandsHold) stays on through
    // a batch made only of such actions, and that batch keeps the lighting read before the stream.
    void post(const std::string &key, Action action, bool readOnly = false);
    // Read the whole keymap and travel again at the end of the next batch.
    void invalidateKeymap();
    // The keyboard the next sessions open (a model id, "" = automatic). A session that finds
    // another board than the last one starts from an empty snapshot: everything is read again
    // and the undo histories go.
    void setWanted(std::string wanted);
    // Where a session goes when a keyboard is wanted by name and isn't plugged in: the app's own
    // copy of it, or nullptr when there is none (then "keyboard not found" as before). Called on
    // the worker thread. Only actions use it: the Mural never streams to a copy.
    void setOffline(SessionFactory offline);
    // The app's state folder: a board whose firmware keeps no macro names keeps them there
    // (Board::setMacroNamesFile, "<model id>-macro-names.txt"). Empty = no names kept. The
    // macros are read again at the end of the next batch, with their names.
    void setStateDir(std::string dir);

    // Fills `colors` with the colours to show now and returns true when they changed since the
    // last call. Called on the worker thread.
    using MuralSource = std::function<bool(std::vector<akko::KeyColor> &colors)>;
    // The same for an on-board visualiser: fills the band levels (0-6) to show now.
    using BandSource = std::function<bool(std::array<std::uint8_t, 16> &bands)>;
    // Streams a source while one is set, the one the board takes (Model::mural, else
    // Model::visualiserBands); both empty stops. Slices that fail (no keyboard, lock busy, a board
    // that takes neither) are dropped quietly and tried again a second later: the board just shows
    // its own effect meanwhile, and queued actions report errors as usual.
    void setMural(MuralSource source, BandSource bands = {});
    static constexpr std::chrono::milliseconds kMuralSlice{1000};  // session length
    static constexpr std::chrono::milliseconds kMuralGap{60};      // > magctl's 20 ms lock poll
    static constexpr std::chrono::milliseconds kMuralRetry{1000};  // after a failed slice

private:
    struct Item {
        std::string key;
        Action action;
        bool readOnly = false;
    };
    void loop();
    std::unique_ptr<Session> open(const std::string &wanted);
    // One Mural session; false if it failed.
    bool streamSlice(const MuralSource &source, const BandSource &bands, unsigned generation);
    // With the mutex held: whether the band stream left on goes on in the next slice.
    // Read-only actions waiting don't stop it: nothing they do touches the lighting.
    bool bandsGoOn() const
    {
        return !stopping_ && bands_ && wanted_ == heldWanted_
            && std::all_of(queue_.begin(), queue_.end(), [](const Item &i) { return i.readOnly; });
    }
    // Puts back the lighting a held band stream found, in a session of its own; errors are dropped.
    void endHeldBands();

    SessionFactory sessions_;
    SessionFactory offline_;  // guarded by mutex_
    std::string stateDir_;    // guarded by mutex_
    bool macrosStale_ = false;  // guarded by mutex_
    std::function<void(const Snapshot &)> onState_;
    std::function<void(const std::string &)> onError_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Item> queue_;
    bool stopping_ = false;
    Snapshot state_;  // worker thread only, apart from keymapStale_
    bool keymapStale_ = true;
    MuralSource mural_;
    BandSource bands_;
    std::string wanted_;
    unsigned muralGeneration_ = 0;  // bumped by every setMural, so a slice sees the change
    akko::BandsHold bandsHold_;     // worker thread only: a band stream left on between slices
    std::string heldWanted_;        // worker thread only: the board it is on
    std::thread thread_;  // last, so it starts after everything it uses exists
};
