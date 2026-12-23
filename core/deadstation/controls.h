// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
//
// The handheld's controls (the Brick's trimui_inputd Xbox 360 pad, an H700's ANBERNIC-keys, through SDL's joystick API, which
// numbers both alike) and what each does: the PSP's buttons and the emulator's own functions, remapped in Options > Controls
// and kept in <home>/controls.cfg. MENU is always the menu. A stick, where there is one (the Brick Pro's, the RG40XXH's
// left), is the PSP's nub; the Brick and the RG SP have none. Swapped (SwapDpad), the d-pad is the nub and the stick the
// d-pad, as PPSSPP's AxisSwap: remembered for each game.
#pragma once
#include <SDL.h>

#include <cstdint>
#include <string>
#include <vector>

namespace deadstation::controls
{

// an input: a button (its number), a d-pad direction (HatUp..HatRight) or a trigger (Axis + its axis)
enum : int { None = -1, HatUp = 256, HatDown, HatLeft, HatRight, Axis = 512 };
// the triggers' axes, the only axes that are inputs: a stick is the nub (update()), never a button
enum : int { AxisL2 = 2, AxisR2 = 5 };
constexpr int MenuButton = 8;

enum Function : int
{
	Up, Down, Left, Right, Cross, Circle, Square, Triangle, L, R, Select, Start,
	SwapDpad, SaveState, LoadState, Screenshot, Count
};
struct Control
{
	Function function;
	const char *name;
	const char *desc;
};
const std::vector<Control>& list();

// the game's own controls (options::gameFile, games/<disc id>.controls.cfg: each change kept there), else the defaults
// (<home>/controls.cfg, which saveAsDefault() writes from the game's, for every game: each game's own are deleted; false if
// it can't be written or one of them can't be deleted)
bool saveAsDefault();
void load();				// the game's, else the defaults, else the built-in ones
int binding(Function f);
std::string inputName(int input);
// one control does one thing: taken from whatever had it; saved at once
void bind(Function f, int input);
void unbind(Function f);

// the pad's state now
void open(SDL_Joystick *joystick);
bool pressed(int input);
bool held(Function f);

// the d-pad as the nub, for this game (<home>/<rom>.dpad): the Swap D-Pad control's, and Options > Emulator's D-Pad
void setGame(const std::string& romPath);
bool dpadIsNub();
void setDpad(bool nub);
void toggleDpad();

// the PSP's buttons and nub now, to the game
void update();
// The menu (or a notice) has the pad: none of its buttons reach the game. When the game has it again, a button still held
// stays away from the game until it's released.
void toMenu();
void toGame();

}
