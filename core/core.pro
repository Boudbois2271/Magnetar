# SPDX-License-Identifier: GPL-3.0-or-later
# The protocol library shared by the CLI and the app. Plain C++ and POSIX, no Qt.
TEMPLATE = lib
TARGET = akkocore
CONFIG += staticlib c++20 warn_on
CONFIG -= qt
QMAKE_CXXFLAGS += -Wextra

HEADERS = frame.h transport.h device.h board.h models.h bytech_board.h keymap.h lights.h travel.h advanced.h macro.h calibration.h mural.h profile.h keyboard.h memory_board.h rongyuan_protocol.h rongyuan_map.h
SOURCES = frame.cpp device.cpp board.cpp models.cpp bytech_board.cpp rongyuan_board.cpp keymap.cpp lights.cpp travel.cpp advanced.cpp macro.cpp calibration.cpp mural.cpp profile.cpp keyboard.cpp memory_board.cpp rongyuan_protocol.cpp rongyuan_map.cpp
