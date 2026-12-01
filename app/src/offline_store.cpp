// SPDX-License-Identifier: GPL-3.0-or-later
#include "offline_store.h"

#include "profile_file.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

class OfflineSession : public Session {
public:
    OfflineSession(std::unique_lock<std::mutex> lock, OfflineStore &store, OfflineStore::Entry &entry,
                   const akko::Model &model)
        : m_lock(std::move(lock)), m_store(store), m_entry(entry), m_model(model)
    {
    }
    ~OfflineSession() override
    {
        if (m_entry.board && m_entry.board->revision() != m_entry.saved)
            m_store.saveCopy(m_model, m_entry);
    }
    akko::Board &board() override { return *m_entry.board; }
    std::string path() const override { return {}; }
    akko::FoundBoard found() const override
    {
        return {&m_model, {}, {}, "offline:" + m_model.id + ":" + std::to_string(m_entry.generation)};
    }
    bool offline() const override { return true; }

private:
    std::unique_lock<std::mutex> m_lock;
    OfflineStore &m_store;
    OfflineStore::Entry &m_entry;
    const akko::Model &m_model;
};

namespace {

std::optional<akko::KeyboardData> readFile(const QString &path, const akko::Model &model)
{
    QFile f(path);
    if (path.isEmpty() || !f.open(QIODevice::ReadOnly))
        return std::nullopt;
    auto read = parseKeyboardFile(f.readAll(), model);
    return read.data;
}

void writeFile(const QString &path, const akko::KeyboardData &data, const akko::Model &model)
{
    if (path.isEmpty() || !QDir().mkpath(QFileInfo(path).path()))
        return;
    QSaveFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(keyboardFileJson(data, 0, model));
        f.commit();
    }
}

}  // namespace

OfflineStore::OfflineStore(QString dir) : m_dir(std::move(dir)) {}

QString OfflineStore::path(const akko::Model &model, const char *kind) const
{
    if (m_dir.isEmpty())
        return {};
    return QDir(m_dir).filePath(QString::fromStdString(model.id) + "-" + kind + ".json");
}

OfflineStore::Entry &OfflineStore::entry(const akko::Model &model)
{
    Entry &e = m_entries[model.id];
    if (!e.loaded) {
        e.loaded = true;
        e.lastKnown = readFile(path(model, "last-known"), model);
        if (e.lastKnown)
            e.lastKnownTime = QFileInfo(path(model, "last-known")).lastModified();
        if (auto copy = readFile(path(model, "app"), model)) {
            e.board = std::make_unique<akko::MemoryBoard>(model, *copy);
            e.own = true;
        }
    }
    return e;
}

std::optional<akko::KeyboardData> OfflineStore::lastKnown(const akko::Model &model)
{
    std::lock_guard lock(m_mutex);
    return entry(model).lastKnown;
}

QDateTime OfflineStore::lastKnownTime(const akko::Model &model)
{
    std::lock_guard lock(m_mutex);
    return entry(model).lastKnownTime;
}

void OfflineStore::setLastKnown(const akko::Model &model, const akko::KeyboardData &data)
{
    std::lock_guard lock(m_mutex);
    Entry &e = entry(model);
    if (e.lastKnown && *e.lastKnown == data)
        return;
    e.lastKnown = data;
    e.lastKnownTime = QDateTime::currentDateTime();
    writeFile(path(model, "last-known"), data, model);
}

std::optional<akko::KeyboardData> OfflineStore::appCopy(const akko::Model &model)
{
    std::lock_guard lock(m_mutex);
    Entry &e = entry(model);
    if (!e.own || !e.board)
        return std::nullopt;
    return e.board->data();
}

bool OfflineStore::appChanged(const akko::Model &model)
{
    std::lock_guard lock(m_mutex);
    Entry &e = entry(model);
    return e.own && e.board && (!e.lastKnown || !akko::sameKeyboard(e.board->data(), *e.lastKnown, model));
}

void OfflineStore::dropAppCopy(const akko::Model &model)
{
    std::lock_guard lock(m_mutex);
    Entry &e = entry(model);
    e.board.reset();
    e.own = false;
    e.saved = 0;
    ++e.generation;
    const QString file = path(model, "app");
    if (!file.isEmpty())
        QFile::remove(file);
}

std::unique_ptr<Session> OfflineStore::open(const akko::Model &model)
{
    std::unique_lock lock(m_mutex);
    Entry &e = entry(model);
    if (!e.board) {
        if (!e.lastKnown || e.lastKnown->profiles.empty())
            return nullptr;
        e.board = std::make_unique<akko::MemoryBoard>(model, *e.lastKnown);
        e.saved = e.board->revision();
    }
    return std::make_unique<OfflineSession>(std::move(lock), *this, e, model);
}

void OfflineStore::saveCopy(const akko::Model &model, Entry &e)
{
    e.saved = e.board->revision();
    e.own = true;
    writeFile(path(model, "app"), e.board->data(), model);
}
