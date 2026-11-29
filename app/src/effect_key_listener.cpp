// SPDX-License-Identifier: GPL-3.0-or-later
#include "effect_key_listener.h"

#include "device.h"
#include "frame.h"
#include "keymap.h"

#include <QSocketNotifier>

#include <array>
#include <cerrno>

#include <fcntl.h>
#include <unistd.h>

EffectKeyListener::EffectKeyListener(QObject *parent) : QObject(parent) {}

EffectKeyListener::~EffectKeyListener()
{
    close();
}

void EffectKeyListener::open()
{
    if (listening())
        return;
    const int fd = m_opener ? m_opener() : [] {
        try {
            const std::string path = akko::findConsumerHidraw();
            return ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        } catch (const akko::Error &) {
            return -1;  // not plugged in (or wireless): the next read of the board tries again
        }
    }();
    if (fd >= 0)
        listen(fd);
}

void EffectKeyListener::listen(int fd)
{
    close();
    m_fd = fd;
    m_notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &EffectKeyListener::readReports);
}

void EffectKeyListener::close()
{
    delete m_notifier;
    m_notifier = nullptr;
    if (m_fd >= 0)
        ::close(m_fd);
    m_fd = -1;
    m_held = 0;
}

void EffectKeyListener::readReports()
{
    std::array<std::uint8_t, 64> buf;
    for (;;) {
        const ssize_t n = ::read(m_fd, buf.data(), buf.size());
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return;
        if (n <= 0) {  // unplugged (or end of a test pipe): stop until the next open()
            close();
            return;
        }
        const auto usage = akko::consumerUsage(std::span(buf.data(), std::size_t(n)));
        if (!usage || *usage == m_held)
            continue;  // another report, or the same key still held
        m_held = *usage;
        if (const auto effect = akko::effectKeyEffect(*usage))
            emit effectKeyPressed(*effect);
    }
}
