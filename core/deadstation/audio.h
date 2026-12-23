// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
//
// The PSP's sound to the speaker: the mix goes into a ring, at the rate the game makes it, and SDL's thread takes it from there.
// Never stretched: a game behind its time leaves the speaker waiting (silence, and an underrun counted), and the ring refills
// before it plays again. Never scaled: the Brick's volume is the only one.
#pragma once
#include <cstdint>

namespace deadstation::audio
{

bool start();
void stop();
void pause(bool paused);
// forget what is queued
void clear();
// since the last call
uint32_t takeUnderruns();
uint32_t takeDropped();
// frames waiting now
uint32_t level();
// since the last call, 0 to 32768
uint32_t takeLoudest();

}
