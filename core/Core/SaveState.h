// From PPSSPP, changed for Deadstation Portable by tyrannotorus since 2026-11-07: https://github.com/tyrannotorus/emulator-deadstation-portable
//
// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Save states, saved and loaded between frames on the emulation's thread (core/deadstation/states.cpp).
#pragma once

#include <string>

class Path;

namespace SaveState {

void Init();
void Shutdown();
// The game wrote its own save data.
void NotifySaveData();

// False, with the reason in error, if it couldn't be done.
bool Save(const Path &filename, std::string *error);
bool Load(const Path &filename, std::string *error);

}
