// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright 2026 tyrannotorus, from Deadstation Portable (built on PPSSPP): https://github.com/tyrannotorus/emulator-deadstation-portable
//
// The screen of the Brick and of the H700 handhelds (device.h). VK_KHR_display tears on the Brick and the H700 has no DRM
// at all, so Vulkan renders straight into /dev/fb0: its memory is imported as a dma-buf (Allwinner's FBIOGET_DMABUF, on
// both) and its pages are linear BGRA8 render targets. A thread pans to each frame once its fence signals
// (FBIOPAN_DISPLAY waits for the vblank). The Brick: frames at the game's width and 4:3, with fb0 set to that mode and
// the display engine scaling it to the panel, which cuts memory traffic. An H700: frames at the screen's own size
// (NextUI's mode: the RG40XXH's 640 x 480, the RG SP's 720 x 480), as Deadcast draws them there. NextUI's mode and
// page are restored at the end.
#pragma once
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanLoader.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <linux/fb.h>

class Panel : public VulkanScreen
{
public:
	// One on the screen, up to two waiting for their vblank (waitWritable), the rest being drawn: 4; on an H700 whose fb0
	// holds fewer than NextUI's two and four, as many as it holds, 3 at least (the pictures then borrow two of them).
	// Known once init has run.
	static constexpr uint32_t MaxPages = 4;
	// the Brick's rate while a game plays, in lines a frame and what that comes to (measured)
	static constexpr uint32_t GameLines = 788;
	static constexpr double GameHz = 59.926;

	~Panel() { term(); }
	// false, with the reason in error, without fb0 or its import
	// the Brick: fb0 at width x its 4:3 height, scaled by the display engine. An H700: the screen's own size, width unused
	bool init(VkDevice device, std::string& error, uint32_t width);
	void term();
	// the panel at the game's rate until term (matchedRate()): false, with the reason in the log, if it can't be
	bool matchRate();
	double matchedRate() const { return matched; }
	// the panel's own rate, if a run that crashed left it matched
	static void restoreLeftRate();

	// VulkanScreen
	uint32_t ImageCount() const override { return pages; }
	VkImage Image(uint32_t i) const override { return images[i]; }
	uint32_t Width() const override { return mode.xres; }
	uint32_t Height() const override { return mode.yres; }
	uint32_t Acquire() override;
	void Present(uint32_t image, VkQueue queue) override;

	float refreshRate() const { return refresh; }

	// the frame on the screen as RGB rows, read back from fb0
	bool readShown(std::vector<uint8_t>& rgb, int& width, int& height);

	// CPU-drawn pictures (the menu, the start page) between frames, at the panel's native size: fb0 in
	// NextUI's mode, two pages of their own after ours, written then shown in turn. endPictures restores
	// Deadstation's mode with its last frame (LastFrame), or with the next one (NextFrame, LastFrame without
	// one yet); Stay leaves the last picture up, in NextUI's page too (through the emulator's end).
	enum class After { LastFrame, NextFrame, Stay };
	bool beginPictures(int& width, int& height);
	void showPicture(const uint32_t *bgra);
	void endPictures(After after);

	// until every frame queued is shown
	void drain();

	// small pictures copied onto every frame once it is drawn, just before it is shown, at the bottom left: only their text's
	// pixels (not the colour Corner::Box), by the CPU into the page, so that the GPU's frame and its cost are untouched
	struct Corner
	{
		std::vector<uint32_t> pixels;	// BGRA, width x height
		int width = 0, height = 0;
		int bottom = 0;					// its bottom edge, up from the screen's
		static constexpr uint32_t Box = 0x202020;
	};
	void setCorners(std::vector<Corner> corners);
	// the frames shown since init
	uint64_t framesShown();
	// refreshes a frame stayed up for past its own (each pan waits for a refresh): frames held
	uint64_t framesHeld() const { return heldCount.load(std::memory_order_relaxed); }

private:
	bool rateChanged = false;		// matchRate changed the DSI's frame (the Brick)
	double matched = 0;				// the rate matchRate set
	// an H700: the LCD controller's timing registers matchRate changed, as found and as set
	struct RateReg
	{
		uint32_t offset;
		uint32_t found;
		uint32_t set;
	};
	std::vector<RateReg> rateRegs;
	void restoreRate();
	bool matchBrickRate();
	bool matchH700Rate();
	// fb0's size differs in NextUI's mode and Deadstation's (the Brick's): pictures need NextUI's
	bool sizeDiffers() const { return mode.xres != var.xres || mode.yres != var.yres; }
	void showLoop();
	void drawCorners(uint32_t page);
	void frameMode(uint32_t page);
	void pan(uint32_t page);
	void restoreMode();

