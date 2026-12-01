// SPDX-License-Identifier: GPL-3.0-or-later
// One Magnetar per user. Two would each read the whole keyboard when it is plugged in (several
// seconds on the v1, lock held), and the one left waiting on magctl.lock says the keyboard is busy.
// A second launch asks the running one to show its window, then quits.
#pragma once

#include <QLocalServer>
#include <QObject>
#include <QString>

class SingleInstance : public QObject {
    Q_OBJECT
public:
    // socketPath: where the running instance listens; empty = magnetar.sock in $XDG_RUNTIME_DIR.
    explicit SingleInstance(QString socketPath = {}, QObject *parent = nullptr);

    // True when this is the only instance: it now listens, and emits activated() when another
    // launch asks. False when one already runs: it has been asked to show itself.
    bool claim();

signals:
    void activated();

private:
    QString m_path;
    QLocalServer m_server;
};
