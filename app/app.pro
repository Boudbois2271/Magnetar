# SPDX-License-Identifier: GPL-3.0-or-later
# Magnetar, the desktop app: Qt Quick on top of the core library.
TEMPLATE = app
TARGET = magnetar
QT += core gui network qml quick quickcontrols2
CONFIG += c++20 warn_on release
QMAKE_CXXFLAGS += -Wextra

INCLUDEPATH += ../core
LIBS += -L$$OUT_PWD/../core -lakkocore
PRE_TARGETDEPS += $$OUT_PWD/../core/libakkocore.a

HEADERS = src/backend.h src/device_worker.h src/desktop_size.h src/theme.h src/translator.h src/scancodes.h src/color_palette.h src/visualiser.h src/audio_capture.h src/mural_controller.h src/hotplug_watch.h src/report_listener.h src/effect_key_listener.h src/keyboard_layout.h src/profile_file.h src/offline_store.h src/single_instance.h
SOURCES = src/main.cpp src/backend.cpp src/device_worker.cpp src/desktop_size.cpp src/theme.cpp src/translator.cpp src/scancodes.cpp src/color_palette.cpp src/visualiser.cpp src/audio_capture.cpp src/mural_controller.cpp src/hotplug_watch.cpp src/report_listener.cpp src/effect_key_listener.cpp src/keyboard_layout.cpp src/profile_file.cpp src/offline_store.cpp src/single_instance.cpp
LIBS += -lpulse -ludev -lxkbcommon -lwayland-client
RESOURCES = src/resources.qrc
