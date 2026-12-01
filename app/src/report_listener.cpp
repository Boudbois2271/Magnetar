// SPDX-License-Identifier: GPL-3.0-or-later
#include "report_listener.h"

#include "device.h"
#include "lights.h"
#include "models.h"
#include "rongyuan_protocol.h"

#include <QSocketNotifier>

#include <cerrno>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

ReportListener::ReportListener(QObject *parent) : QObject(parent) {}

ReportListener::~ReportListener()
{
    close();
}

bool ReportListener::rongYuan() const
{
    return m_board.model && m_board.model->id == akko::kModelTac75heV1;
}

void ReportListener::open(const akko::FoundBoard &board)
{
    if (listening() && board == m_board)
        return;
    close();
    m_board = board;
    const std::string node = rongYuan() ? board.consumerNode : board.configNode;
    const int fd = m_opener ? m_opener()
                 : node.empty() ? -1  // not plugged in: the next read of the board tries again
                                : ::open(node.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0)
        listen(fd);
}

void ReportListener::listen(int fd)
{
    close();
    m_fd = fd;
    m_notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &ReportListener::readReports);
}

void ReportListener::close()
{
    delete m_notifier;
    m_notifier = nullptr;
    if (m_fd >= 0)
        ::close(m_fd);
    m_fd = -1;
}

void ReportListener::readReports()
{
    std::vector<std::uint8_t> buf(akko::kReportLen);
    int last = -1;
    for (;;) {
        const ssize_t n = ::read(m_fd, buf.data(), buf.size());
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            break;
        if (n <= 0) {  // unplugged (or end of a test pipe): stop until the next open()
            close();
            if (last >= 0)
                emit brightnessReported(last);
            emit lost();
            return;
        }
        const std::span report(buf.data(), std::size_t(n));
        if (rongYuan()) {
            const auto e = akko::ry::parseEvent(report);
            if (!e)
                continue;
            using K = akko::ry::Event::Kind;
            using R = akko::BoardReport::Kind;
            switch (e->kind) {
            case K::Brightness: last = e->value; break;
            case K::Effect: emit boardReported({R::Effect, e->value, {}}); break;
            case K::Profile: emit boardReported({R::Profile, e->value, {}}); break;
            case K::Speed:
            case K::Colour:
            case K::LightsToggle:
            case K::WinLock:
            case K::Reset: emit changed(); break;
            default: break;
            }
            continue;
        }
        const auto r = akko::boardReport(report);
        if (!r)
            continue;
        if (r->kind == akko::BoardReport::Kind::Brightness)
            last = r->value;
        else
            emit boardReported(*r);
    }
    if (last >= 0)
        emit brightnessReported(last);
}
