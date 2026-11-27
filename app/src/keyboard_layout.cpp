// SPDX-License-Identifier: GPL-3.0-or-later
#include "keyboard_layout.h"
#include "scancodes.h"

#include <QGuiApplication>
#include <QtGui/qguiapplication_platform.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

namespace {

using Context = std::unique_ptr<xkb_context, decltype(&xkb_context_unref)>;

Context newContext()
{
    // The environment's XKB_DEFAULT_* only count in loadSystem(), never behind a test's back.
    return {xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES), &xkb_context_unref};
}

// Keys that type a character: letters, digits, punctuation and the ISO 102nd key. The rest
// (Enter, F1, arrows…) keep their names.
bool typingKey(int usage)
{
    return (usage >= 0x04 && usage <= 0x27) || (usage >= 0x2d && usage <= 0x38) || usage == 0x64;
}

// Dead keys type their accent on the next key; the cap shows the accent alone.
uint32_t deadKeyChar(xkb_keysym_t sym)
{
    switch (sym) {
    case XKB_KEY_dead_grave: return U'`';
    case XKB_KEY_dead_acute: return U'´';
    case XKB_KEY_dead_circumflex: return U'^';
    case XKB_KEY_dead_tilde: return U'~';
    case XKB_KEY_dead_diaeresis: return U'¨';
    case XKB_KEY_dead_cedilla: return U'¸';
    case XKB_KEY_dead_abovering: return U'°';
    case XKB_KEY_dead_caron: return U'ˇ';
    case XKB_KEY_dead_macron: return U'¯';
    }
    return 0;
}

xkb_keysym_t symAt(xkb_keymap *keymap, xkb_keycode_t key, xkb_layout_index_t layout, xkb_level_index_t level)
{
    const xkb_keysym_t *syms = nullptr;
    return xkb_keymap_key_get_syms_by_level(keymap, key, layout, level, &syms) == 1 ? syms[0] : XKB_KEY_NoSymbol;
}

// The text of a wl_keyboard.keymap event; closes the fd.
QByteArray readKeymap(uint32_t format, int32_t fd, uint32_t size)
{
    QByteArray text;
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0) {
        void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map != MAP_FAILED) {
            // The text ends with a NUL that isn't part of the keymap.
            text = QByteArray(static_cast<const char *>(map), int(strnlen(static_cast<const char *>(map), size)));
            munmap(map, size);
        }
    }
    close(fd);
    return text;
}

// The keymap the compositor sends with wl_keyboard: what this seat types right now.
QByteArray waylandKeymap()
{
    wl_display *display = wl_display_connect(nullptr);
    if (!display)
        return {};
    struct State {
        wl_seat *seat = nullptr;
        wl_keyboard *keyboard = nullptr;
        QByteArray keymap;
    } state;

    static const wl_keyboard_listener keyboardListener = {
        [](void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
            static_cast<State *>(data)->keymap = readKeymap(format, fd, size);
        },
        [](void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {},
        [](void *, wl_keyboard *, uint32_t, wl_surface *) {},
        [](void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t) {},
        [](void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {},
        nullptr,  // repeat_info: version 4, not bound
    };
    static const wl_seat_listener seatListener = {
        [](void *data, wl_seat *seat, uint32_t caps) {
            auto *s = static_cast<State *>(data);
            if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !s->keyboard) {
                s->keyboard = wl_seat_get_keyboard(seat);
                wl_keyboard_add_listener(s->keyboard, &keyboardListener, s);
            }
        },
        nullptr,  // name: version 2, not bound
    };
    static const wl_registry_listener registryListener = {
        [](void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
            auto *s = static_cast<State *>(data);
            if (!s->seat && std::strcmp(interface, wl_seat_interface.name) == 0) {
                s->seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
                wl_seat_add_listener(s->seat, &seatListener, s);
            }
        },
        [](void *, wl_registry *, uint32_t) {},
    };

    wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registryListener, &state);
    // Globals, then the seat's capabilities, then the keyboard's keymap.
    for (int i = 0; i < 3 && state.keymap.isEmpty(); ++i)
        if (wl_display_roundtrip(display) < 0)
            break;
    if (state.keyboard)
        wl_keyboard_destroy(state.keyboard);
    if (state.seat)
        wl_seat_destroy(state.seat);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return state.keymap;
}

}  // namespace

KeyboardLayout::KeyboardLayout(QObject *parent) : QObject(parent) {}

KeyboardLayout::~KeyboardLayout()
{
    if (m_keyboard) {
        if (wl_keyboard_get_version(m_keyboard) >= WL_KEYBOARD_RELEASE_SINCE_VERSION)
            wl_keyboard_release(m_keyboard);
        else
            wl_keyboard_destroy(m_keyboard);
    }
    if (m_keymap)
        xkb_keymap_unref(m_keymap);
}

