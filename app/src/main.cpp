// SPDX-License-Identifier: GPL-3.0-or-later
// Magnetar: a desktop configurator for the Akko TAC75 HE keyboard.
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QUrl>

#include "backend.h"
#include "color_palette.h"
#include "desktop_size.h"
#include "hotplug_watch.h"
#include "keyboard_layout.h"
#include "mural_controller.h"
#include "report_listener.h"
#include "single_instance.h"
#include "effect_key_listener.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    app.setApplicationName("magnetar");
    app.setApplicationDisplayName("Magnetar");
    app.setApplicationVersion("0.1.0");

    // Matches the window to magnetar.desktop, so the compositor (Wayland app_id) and the
    // launcher pick up the installed icon.
    app.setDesktopFileName("magnetar");
    app.setWindowIcon(QIcon::fromTheme("magnetar"));

    // Already running: that one shows its window, this one goes before touching the keyboard.
    SingleInstance instance;
    if (!instance.claim())
        return 0;

    // Material, Dense variant (from qtquickcontrols2.conf): desktop-sized controls.
    QQuickStyle::setStyle("Material");

    // Installed before anything is translated; every qsTr() binding is re-evaluated when
    // the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    DesktopSize ui;
    // ~/.config/magnetar/settings.ini: app preferences, such as the keyboard to use, the saved
    // colours and the Mural.
    const QString settings = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/settings.ini";
    Backend backend(hidrawSessions(), {}, settings);
    // Plugging the keyboard in or out is noticed through udev; the retry timer stays as a fallback.
    HotplugWatch hotplug;
    backend.setHotplugWatched(hotplug.active());
    QObject::connect(&hotplug, &HotplugWatch::keyboardAdded, &backend, &Backend::keyboardAdded);
    QObject::connect(&hotplug, &HotplugWatch::keyboardRemoved, &backend, &Backend::keyboardRemoved);
    // Brightness changed on the board (Fn shortcut) shows at once. The backend reopens the node
    // after every read of the board.
    ReportListener reports;
    backend.setReportListener(&reports);
    ColorPalette colorPalette(settings);
    // ~/.config/magnetar/key-colors.ini: the last good key colours of each profile, to restore.
    backend.setColorBackupFile(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
                               + "/key-colors.ini");
    // ~/.config/magnetar/backups/: the profile as it was before each restore from a file.
    backend.setProfileBackupDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/backups");
    // ~/.local/state/magnetar/: each model's last known state, and the app's own copy of a chosen
    // keyboard that isn't plugged in (edited offline).
    backend.setOfflineDir(QStandardPaths::writableLocation(QStandardPaths::StateLocation));
    // The audio visualiser; declared after the backend, so it stops streaming before the
    // backend goes.
    MuralController mural(backend, settings);
    // Keys bound to an effect (Keys → Action → Lighting) switch to it while the app runs.
    EffectKeyListener effectKeys;
    QObject::connect(&effectKeys, &EffectKeyListener::effectKeyPressed, &mural, &MuralController::selectEffect);
    backend.setEffectKeyListener(&effectKeys);

    // Keycap labels in the desktop's layout, read at start, then following a layout switch.
    KeyboardLayout keyLayout;
    keyLayout.loadSystem();
    keyLayout.follow();

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("ui", &ui);
    engine.rootContext()->setContextProperty("colorPalette", &colorPalette);
    engine.rootContext()->setContextProperty("mural", &mural);
    engine.rootContext()->setContextProperty("keyLayout", &keyLayout);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    QObject::connect(&instance, &SingleInstance::activated, &engine, [&engine] {
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first())) {
            window->show();
            window->raise();
            window->requestActivate();
        }
    });

    return app.exec();
}
