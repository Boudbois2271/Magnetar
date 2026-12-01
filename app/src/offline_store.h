// SPDX-License-Identifier: GPL-3.0-or-later
// What the app keeps of each keyboard model between runs, as whole-keyboard files
// (profile_file.h) in one folder:
// - its last known state: the board as last read, followed while the app talks to it;
// - the app's own copy: what the pages edit while that model is picked and not plugged in. It
//   starts from the last known state (no last known state, no copy) and is only written once
//   something is changed. Opening it gives a session on an akko::MemoryBoard, so the pages work
//   the same as with the board.
// Thread-safe: sessions are opened on the device worker, everything else on the UI thread.
#pragma once

#include "device_worker.h"
#include "keyboard.h"
#include "memory_board.h"
#include "models.h"

#include <QDateTime>
#include <QString>

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

class OfflineStore {
public:
    // dir: where the files go; empty = kept in memory only.
    explicit OfflineStore(QString dir = {});

    std::optional<akko::KeyboardData> lastKnown(const akko::Model &model);
    QDateTime lastKnownTime(const akko::Model &model);  // invalid without one
    void setLastKnown(const akko::Model &model, const akko::KeyboardData &data);

    // The app's own copy, when something was changed in it; nullopt otherwise.
    std::optional<akko::KeyboardData> appCopy(const akko::Model &model);
    // The app's own copy differs from the last known state.
    bool appChanged(const akko::Model &model);
    // Forgets the app's copy: the next session starts from the last known state again.
    void dropAppCopy(const akko::Model &model);

    // A session on the app's copy; nullptr without a last known state. The store is locked while
    // the session lives, and the copy is written when the session ends if it changed.
    std::unique_ptr<Session> open(const akko::Model &model);

private:
    struct Entry {
        bool loaded = false;
        std::optional<akko::KeyboardData> lastKnown;
        QDateTime lastKnownTime;
        std::unique_ptr<akko::MemoryBoard> board;  // the app's copy, once a session needed it
        bool own = false;                          // the copy was changed (it has a file)
        unsigned saved = 0;                        // board revision last written
        unsigned generation = 0;                   // bumped when the copy is dropped
    };
    friend class OfflineSession;

    Entry &entry(const akko::Model &model);  // with m_mutex held; reads the files the first time
    QString path(const akko::Model &model, const char *kind) const;
    void saveCopy(const akko::Model &model, Entry &e);  // with m_mutex held

    std::mutex m_mutex;
    QString m_dir;
    std::map<std::string, Entry> m_entries;
};
