// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
//
// Deadstation Portable's settings, as Options shows them (ui/src/options.h).
#include "options.h"
#include "device.h"

namespace deadui::options
{

const std::vector<Page>& pages()
{
	static const std::vector<Page> list {
		{ "Console", "PSP settings.", {
			{ "core", "Language", "Language", "Applies on restart.",
					{ { "Japanese", 0 }, { "English", 1 }, { "French", 2 }, { "Spanish", 3 }, { "German", 4 }, { "Italian", 5 },
					  { "Dutch", 6 }, { "Portuguese", 7 }, { "Russian", 8 }, { "Korean", 9 } }, false, 1 },
		} },
		{ "Emulator", "Deadstation Portable settings.", {
			{ "video", "ShowFPS", "Show FPS", "Frame rate overlay.", { { "Off", 0 }, { "On", 1 } }, true, 0 },
			{ "video", "Resolution", "Resolution", "Rendering resolution.", { { "480x272", 1 }, { "960x544", 2 } }, false, 1 },
			{ "video", "Picture", "Picture", "Picture shape.", { { "Original", 0 }, { "Fill", 1 }, { "Crop", 2 } }, false, 0 },
			// the CPU's top speed: the Brick's 1.8 GHz, an H700's 1.5 GHz (clock.cpp)
			{ "core", "CpuFreq", "CPU Freq", deadstation::device::h700() ? "The CPU's speed." : "The Brick's CPU speed.",
					{ { "Dynamic", 0 }, { deadstation::device::h700() ? "1.5GHz" : "1.8GHz", 1 } }, false, 1 },
		} },
	};
	return list;
}

}
