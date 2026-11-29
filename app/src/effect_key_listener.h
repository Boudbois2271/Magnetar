// SPDX-License-Identifier: GPL-3.0-or-later
// Hears effect keys (keymap.h: a key bound to consumer usage 07 + effect) while the app runs, from
// the keyboard's consumer node opened read-only: nothing is ever sent, so it needs no session lock
// and doesn't touch the vendor node. The desktop gets the same report and ignores the usage.
#pragma once

#include <QObject>

#include <cstdint>
#include <functional>

class QSocketNotifier;

class EffectKeyListener : public QObject
{
    Q_OBJECT
public:
    explicit EffectKeyListener(QObject *parent = nullptr);
    ~EffectKeyListener() override;

    bool listening() const { return m_fd >= 0; }

    // Opens the consumer node if not open yet; quietly does nothing when it isn't there. Cheap
    // when already listening: the Backend calls it after every read of the board.
    void open();
    // Listens on an already open descriptor (taken over); tests use a pipe.
    void listen(int fd);
    // What open() opens: a read-only descriptor, or -1. Default: the consumer hidraw node.
    void setOpener(std::function<int()> opener) { m_opener = std::move(opener); }

signals:
    // Once per press: effect 00–13 (the board's) or 14 (Visualiser), as on the Lighting page.
    void effectKeyPressed(int effect);

private:
    void readReports();
    void close();

    int m_fd = -1;
    std::uint16_t m_held = 0;  // the usage of the last report, 0 once released
    QSocketNotifier *m_notifier = nullptr;
    std::function<int()> m_opener;
};