bool KeyboardLayout::loadSystem()
{
    if (loadKeymap(waylandKeymap()))
        return true;
    const QString layout = qEnvironmentVariable("XKB_DEFAULT_LAYOUT");
    return !layout.isEmpty() && loadNames(layout.section(',', 0, 0), qEnvironmentVariable("XKB_DEFAULT_VARIANT").section(',', 0, 0));
}

bool KeyboardLayout::loadKeymap(const QByteArray &text)
{
    if (text.isEmpty())
        return false;
    // The compositor sends the keymap again on focus or when another keyboard is typed on.
    if (m_keymap && text == m_keymapText)
        return true;
    Context context = newContext();
    if (!context)
        return false;
    if (!load(xkb_keymap_new_from_buffer(context.get(), text.constData(), size_t(text.size()),
                                         XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS)))
        return false;
    m_keymapText = text;
    return true;
}

bool KeyboardLayout::loadNames(const QString &layout, const QString &variant)
{
    Context context = newContext();
    if (!context)
        return false;
    const QByteArray l = layout.toUtf8(), v = variant.toUtf8();
    xkb_rule_names names{};
    names.layout = l.constData();
    names.variant = v.constData();
    if (!load(xkb_keymap_new_from_names(context.get(), &names, XKB_KEYMAP_COMPILE_NO_FLAGS)))
        return false;
    m_keymapText.clear();
    return true;
}

void KeyboardLayout::setGroup(int group)
{
    group = std::max(group, 0);
    if (group == m_group)
        return;
    m_group = group;
    if (m_keymap)
        rebuild();
}

bool KeyboardLayout::follow()
{
    if (m_keyboard)
        return true;
#if QT_CONFIG(wayland)
    // A wl_keyboard of our own on Qt's connection: it gets the events Qt's gets (Qt keeps its
    // listener to itself), dispatched on this thread with Qt's.
    auto *wayland = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>() : nullptr;
    if (!wayland || !wayland->seat() || !wayland->keyboard())
        return false;
    static const wl_keyboard_listener listener = {
        [](void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
            static_cast<KeyboardLayout *>(data)->loadKeymap(readKeymap(format, fd, size));
        },
        [](void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {},
        [](void *, wl_keyboard *, uint32_t, wl_surface *) {},
        [](void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t) {},
        [](void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t group) {
            static_cast<KeyboardLayout *>(data)->setGroup(int(group));
        },
        [](void *, wl_keyboard *, int32_t, int32_t) {},
    };
    m_keyboard = wl_seat_get_keyboard(wayland->seat());
    wl_keyboard_add_listener(m_keyboard, &listener, this);
    return true;
#else
    return false;
#endif
}

bool KeyboardLayout::load(xkb_keymap *keymap)
{
    if (!keymap)
        return false;
    if (m_keymap)
        xkb_keymap_unref(m_keymap);
    m_keymap = keymap;
    rebuild();
    return true;
}

void KeyboardLayout::rebuild()
{
    const xkb_layout_index_t layouts = xkb_keymap_num_layouts(m_keymap);
    const xkb_layout_index_t active = layouts ? xkb_layout_index_t(m_group) % layouts : 0;
    QStringList labels(256);
    for (int code = 0; code < 256; ++code) {
        const int usage = usageForEvdev(code);
        if (!typingKey(usage))
            continue;
        const xkb_keycode_t key = code + kXkbKeycodeOffset;
        // A key with fewer layouts than the keymap wraps, as XKB does by default.
        const xkb_layout_index_t keyLayouts = xkb_keymap_num_layouts_for_key(m_keymap, key);
        if (keyLayouts == 0)
            continue;
        const xkb_layout_index_t layout = active % keyLayouts;
        const xkb_keysym_t sym = symAt(m_keymap, key, layout, 0);
        uint32_t c = xkb_keysym_to_utf32(sym);
        if (c == 0)
            c = deadKeyChar(sym);
        if (c < 0x20 || c == 0x7f)
            continue;  // nothing printable: the US name stays
        // Keycaps print letters as capitals: Shift gives the capital of what the key types.
        if (xkb_keysym_to_upper(sym) != sym && symAt(m_keymap, key, layout, 1) == xkb_keysym_to_upper(sym))
            c = xkb_keysym_to_utf32(xkb_keysym_to_upper(sym));
        labels[usage] = QString::fromUcs4(reinterpret_cast<const char32_t *>(&c), 1);
    }
    const char *name = xkb_keymap_layout_get_name(m_keymap, active);
    m_name = name ? QString::fromUtf8(name) : QString();
    m_labels = labels;
    emit changed();
}