	// before a frame is recorded into page: until it may be written (off the screen) and at most one frame waits to be shown
	void waitWritable(uint32_t page);
	// the GPU done with every frame queued for this page. This thread alone waits on their fences: the driver releases a fence's kernel handle as a wait on it ends, so two threads
	// ending their waits on one fence release it twice (PVRSRV_FENCE_SERVER already freed, in dmesg)
	void waitDrawn(uint32_t page);
	// the frame recorded into page, submitted with its fence: shown once the fence has signalled
	void queue(uint32_t page, VkFence fence);

	VkDevice device = VK_NULL_HANDLE;
	uint32_t pages = MaxPages;
	uint32_t nextPage = 0;
	VkFence fences[MaxPages] = {};
	int fd = -1;
	// fb0 mapped uncached, as the display reads it: write() and read() go through a cached kernel
	// mapping, which left parts of pictures stale on the screen
	uint8_t *mapped = nullptr;
	size_t mappedSize = 0;
	fb_var_screeninfo var{};		// as found: NextUI's mode and page
	fb_var_screeninfo mode{};		// Deadstation's
	uint32_t firstRow = 0;			// the first page's
	// from one page's first row to the next's: a page's height, more on an H700 where a page's bytes are not a multiple of the
	// alignment the driver binds images at (an RG SP's 720 x 480 lines: 512 rows)
	uint32_t pageRows = 0;
	uint32_t rowOf(uint32_t page) const { return firstRow + page * pageRows; }
	uint32_t lineLength = 0;		// fb0's, in bytes
	std::atomic<int> shownPage { -1 };	// the page panned to last
	uint32_t nativeLine = 0;		// fb0's line, in bytes, in NextUI's mode
	uint32_t pictureRows[2] = {};	// the two picture pages', in NextUI's mode (in Deadstation's when borrowed)
	uint32_t picturePage = 0;		// the one written next
	// an H700 whose fb0 holds too few pages for both: the pictures in two frame pages, not the one on the screen
	bool borrow = false;
	bool pictureNeedsMode = false;	// borrowed: fb0 still in NextUI's mode, Deadstation's with the first picture
	bool pictures = false;			// between beginPictures and endPictures
	bool pictureMode = false;		// fb0 in NextUI's mode for them
	std::atomic<bool> modeAtFrame { false };	// to Deadstation's mode with the next frame shown
	float refresh = 60.f;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	std::vector<VkImage> images;

	struct Frame
	{
		uint32_t page;
		VkFence fence;
	};
	std::thread thread;
	std::mutex mutex;
	std::condition_variable changed;
	std::deque<Frame> frames;		// queued, not shown yet
	uint64_t queuedCount = 0;
	uint64_t queuedFor[MaxPages] = {}, drawnFor[MaxPages] = {};
	uint64_t shownCount = 0;
	std::atomic<uint64_t> heldCount { 0 };
	bool stopping = false;
	std::mutex cornersMutex;
	struct CornerRun
	{
		size_t offset;		// in a page, in bytes
		uint32_t source;	// in cornerPixels
		uint32_t count;
	};
	std::vector<uint32_t> cornerPixels;
	std::vector<CornerRun> cornerRuns;
};
