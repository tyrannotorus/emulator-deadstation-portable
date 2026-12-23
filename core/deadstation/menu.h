// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
//
// The in-game menu (MENU button), styled after NextUI's minarch: Continue, Save, Load, Options, Recomp Store, Quit,
// as in Deadcast and Deadstation 1. Drawn on the CPU by the shared menu library (ui/src/ui.h), shown through the panel's
// pictures (fb0 in NextUI's mode). The game is held while it is open; everything runs on the main thread, where the
// pad is read too.
#pragma once
#include "ui.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

class Panel;

namespace deadstation::menu
{

// Switch: the game again in the other core (Options): the emulator ends and the launcher starts it again.
enum class Result { Open, Resume, Quit, Switch };

// the screen it draws on (again after a change of mode); the file NextUI started (its name is the menu's title), the disc played
void init(Panel *panel, const std::string& rom, const std::string& disc);
bool open();
// the menu, with a message over it: the game can't go on
bool openWithMessage(const std::string& text);
bool isOpen();
// raw pad input (controls.h's input numbers) while it is open
void input(int code, bool pressed);
// every main loop iteration while open: repeats held directions, redraws when needed
Result frame();

// the start page, "Loading..." over the game's file name, until its first frame
bool showStart();
bool starting();
void endStart();
void showStartError(const std::string& what);
// the first time a game runs, after the start page: a word about shader compilation's stutter, on its own page until A among
// the pad's presses (events: controls.h's input numbers, pressed or not); done() ends it early (the emulator quitting)
void firstRunNotice(const std::function<std::vector<std::pair<int, bool>>()>& events, const std::function<bool()>& done);

// the save state slot picked last (the Save State and Load State controls use it), saved and loaded from outside the menu
bool saveSlot();
bool slotExists();
bool loadSlot();

// In a recomp module's host, whose menu is open with no emulator: Options' own rows with the emulator picked
// (deadui::recomp::runChosen), controls opening Controls
std::vector<deadui::ui::Item> hostedPages(std::function<void()> controls);
// there: the emulator's Controls, the pad opened only while that page is up, its presses read with events (input number,
// pressed)
void openHostedControls(std::function<bool()> openPad, std::function<void()> closePad,
		std::function<std::vector<std::pair<int, bool>>()> events);

}
