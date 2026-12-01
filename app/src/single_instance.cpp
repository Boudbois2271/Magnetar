// SPDX-License-Identifier: GPL-3.0-or-later
#include "single_instance.h"

#include <QLocalSocket>
#include <QStandardPaths>

namespace {
constexpr int kAnswerMs = 500;
}

SingleInstance::SingleInstance(QString socketPath, QObject *parent)
    : QObject(parent),
      m_path(socketPath.isEmpty()
                 ? QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/magnetar.sock"
                 : std::move(socketPath))
{
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket *peer = m_server.nextPendingConnection()) {
            connect(peer, &QLocalSocket::disconnected, peer, &QObject::deleteLater);
            peer->disconnectFromServer();
        }
        emit activated();
    });
}

bool SingleInstance::claim()
{
    QLocalSocket running;
    running.connectToServer(m_path);
    if (running.waitForConnected(kAnswerMs)) {
        running.disconnectFromServer();
        return false;
    }
    // Nobody answers: a socket left by an instance that crashed is taken over.
    QLocalServer::removeServer(m_path);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    m_server.listen(m_path);  // can't listen: run anyway
    return true;
}
