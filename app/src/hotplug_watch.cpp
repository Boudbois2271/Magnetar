// SPDX-License-Identifier: GPL-3.0-or-later
#include "hotplug_watch.h"

#include "models.h"

#include <QSocketNotifier>
#include <QStringList>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <libudev.h>

HotplugWatch::HotplugWatch(QObject *parent) : QObject(parent)
{
    m_udev = udev_new();
    if (!m_udev)
        return;
    m_monitor = udev_monitor_new_from_netlink(m_udev, "udev");
    if (!m_monitor || udev_monitor_filter_add_match_subsystem_devtype(m_monitor, "hidraw", nullptr) < 0
        || udev_monitor_enable_receiving(m_monitor) < 0)
        return;
    m_notifier = new QSocketNotifier(udev_monitor_get_fd(m_monitor), QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &HotplugWatch::readEvents);
}

HotplugWatch::~HotplugWatch()
{
    delete m_notifier;
    if (m_monitor)
        udev_monitor_unref(m_monitor);
    if (m_udev)
        udev_unref(m_udev);
}

bool HotplugWatch::isKeyboard(const char *vendor, const char *product)
{
    if (!vendor || !product || std::strlen(vendor) != 4 || std::strlen(product) != 4)
        return false;
    char *end = nullptr;
    const unsigned long v = std::strtoul(vendor, &end, 16);
    if (*end)
        return false;
    const unsigned long p = std::strtoul(product, &end, 16);
    return !*end && akko::findModel(std::uint16_t(v), std::uint16_t(p)) != nullptr;
}

bool HotplugWatch::isKeyboardDevpath(const char *devpath)
{
    if (!devpath)
        return false;
    // The HID device's directory is named bus:vendor:product.instance, in upper-case hex.
    for (const akko::Model &m : akko::models()) {
        char id[16];
        std::snprintf(id, sizeof id, ":%04X:%04X.", m.vendorId, m.productId);
        if (std::strstr(devpath, id))
            return true;
    }
    return false;
}

void HotplugWatch::readEvents()
{
    bool added = false;
    QStringList removed;
    // The socket is non-blocking: drain every queued event, then signal.
    while (udev_device *dev = udev_monitor_receive_device(m_monitor)) {
        const char *action = udev_device_get_action(dev);
        if (action && std::strcmp(action, "add") == 0) {
            udev_device *usb = udev_device_get_parent_with_subsystem_devtype(dev, "usb", "usb_device");
            if (usb && isKeyboard(udev_device_get_sysattr_value(usb, "idVendor"),
                                  udev_device_get_sysattr_value(usb, "idProduct")))
                added = true;
        } else if (action && std::strcmp(action, "remove") == 0
                   && isKeyboardDevpath(udev_device_get_devpath(dev))) {
            if (const char *node = udev_device_get_devnode(dev))
                removed << QString::fromUtf8(node);
        }
        udev_device_unref(dev);  // also frees the parent, which it owns
    }
    for (const QString &node : removed)
        emit keyboardRemoved(node);
    if (added)
        emit keyboardAdded();
}
