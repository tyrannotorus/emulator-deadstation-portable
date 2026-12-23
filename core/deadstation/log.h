// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
//
// Deadstation Portable's log: stderr, which launch.sh sends to NextUI's log folder.
#pragma once
#include <cstdio>

#define DS_LOG(...) do { std::fprintf(stderr, "Deadstation Portable: " __VA_ARGS__); std::fputc('\n', stderr); } while (0)
