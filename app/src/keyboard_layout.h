// SPDX-License-Identifier: GPL-3.0-or-later
// What the typing keys print in the desktop's keyboard layout (AZERTY: the Q position types "A"),
// for the keycap labels and action names. Display only: the HID usages stored and sent never change.
#pragma once

#include <QObject>
#include <QStringList>

class KeyboardLayout : public QObject {
    Q_OBJECT
    // Index = HID keyboard usage (0–255): the character it types, "" where the US name stays.
    Q_PROPERTY(QStringList labels READ labels NOTIFY changed)
    // XKB layout name of the active group ("French", "English (US)"), "" when none was read.
    Q_PROPERTY(QString name READ name NOTIFY changed)

public:
    explicit KeyboardLayout(QObject *parent = nullptr);
    ~KeyboardLayout() override;

    QStringList labels() const { return m_labels; }
    QString name() const { return m_name; }
    QString label(int usage) const { return m_labels.value(usage); }

    // The keymap the Wayland compositor gives this app's seat, else one built from the
    // XKB_DEFAULT_* variables; false (US names) when neither is there.
    bool loadSystem();
    // A keymap in XKB text format, as the compositor sends it. The same text again changes nothing.
    bool loadKeymap(const QByteArray &text);
    // A keymap built from XKB rule names ("fr", "us,fr"…), so tests don't depend on the machine.
    bool loadNames(const QString &layout, const QString &variant = {});
    // The active layout group (0 = first), as wl_keyboard.modifiers reports it; wraps around the
    // keymap's layouts like XKB does. The labels are rebuilt only when it changes.
    void setGroup(int group);
    int group() const { return m_group; }
    // Follows the compositor while the app runs: a new keymap, and the layout switched (group,
    // sent while the app has keyboard focus). Needs Qt's Wayland platform; false elsewhere
    // (offscreen, X11), where the labels stay as loaded.
    bool follow();

signals:
    void changed();

private:
    bool load(struct xkb_keymap *keymap);
    void rebuild();

    QStringList m_labels;
    QString m_name;
    struct xkb_keymap *m_keymap = nullptr;
    QByteArray m_keymapText;  // what loadKeymap() last loaded, "" after loadNames()
    int m_group = 0;
    struct wl_keyboard *m_keyboard = nullptr;  // follow()'s, on Qt's Wayland connection
};
