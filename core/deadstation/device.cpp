// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
#include "device.h"
#include "log.h"

#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace deadstation::device
{

namespace
{

Kind detect()
{
	const char *platform = getenv("PLATFORM");
	if (platform != nullptr && strcmp(platform, "tg5040") == 0)
		return Kind::Brick;
	if (platform != nullptr && strcmp(platform, "h700") == 0)
		return Kind::H700;
	DS_LOG("runs on NextUI's tg5040 or h700, not on PLATFORM=%s", platform != nullptr ? platform : "(none)");
	exit(1);
}

}

Kind kind()
{
	static const Kind k = detect();
	return k;
}

const char *platformName()
{
	return brick() ? "tg5040" : "h700";
}

std::string vulkanDriver()
{
	if (brick())
		return "";
	char exe[512];
	const ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (len <= 0)
		return "";
	exe[len] = '\0';
	const std::string path(exe);
	return path.substr(0, path.rfind('/')) + "/lib/libvulkan_malisx2.so";
}

}
