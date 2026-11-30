// SPDX-License-Identifier: GPL-3.0-or-later
// The akkoctl command line, split from main() so tests can run it against a fake keyboard.
// Output must stay byte-identical to what it was: the Omarchy widget parses it.
#pragma once

#include "board.h"
#include "device.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akko::cli {

struct Command {
    enum Kind { Status, Profile, Brightness, Color, On, Off, Toggle, Keymap, Key, Settings, Boards } kind = Status;
    int number = 0;     // profile (1-based) or brightness
    std::string value;  // colour; Key: the action to set ("" = read only); Keymap: "reset" or "";
                        // Settings: the setting's name ("" = read only), its value in `number`
    int layer = 0;      // Keymap, Key: 0 Default, 1 Fn, 2 Fn1
    std::uint16_t key = 0;  // Key: key ID
    std::string keyboard;   // --keyboard: a model id or a board identity, "" = automatic
};

// What parsing the arguments decided. When `command` is empty, print `message` and exit with
// `exitCode` (0 for --help, 2 for a usage error, like Python's argparse).
struct Parsed {
    std::optional<Command> command;
    std::string message;
    int exitCode = 0;
};

Parsed parseArgs(const std::vector<std::string> &args);

// What --keyboard (or $AKKOCTL_KEYBOARD) names: "v1"/"v2" and model ids, any case, become the
// model id; anything else is kept as a board identity (FoundBoard::identity).
std::string keyboardName(const std::string &text);

// The board a command talks to: the one `wanted` names, else the first one plugged in.
// Throws Error when none is, or when `wanted` names one that isn't plugged in (never falls back
// to another keyboard).
const FoundBoard &pickBoard(std::span<const FoundBoard> boards, const std::string &wanted);

// The `boards` command's line: every supported keyboard plugged in, and which one `wanted`
// picks. Needs no session lock: it only reads sysfs.
std::string boardsJson(std::span<const FoundBoard> boards, const std::string &wanted);

// ~/.local/state/akkoctl/state.json (or under $XDG_STATE_HOME), and the log beside it.
std::string defaultStateFile();
std::string logFileFor(const std::string &stateFile);

// Run one command on the keyboard and return the status line (JSON, newline included).
// Throws akko::Error, whose message becomes the error line.
std::string execute(Board &kb, const Command &cmd, const std::string &stateFile);

// {"connected": false, "error": "..."} plus newline.
std::string errorJson(const std::string &message);

// Python's json.dumps for a string (ensure_ascii): quotes, escapes, \uXXXX above ASCII.
std::string jsonString(const std::string &utf8);

// Append one line to the call log, rotating it to .1 past 256 KiB. Never fails.
void logCall(const std::string &logFile, const std::vector<std::string> &args, const std::string &result,
             double elapsedMs);

}  // namespace akko::cli
