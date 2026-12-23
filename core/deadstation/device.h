// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
//
// The handheld Deadstation Portable runs on, from NextUI's $PLATFORM: the TrimUI Brick (tg5040) or an Anbernic H700
// handheld (h700: the RG40XXH, the RG SP). The one binary serves both; what differs is asked here.
#pragma once
#include <string>

namespace deadstation::device
{

enum class Kind { Brick, H700 };

// $PLATFORM as NextUI sets it; any other value (or none) ends the emulator with the reason in its log, before anything
// is drawn
Kind kind();
inline bool brick() { return kind() == Kind::Brick; }
inline bool h700() { return kind() == Kind::H700; }
// "tg5040" or "h700"
const char *platformName();
// The Vulkan driver to open directly: the H700's, malisx2 in the pak's lib/ (beside the executable; shell/h700/build.sh),
// the system's driver being OpenGL ES only. Empty on the Brick, whose system Vulkan loader is used, or if the executable's
// own path cannot be read.
std::string vulkanDriver();

}
