// SPDX-License-Identifier: GPL-3.0-or-later
// Listens to the keyboard's unsolicited input reports between (and during) the app's sessions,
// with the vendor hidraw node opened read-only: nothing is ever sent, so it needs no session
// lock and can't disturb another tool. Used: the reports the board sends after an Fn shortcut
// changes the lighting or the profile. Per model: the TAC75 HE v2 sends `fe 0b` / `fe 09` on its
// configuration node; the v1 (RongYuan) sends report ID 05 events on interface 1, its consumer
// node (akko::ry::parseEvent).
#pragma once

#include "device.h"
#include "lights.h"

#include <QObject>
#include <QString>

#include <functional>

class QSocketNotifier;

class ReportListener : public QObject
{
    Q_OBJECT
public:
    explicit ReportListener(QObject *parent = nullptr);
    ~ReportListener() override;

    bool listening() const { return m_fd >= 0; }

    // Opens the board's event node if not open yet (another board's is closed first); quietly
    // does nothing when it isn't there. Cheap when already listening: the Backend calls it after
    // every read of the board.
    void open(const akko::FoundBoard &board);
    // Listens on an already open descriptor (taken over); tests use a pipe.
    void listen(int fd);
    // What open() opens: a read-only descriptor, or -1. Default: the board's event node. Tests
    // pass pipes.
    void setOpener(std::function<int()> opener) { m_opener = std::move(opener); }

signals:
    void brightnessReported(int value);  // the last of a burst only
    // Any other change the board reported (effect, speed, colour, profile), in order.
    void boardReported(const akko::BoardReport &report);
    // A change reported without a value Magnetar can show as it is (the v1's speed, colour,
    // lights toggle, Win lock): the board needs reading again.
    void changed();
    // The node stopped answering (unplugged, or the board dropped off USB and came back as a new
    // node): listening stopped until the next open().
    void lost();

private:
    void readReports();
    void close();
    // The v1's report 05 events, else the v2's fe 0b / fe 09.
    bool rongYuan() const;

    int m_fd = -1;
    akko::FoundBoard m_board;  // what is open
    QSocketNotifier *m_notifier = nullptr;
    std::function<int()> m_opener;
};
