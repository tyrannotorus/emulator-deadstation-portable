// From PPSSPP, changed for Deadstation Portable by tyrannotorus since 2026-11-07: https://github.com/tyrannotorus/emulator-deadstation-portable
// Changes: Copyright 2026 tyrannotorus
#include "Core/Config.h"
#include "Core/MemMap.h"
#include "Core/System.h"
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

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include <algorithm>
#include <cmath>
#include "GPU/Common/ShaderId.h"
#include <cstdlib>
#include <cstdio>
#include "ppsspp_config.h"
#include <functional>

#include "Common/GPU/Vulkan/VulkanRenderManager.h"

#include "Common/Log.h"

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Math3D.h"

#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanMemory.h"

#include "GPU/GPUCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Vulkan/DrawEngineVulkan.h"
#include "GPU/Vulkan/TextureCacheVulkan.h"
#include "GPU/Vulkan/ShaderManagerVulkan.h"
#include "GPU/Vulkan/PipelineManagerVulkan.h"
#include "GPU/Vulkan/FramebufferManagerVulkan.h"

using namespace PPSSPP_VK;

enum {
	TRANSFORMED_VERTEX_BUFFER_SIZE = VERTEX_BUFFER_MAX * sizeof(TransformedVertex)
};

DrawEngineVulkan::DrawEngineVulkan(Draw::DrawContext *draw)
	: draw_(draw) {
	decOptions_.expandAllWeightsToFloat = false;
	decOptions_.expand8BitNormalsToFloat = false;
}

// Does the draw leave depth and stencil exactly as they were?
static bool DrawKeepsDepthStencil() {
	if (gstate.isModeClear())
		return false;
	if (gstate.isDepthTestEnabled() && gstate.isDepthWriteEnabled())
		return false;
	if (gstate.isStencilTestEnabled() && (gstate.getStencilOpSFail() != GE_STENCILOP_KEEP || gstate.getStencilOpZFail() != GE_STENCILOP_KEEP || gstate.getStencilOpZPass() != GE_STENCILOP_KEEP))
		return false;
	return true;
}

void DrawEngineVulkan::InitDeviceObjects() {
	// All resources we need for PSP drawing. Usually only bindings 0 and 2-4 are populated.

	BindingType bindingTypes[VKRPipelineLayout::MAX_DESC_SET_BINDINGS] = {
		BindingType::COMBINED_IMAGE_SAMPLER,  // main
		BindingType::COMBINED_IMAGE_SAMPLER,  // framebuffer-read
		BindingType::COMBINED_IMAGE_SAMPLER,  // palette
		BindingType::UNIFORM_BUFFER_DYNAMIC_ALL,  // uniforms
		BindingType::UNIFORM_BUFFER_DYNAMIC_VERTEX,  // lights
		BindingType::UNIFORM_BUFFER_DYNAMIC_VERTEX,  // bones
		BindingType::STORAGE_BUFFER_VERTEX,  // tess
		BindingType::STORAGE_BUFFER_VERTEX,
		BindingType::STORAGE_BUFFER_VERTEX,
	};

	VulkanContext *vulkan = (VulkanContext *)draw_->GetNativeObject(Draw::NativeObject::CONTEXT);
	VkDevice device = vulkan->GetDevice();

	VulkanRenderManager *renderManager = (VulkanRenderManager *)draw_->GetNativeObject(Draw::NativeObject::RENDER_MANAGER);
	// Deadstation Portable: images and storage buffers pushed at each draw when the device has push descriptors (set 1 in the shaders)
	const bool push = vulkan->Extensions().KHR_push_descriptor;
	g_drawImageSet = push ? 1 : 0;
	pipelineLayout_ = renderManager->CreatePipelineLayout(bindingTypes, ARRAY_SIZE(bindingTypes), draw_->GetDeviceCaps().geometryShaderSupported, "drawengine_layout", push);

	pushUBO_ = (VulkanPushPool *)draw_->GetNativeObject(Draw::NativeObject::PUSH_POOL);
	pushVertex_ = new VulkanPushPool(vulkan, "pushVertex", 4 * 1024 * 1024, 256, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	pushIndex_ = new VulkanPushPool(vulkan, "pushIndex", 512 * 1024, 64, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

	VkSamplerCreateInfo samp{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	samp.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samp.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samp.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samp.magFilter = VK_FILTER_LINEAR;
	samp.minFilter = VK_FILTER_LINEAR;
	samp.maxLod = VK_LOD_CLAMP_NONE;  // recommended by best practices, has no effect since we don't use mipmaps.
	VkResult res = vkCreateSampler(device, &samp, nullptr, &samplerSecondaryLinear_);
	samp.magFilter = VK_FILTER_NEAREST;
	samp.minFilter = VK_FILTER_NEAREST;
	res = vkCreateSampler(device, &samp, nullptr, &samplerSecondaryNearest_);
	_dbg_assert_(VK_SUCCESS == res);
	res = vkCreateSampler(device, &samp, nullptr, &nullSampler_);
	_dbg_assert_(VK_SUCCESS == res);

	tessDataTransferVulkan = new TessellationDataTransferVulkan(vulkan);
	tessDataTransfer = tessDataTransferVulkan;

	draw_->SetInvalidationCallback(std::bind(&DrawEngineVulkan::Invalidate, this, std::placeholders::_1));
}

DrawEngineVulkan::~DrawEngineVulkan() {
	DestroyDeviceObjects();
}

void DrawEngineVulkan::DestroyDeviceObjects() {
	if (!draw_) {
		// We've already done this from LostDevice.
		return;
	}

	VulkanContext *vulkan = (VulkanContext *)draw_->GetNativeObject(Draw::NativeObject::CONTEXT);
	VulkanRenderManager *renderManager = (VulkanRenderManager *)draw_->GetNativeObject(Draw::NativeObject::RENDER_MANAGER);

	draw_->SetInvalidationCallback(InvalidationCallback());

	delete tessDataTransferVulkan;
	tessDataTransfer = nullptr;
	tessDataTransferVulkan = nullptr;

	pushUBO_ = nullptr;

	if (pushVertex_) {
		pushVertex_->Destroy();
		delete pushVertex_;
		pushVertex_ = nullptr;
	}
	if (pushIndex_) {
		pushIndex_->Destroy();
		delete pushIndex_;
		pushIndex_ = nullptr;
	}

	if (samplerSecondaryNearest_ != VK_NULL_HANDLE)
		vulkan->Delete().QueueDeleteSampler(samplerSecondaryNearest_);
	if (samplerSecondaryLinear_ != VK_NULL_HANDLE)
		vulkan->Delete().QueueDeleteSampler(samplerSecondaryLinear_);
	if (nullSampler_ != VK_NULL_HANDLE)
		vulkan->Delete().QueueDeleteSampler(nullSampler_);

	renderManager->DestroyPipelineLayout(pipelineLayout_);
}

void DrawEngineVulkan::DeviceLost() {
	DestroyDeviceObjects();
	DirtyAllUBOs();
	draw_ = nullptr;
}

void DrawEngineVulkan::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
	InitDeviceObjects();
}

void DrawEngineVulkan::BeginFrame() {
	DrawEngineCommon::BeginFrame();

	lastPipeline_ = nullptr;

	// These will be re-bound if needed, let's not let old bindings linger around too long.
	boundDepal_ = VK_NULL_HANDLE;
	boundSecondary_ = VK_NULL_HANDLE;

	// pushUBO is the thin3d push pool, don't need to BeginFrame again.
	pushVertex_->BeginFrame();
	pushIndex_->BeginFrame();

	tessDataTransferVulkan->SetPushPool(pushUBO_);

	DirtyAllUBOs();

	AssertEmpty();
}

void DrawEngineVulkan::EndFrame() {
	stats_.pushVertexSpaceUsed = (int)pushVertex_->GetUsedThisFrame();
	stats_.pushIndexSpaceUsed = (int)pushIndex_->GetUsedThisFrame();

	AssertEmpty();
}

void DrawEngineVulkan::DirtyAllUBOs() {
	baseUBOOffset = 0;
	lightUBOOffset = 0;
	boneUBOOffset = 0;
	baseBuf = VK_NULL_HANDLE;
	lightBuf = VK_NULL_HANDLE;
	boneBuf = VK_NULL_HANDLE;
	dirtyUniforms_ = DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS | DIRTY_BONE_UNIFORMS;
	imageView = VK_NULL_HANDLE;
	sampler = VK_NULL_HANDLE;
	gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
}

void DrawEngineVulkan::Invalidate(InvalidationCallbackFlags flags) {
	if (flags & InvalidationCallbackFlags::COMMAND_BUFFER_STATE) {
		// Nothing here anymore (removed the "frame descriptor set"
		// If we add back "seldomly-changing" descriptors, we might use this again.
	}
	if (flags & InvalidationCallbackFlags::RENDER_PASS_STATE) {
		// If have a new render pass, dirty our dynamic state so it gets re-set.
		//
		// Dirty everything that has dynamic state that will need re-recording.
		gstate_c.Dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		lastPipeline_ = nullptr;
	}
}

// God of War's effects, every frame: the scene is copied small into an effect buffer, the copy blended back over part of the scene, the buffer then
// overwritten from the scene and blurred, and that added to the scene. Each of those is a render pass of its own, and passes are what hurts on this
// hardware, however small: about 0.25 ms of the CPU's frame each. So the copy goes in the buffer's lower half, where what follows doesn't overwrite it,
// and the blend waits for the scene's last pass. What gets blurred is then the scene without the blend: a blur of nearly the same picture.
// Only once a frame has shown this is what's going on (the copy is only needed for the blend, and what follows overwrites it either way).
namespace {
struct EffectBlend {
	u32 buffer = 0, scene = 0;	// the last possible copy
	u32 knownBuffer = 0;
	u32 knownFlip = 0;
	int shiftY = 0;				// where this frame's copy went
	bool skipBlur = false;
	int copyShiftY = 0;			// where the last copy went
} effectBlend;
}

// The inline wrapper in the header checks for numDrawCalls_ == 0
// Deadstation Portable: a texture projected by the texture matrix from the model-space position, clamped in s or t: the
// fragment shader reads it at s = p.M0 / p.M2, t = p.M1 / p.M2 (M the texture matrix), clamped to [0.5 / w, 1 - 0.5 / w] (and
// h for t) in the texture's own texels. A triangle whose three corners have q = p.M2 > 0 and are all past the same clamped
// edge has every pixel past it too (s - edge * q has the corners' sign inside the triangle, q stays positive), so every pixel
// reads only that edge's texels. God of War projects its shadow pictures this way onto the ground and walls around each
// fighter: at 960x544, most of the GPU's frame went on triangles reading only the picture's empty border.
bool DrawEngineVulkan::projectedCullable() const {
	return !gstate.isModeThrough() && gstate.isTextureMapEnabled() && gstate.getUVGenMode() == GE_TEXMAP_TEXTURE_MATRIX
		&& gstate.getUVProjMode() == GE_PROJMAP_POSITION && (gstate.isTexCoordClampedS() || gstate.isTexCoordClampedT())
		&& gstate_c.submitType != SubmitType::HW_BEZIER && gstate_c.submitType != SubmitType::HW_SPLINE;
}

// The draw's positions as decoded are the game's own bytes: 32-bit floats (copied as they are), no morph, a decode from the start,
// none of it in VRAM (God of War rewrites vertices there while its lists run: positions read twice could differ).
bool DrawEngineVulkan::projPositionsInSource() const {
	if ((dec_->VertexType() & GE_VTYPE_POS_MASK) != GE_VTYPE_POS_FLOAT || dec_->morphcount != 1 || decodeVertsCounter_ != 0)
		return false;
	for (int j = 0; j < numDrawVerts_; j++) {
		if (Memory::IsVRAMAddress(Memory::GetAddressFromHostPointerUnchecked(drawVerts_[j].verts)))
			return false;
	}
	return true;
}

namespace {
struct ProjCorner { float c[4]; float u, v, q; };
}

// The pixels of one triangle that read more than the clamped edges, as the GPU places them: clipped to the s and t ranges and to
// w > 0, its corners projected, the box grown to them. False when it can't say (too many corners).
static bool ProjectedTriangleBox(const ProjCorner corners[3], bool clampS, bool clampT, float sLo, float sHi, float tLo, float tHi,
	const VkViewport &vp, float &minX, float &minY, float &maxX, float &maxY) {
	typedef ProjCorner V;
	V poly[12], next[12];
	int n = 3;
	memcpy(poly, corners, sizeof(V) * 3);
	// the planes, as linear functions of a corner: kept where >= 0
	for (int plane = 0; plane < 5 && n > 0; plane++) {
		if ((plane < 2 && !clampS) || (plane >= 2 && plane < 4 && !clampT))
			continue;
		auto f = [&](const V &a) {
			switch (plane) {
			case 0: return a.u - sLo * a.q;
			case 1: return sHi * a.q - a.u;
			case 2: return a.v - tLo * a.q;
			case 3: return tHi * a.q - a.v;
			default: return a.c[3] - 1e-5f;
			}
		};
		int m = 0;
		for (int k = 0; k < n; k++) {
			const V &a = poly[k], &b = poly[(k + 1) % n];
			const float fa = f(a), fb = f(b);
			if (fa >= 0.0f)
				next[m++] = a;
			if ((fa >= 0.0f) != (fb >= 0.0f)) {
				const float t = fa / (fa - fb);
				V x;
				for (int r = 0; r < 4; r++)
					x.c[r] = a.c[r] + (b.c[r] - a.c[r]) * t;
				x.u = a.u + (b.u - a.u) * t;
				x.v = a.v + (b.v - a.v) * t;
				x.q = a.q + (b.q - a.q) * t;
				next[m++] = x;
			}
			if (m >= 11)
				return false;
		}
		memcpy(poly, next, sizeof(V) * m);
		n = m;
	}
	for (int k = 0; k < n; k++) {
		const float x = vp.x + (poly[k].c[0] / poly[k].c[3] + 1.0f) * 0.5f * vp.width;
		const float y = vp.y + (poly[k].c[1] / poly[k].c[3] + 1.0f) * 0.5f * vp.height;
		minX = std::min(minX, x);
		maxX = std::max(maxX, x);
		minY = std::min(minY, y);
		maxY = std::max(maxY, y);
	}
	return true;
}

// Per vertex, for projectedCullFootprint: bits 0-3 the edges it is past for the cull (s low, s high, t low, t high; none if
// q <= 0), bits 4-9 the planes it is outside for the box (4-7 the clamped s and t ranges, 8 w <= 1e-5, 9 q <= 0).
enum : u16 { PROJ_PAST = 0xF, PROJ_OUTSIDE = 0x3F0, PROJ_Q_BEHIND = 0x200 };

#if PPSSPP_ARCH(ARM64_NEON)
// projectedCullFootprint's vertices four at a time, while one is left after them (each load takes 16 bytes from a position: the
// run's last vertex is left to the scalar loop, so no load reads past the run). Returns how many it did. The operations are
// the scalar loop's, as clang compiles it: the texture matrix as Vec3ByMatrix43 applies it (fmul, fadd: u = (m0 x + m3 y) +
// (m6 z + m9)), the cull's tests unfused, the clip position fused (c = fma(m8, z, fma(m0, x, m4 y)) + m12), the box's plane
// tests fused (fmsub / fnmsub, turned round), the screen position fma(size, (c / w + 1) * 0.5, origin). The matrices and limits
// sit four to a register and are used by lane (the same multiplies and fused multiply-adds as with each one in a register of
// its own, which spilled: 21 stack loads a group of four), and each lane's flags are shifted in one after another (no mask constants). S and T: the clamped
// axes (an axis not clamped has no tests and no bits).
template <bool S, bool T>
static int ProjectedVerts4(const u8 *src, int stride, int start, int count, const float *tm, const float *mvp,
	const float lim[4], const VkViewport &vp, u16 *flags, float (*uvqs)[3], float (*clip)[4], float (*screen)[2]) {
	const float32x4_t TM0 = vld1q_f32(tm), TM1 = vld1q_f32(tm + 4), TM2 = vld1q_f32(tm + 8);
	const float32x4_t P0 = vld1q_f32(mvp), P1 = vld1q_f32(mvp + 4), P2 = vld1q_f32(mvp + 8);
	const float32x4_t M12 = vdupq_n_f32(mvp[12]), M13 = vdupq_n_f32(mvp[13]), M14 = vdupq_n_f32(mvp[14]), M15 = vdupq_n_f32(mvp[15]);
	const float32x4_t L = vld1q_f32(lim);
	const float32x4_t WMIN = vdupq_n_f32(1e-5f);
	// The texture matrix's last column added as fma(1, m9, a): the product exact, one rounding, the same sum (any NaN still a
	// NaN, which no output reads), with m9-m11 lanes of a register rather than registers of their own (no spills). ONE is hidden
	// from the compiler, which would turn the fma back into an add of m9 on its own. (The clip's m12-m15 stay adds: an fma's
	// longer latency there delays the divides.)
	float32x4_t ONE = vdupq_n_f32(1.0f);
	__asm__("" : "+w"(ONE));
	const float vpk[4] = { vp.width, vp.height, 0.5f, 0.0f };
	const float32x4_t VPK = vld1q_f32(vpk), OX = vdupq_n_f32(vp.x), OY = vdupq_n_f32(vp.y);
	const uint32x4_t NONE = vdupq_n_u32(0), PASTBITS = vdupq_n_u32((u32)PROJ_PAST << 16);
	int k = 0;
	for (; k + 4 < count; k += 4) {
		const int i = start + k;
		const float32x4_t r0 = vld1q_f32((const float *)(src + (k + 0) * stride));
		const float32x4_t r1 = vld1q_f32((const float *)(src + (k + 1) * stride));
		const float32x4_t r2 = vld1q_f32((const float *)(src + (k + 2) * stride));
		const float32x4_t r3 = vld1q_f32((const float *)(src + (k + 3) * stride));
		const float32x4_t q0 = vtrn1q_f32(r0, r1), q1 = vtrn2q_f32(r0, r1), q2 = vtrn1q_f32(r2, r3), q3 = vtrn2q_f32(r2, r3);
		const float32x4_t x = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(q0), vreinterpretq_f64_f32(q2)));
		const float32x4_t y = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(q1), vreinterpretq_f64_f32(q3)));
		const float32x4_t z = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(q0), vreinterpretq_f64_f32(q2)));
		float32x4x3_t uvq;
		uvq.val[0] = vaddq_f32(vaddq_f32(vmulq_laneq_f32(x, TM0, 0), vmulq_laneq_f32(y, TM0, 3)), vfmaq_laneq_f32(vmulq_laneq_f32(z, TM1, 2), ONE, TM2, 1));
		uvq.val[1] = vaddq_f32(vaddq_f32(vmulq_laneq_f32(x, TM0, 1), vmulq_laneq_f32(y, TM1, 0)), vfmaq_laneq_f32(vmulq_laneq_f32(z, TM1, 3), ONE, TM2, 2));
		uvq.val[2] = vaddq_f32(vaddq_f32(vmulq_laneq_f32(x, TM0, 2), vmulq_laneq_f32(y, TM1, 1)), vfmaq_laneq_f32(vmulq_laneq_f32(z, TM2, 0), ONE, TM2, 3));
		vst3q_f32(uvqs[i], uvq);
		const float32x4_t u = uvq.val[0], v = uvq.val[1], q = uvq.val[2];
		float32x4x4_t c;
		c.val[0] = vaddq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(y, P1, 0), x, P0, 0), z, P2, 0), M12);
		c.val[1] = vaddq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(y, P1, 1), x, P0, 1), z, P2, 1), M13);
		c.val[2] = vaddq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(y, P1, 2), x, P0, 2), z, P2, 2), M14);
		c.val[3] = vaddq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(y, P1, 3), x, P0, 3), z, P2, 3), M15);
		vst4q_f32(clip[i], c);
		// the flags, highest first: shifted in at bits 25 down to 16, then narrowed (bits 9-0)
		uint32x4_t f = vshrq_n_u32(vclezq_f32(q), 6);                                   // 9: q <= 0
		f = vsriq_n_u32(f, vcltq_f32(c.val[3], WMIN), 7);                                // 8: w < 1e-5
		f = vsriq_n_u32(f, T ? vcgtzq_f32(vfmsq_laneq_f32(v, q, L, 3)) : NONE, 8);       // 7: v - tHi q > 0
		f = vsriq_n_u32(f, T ? vcltzq_f32(vfmsq_laneq_f32(v, q, L, 2)) : NONE, 9);       // 6: v - tLo q < 0
		f = vsriq_n_u32(f, S ? vcgtzq_f32(vfmsq_laneq_f32(u, q, L, 1)) : NONE, 10);      // 5: u - sHi q > 0
		f = vsriq_n_u32(f, S ? vcltzq_f32(vfmsq_laneq_f32(u, q, L, 0)) : NONE, 11);      // 4: u - sLo q < 0
		f = vsriq_n_u32(f, T ? vcgtq_f32(v, vmulq_laneq_f32(q, L, 3)) : NONE, 12);       // 3: v > tHi q
		f = vsriq_n_u32(f, T ? vcltq_f32(v, vmulq_laneq_f32(q, L, 2)) : NONE, 13);       // 2: v < tLo q
		f = vsriq_n_u32(f, S ? vcgtq_f32(u, vmulq_laneq_f32(q, L, 1)) : NONE, 14);       // 1: u > sHi q
		f = vsriq_n_u32(f, S ? vcltq_f32(u, vmulq_laneq_f32(q, L, 0)) : NONE, 15);       // 0: u < sLo q
		f = vbicq_u32(f, vbicq_u32(PASTBITS, vcgtzq_f32(q)));                            // bits 0-3 only where q > 0
		vst1_u16(flags + i, vshrn_n_u32(f, 16));
		// the screen position (read only where w > 1e-5: the other lanes' values are never used)
		float32x4x2_t xy;
		xy.val[0] = vfmaq_laneq_f32(OX, vmulq_laneq_f32(vaddq_f32(vdivq_f32(c.val[0], c.val[3]), ONE), VPK, 2), VPK, 0);
		xy.val[1] = vfmaq_laneq_f32(OY, vmulq_laneq_f32(vaddq_f32(vdivq_f32(c.val[1], c.val[3]), ONE), VPK, 2), VPK, 1);
		vst2q_f32(screen[i], xy);
	}
	return k;
}
#endif

// Deadstation Portable: a texture projected by the texture matrix from the model-space position, clamped in s or t (see
// projectedCullable): in one pass over the vertices and one over the triangles, the triangles whose every pixel reads only the
// texture's edge are dropped from decIndex_ (indexCount becomes what's left), and box is the screen box of the pixels of the
// rest that read more, as the GPU places them (the uploaded u_mvp and the draw's viewport). Returns false when it can't say
// where those are (a corner behind the projector): the triangles left are drawn without the box. The same operations as the two
// passes it replaces (cullProjected, then projectedFootprint, each in clang's order): the same triangles, the same box.
bool DrawEngineVulkan::projectedCullFootprint(int &indexCount, ScissorRect &box) {
	const DecVtxFormat &fmt = dec_->GetDecVtxFmt();
	const UB_VS_FS_Base &ub = shaderManager_->BaseUniforms();
	const VkViewport &vp = dynState_.viewport;
	const float sLo = 0.5f / (float)gstate.getTextureWidth(0), sHi = 1.0f - sLo;
	const float tLo = 0.5f / (float)gstate.getTextureHeight(0), tHi = 1.0f - tLo;
	const bool clampS = gstate.isTexCoordClampedS(), clampT = gstate.isTexCoordClampedT();
	// per vertex: its flags (PROJ_PAST, PROJ_OUTSIDE), texture coordinates, clip and screen positions
	alignas(16) static u16 flags[65536];
	alignas(16) static float uvqs[65536][3];
	alignas(16) static float clip[65536][4];
	alignas(16) static float screen[65536][2];
	const int verts = std::min(numDecodedVerts_, 65536);
	// The positions, in runs: the decoded vertices (decoded_), or the game's own float positions where Flush decoded straight into
	// the GPU's buffer (projFromSource_: the same bytes the decoder copies), a run per deferred draw
	struct Run { const u8 *src; int stride; int start; int count; };
	Run runs[MAX_DEFERRED_DRAW_VERTS + 1];
	int numRuns = 0;
	if (projFromSource_) {
		for (int j = 0; j < decodeVertsCounter_; j++) {
			const DeferredVerts &dv = drawVerts_[j];
			const int start = (int)drawVertexOffsets_[j] + dv.indexLowerBound;
			runs[numRuns++] = { (const u8 *)dv.verts + dv.indexLowerBound * dec_->VertexSize() + dec_->posoff, dec_->VertexSize(), start, dv.indexUpperBound - dv.indexLowerBound + 1 };
		}
	} else {
		runs[numRuns++] = { decoded_ + fmt.posoff, (int)fmt.stride, 0, verts };
	}
#if PPSSPP_ARCH(ARM64_NEON)
	const float lim[4] = { sLo, sHi, tLo, tHi };
	auto verts4 = clampS && clampT ? ProjectedVerts4<true, true> : clampS ? ProjectedVerts4<true, false> : ProjectedVerts4<false, true>;
#endif
	for (int r = 0; r < numRuns; r++) {
		const u8 *src = runs[r].src;
		const int stride = runs[r].stride;
		const int start = runs[r].start;
		const int count = std::min(runs[r].count, verts - start);
		int k = 0;
#if PPSSPP_ARCH(ARM64_NEON)
		k = verts4(src, stride, start, count, gstate.tgenMatrix, ub.mvp, lim, vp, flags, uvqs, clip, screen);
#endif
		for (; k < count; k++) {
			const int i = start + k;
			const float *p = (const float *)(src + k * stride);
			float *t = uvqs[i];
			Vec3ByMatrix43(t, p, gstate.tgenMatrix);
			u8 pb = 0;
			if (t[2] > 0.0f) {
				if (clampS) {
					pb |= t[0] < sLo * t[2] ? 1 : 0;
					pb |= t[0] > sHi * t[2] ? 2 : 0;
				}
				if (clampT) {
					pb |= t[1] < tLo * t[2] ? 4 : 0;
					pb |= t[1] > tHi * t[2] ? 8 : 0;
				}
			}
			float *c = clip[i];
			for (int row = 0; row < 4; row++)
				c[row] = fmaf(ub.mvp[8 + row], p[2], fmaf(ub.mvp[row], p[0], ub.mvp[4 + row] * p[1])) + ub.mvp[12 + row];
			u8 ob = 0;
			if (clampS) {
				ob |= fmaf(-sLo, t[2], t[0]) < 0.0f ? 1 : 0;
				ob |= fmaf(sHi, t[2], -t[0]) < 0.0f ? 2 : 0;
			}
			if (clampT) {
				ob |= fmaf(-tLo, t[2], t[1]) < 0.0f ? 4 : 0;
				ob |= fmaf(tHi, t[2], -t[1]) < 0.0f ? 8 : 0;
			}
			ob |= c[3] < 1e-5f ? 16 : 0;
			ob |= t[2] <= 0.0f ? 32 : 0;
			flags[i] = pb | (ob << 4);
			if ((ob & 16) == 0) {
				screen[i][0] = fmaf(vp.width, (c[0] / c[3] + 1.0f) * 0.5f, vp.x);
				screen[i][1] = fmaf(vp.height, (c[1] / c[3] + 1.0f) * 0.5f, vp.y);
			}
		}
	}
	// the triangles: dropped when all three corners are past one edge; the rest kept, and their pixels that read more boxed
	bool sayable = true;
	float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
#if PPSSPP_ARCH(ARM64_NEON)
	// x and y side by side, each lane as std::min / std::max: (s < min) ? s : min, (max < s) ? s : max, corner by corner
	float32x2_t mn = vdup_n_f32(1e30f), mx = vdup_n_f32(-1e30f);
#endif
	// the indices and their count in locals: stores through a u16 pointer could alias the member and the reference, which the
	// compiler would otherwise load again after each store
	u16 *const idx = decIndex_;
	const int numIndices = indexCount;
	int kept = 0;
	for (int i = 0; i + 2 < numIndices; i += 3) {
		const u16 ia = idx[i], ib = idx[i + 1], ic = idx[i + 2];
		if (ia >= verts || ib >= verts || ic >= verts) {
			idx[kept++] = ia;
			idx[kept++] = ib;
			idx[kept++] = ic;
			sayable = false;
			continue;
		}
		const u32 fa = flags[ia], fb = flags[ib], fc = flags[ic];
		const u32 all = fa & fb & fc, any = fa | fb | fc;
		if (all & PROJ_PAST)
			continue;
		idx[kept++] = ia;
		idx[kept++] = ib;
		idx[kept++] = ic;
		if (!sayable)
			continue;
		if (any & PROJ_Q_BEHIND) {
			sayable = false;
			continue;
		}
		// inside every plane: its corners as they are; all outside one plane: no pixels
		if ((any & PROJ_OUTSIDE) == 0) {
#if PPSSPP_ARCH(ARM64_NEON)
			for (const u16 corner : { ia, ib, ic }) {
				const float32x2_t s = vld1_f32(screen[corner]);
				mn = vbsl_f32(vclt_f32(s, mn), s, mn);
				mx = vbsl_f32(vclt_f32(mx, s), s, mx);
			}
#else
			for (const u16 corner : { ia, ib, ic }) {
				minX = std::min(minX, screen[corner][0]);
				maxX = std::max(maxX, screen[corner][0]);
				minY = std::min(minY, screen[corner][1]);
				maxY = std::max(maxY, screen[corner][1]);
			}
#endif
			continue;
		}
		if (all & PROJ_OUTSIDE)
			continue;
		ProjCorner corners[3];
		const u16 corner[3] = { ia, ib, ic };
		for (int k = 0; k < 3; k++) {
			memcpy(corners[k].c, clip[corner[k]], sizeof(corners[k].c));
			corners[k].u = uvqs[corner[k]][0];
			corners[k].v = uvqs[corner[k]][1];
			corners[k].q = uvqs[corner[k]][2];
		}
#if PPSSPP_ARCH(ARM64_NEON)
		minX = vget_lane_f32(mn, 0), minY = vget_lane_f32(mn, 1), maxX = vget_lane_f32(mx, 0), maxY = vget_lane_f32(mx, 1);
#endif
		if (!ProjectedTriangleBox(corners, clampS, clampT, sLo, sHi, tLo, tHi, vp, minX, minY, maxX, maxY))
			sayable = false;
#if PPSSPP_ARCH(ARM64_NEON)
		mn = vset_lane_f32(minY, vdup_n_f32(minX), 1);
		mx = vset_lane_f32(maxY, vdup_n_f32(maxX), 1);
#endif
	}
	indexCount = kept;
	if (!sayable)
		return false;
#if PPSSPP_ARCH(ARM64_NEON)
	minX = vget_lane_f32(mn, 0), minY = vget_lane_f32(mn, 1), maxX = vget_lane_f32(mx, 0), maxY = vget_lane_f32(mx, 1);
#endif
	const ScissorRect &cur = dynState_.scissor;
	int x1 = std::max((int)cur.x, (int)floorf(minX) - 2), y1 = std::max((int)cur.y, (int)floorf(minY) - 2);
	int x2 = std::min((int)cur.x + (int)cur.width, (int)ceilf(maxX) + 2), y2 = std::min((int)cur.y + (int)cur.height, (int)ceilf(maxY) + 2);
	if (x2 <= x1 || y2 <= y1)
		x1 = y1 = x2 = y2 = 0;
	box.x = x1;
	box.y = y1;
	box.width = x2 - x1;
	box.height = y2 - y1;
	return true;
}

void DrawEngineVulkan::Flush() {
	if (!numDrawVerts_) {
		return;
	}
	VulkanRenderManager *renderManager = (VulkanRenderManager *)draw_->GetNativeObject(Draw::NativeObject::RENDER_MANAGER);

	struct EffectCopyEnd {
		bool active = false;
		~EffectCopyEnd() {
			if (active)
				gstate_c.SetCurRTOffset(gstate_c.curRTOffsetX, 0);
		}
	} effectCopyEnd;
	bool effectDeferrable = false, effectCopy = false;
	gstate_c.framebufferTextureShiftY = 0;
	if (PSP_CoreParameter().compat.flags().DeferEffectBlend && gstate.isModeThrough() && gstate.isTextureMapEnabled() && !gstate.isModeClear() && gstate.FrameBufFormat() == GE_FORMAT_8888) {
		const u32 target = gstate.getFrameBufRawAddress() & 0x00FFFFFF;
		const u32 texture = gstate.getTextureAddress(0) & 0x00FFFFFF;
		const bool isVram = Memory::IsVRAMAddress(gstate.getTextureAddress(0));
		const bool blends = gstate.isAlphaBlendEnabled(), stencils = gstate.isStencilTestEnabled();
		// Deadstation Portable: Motion Blur off (God of War's own option, settings.cpp): once the effect is known (below), none of it is
		// drawn: the copies and the blur into its buffer, and its blends back over the scene. The shadows then draw every frame.
		if (!g_Config.bMotionBlur && effectBlend.knownBuffer != 0 && (u32)gpuStats.numFlips - effectBlend.knownFlip <= 2) {
			const bool intoBuffer = target >= effectBlend.knownBuffer && target < effectBlend.knownBuffer + 0x800;
			const bool fromBuffer = !intoBuffer && isVram && blends && texture >= effectBlend.knownBuffer && texture < effectBlend.knownBuffer + 0x800;
			if (intoBuffer || fromBuffer) {
				// still known while it is skipped
				if (fromBuffer)
					effectBlend.knownFlip = gpuStats.numFlips;
				gstate_c.effectSkipOffscreen = false;
				ResetAfterDraw();
				return;
			}
		}
		// At 60, the blur takes its turn every other frame: the result stays in the buffer, it's a soft glow at the game's own 30 a second, and it's
		// 2.5 fps in a fight. Decided at the copy, once a frame, so a frame never gets half of it.
		// All of this only while the game is doing this: anything else it draws to that buffer gets drawn.
		if (g_Config.iGodOfWarFrameRate == 60 && effectBlend.knownBuffer != 0 && (u32)gpuStats.numFlips - effectBlend.knownFlip <= 2 && target >= effectBlend.knownBuffer && target < effectBlend.knownBuffer + 0x800) {
			if (target == effectBlend.knownBuffer && !blends) {
				// Next frame's small off-screen pictures, the shadows, come before its copy: they take turns with the blur, so no frame has both.
				// Four passes on every other frame, and half a millisecond of the CPU's frame.
				gstate_c.effectSkipOffscreen = !effectBlend.skipBlur && gstate_c.effectSceneB != 0;
				gstate_c.effectBuffer = effectBlend.knownBuffer;
				gstate_c.effectFlip = (u32)gpuStats.numFlips;
				if (texture != gstate_c.effectSceneA) {
					gstate_c.effectSceneB = gstate_c.effectSceneA;
					gstate_c.effectSceneA = texture;
				}
				effectBlend.skipBlur = !effectBlend.skipBlur;
			} else if (effectBlend.skipBlur) {
				ResetAfterDraw();
				return;
			}
		}
		if (isVram && !blends && !stencils && target != texture) {
			effectBlend.buffer = target;
			effectBlend.scene = texture;
			effectBlend.shiftY = 0;
			effectCopy = target == effectBlend.knownBuffer && (u32)gpuStats.numFlips - effectBlend.knownFlip <= 2;
			// The copy too: nothing reads the scene then until it's finished, so its passes become one. It's a blur, a frame older at worst.
			if (effectCopy && effectBlend.skipBlur && effectBlend.copyShiftY != 0) {
				effectBlend.shiftY = effectBlend.copyShiftY;
				ResetAfterDraw();
				return;
			}
		} else if (isVram && blends && stencils && target == effectBlend.scene && texture == effectBlend.buffer) {
			effectBlend.knownBuffer = effectBlend.buffer;
			effectBlend.knownFlip = gpuStats.numFlips;
			if (effectBlend.shiftY != 0) {
				gstate_c.framebufferTextureShiftY = effectBlend.shiftY;
				effectDeferrable = true;
			}
		}
	}

	renderManager->AssertInRenderPass();

	if (!gstate.isModeThrough())
		framebufferManager_->NoteDrawReach(gstate.getScissorX2() + 1 + std::max(gstate_c.curRTOffsetX, 0), gstate.getScissorY2() + 1 + std::max(gstate_c.curRTOffsetY, 0));

	if ((gstate.isDepthTestEnabled() && gstate.getDepthTestFunction() != GE_COMP_ALWAYS) || (gstate.isStencilTestEnabled() && gstate.getStencilTestFunction() != GE_COMP_ALWAYS))
		renderManager->NoteDepthStencilRead();
	if (gstate.isModeClear() ? gstate.isClearModeDepthMask() : (gstate.isDepthTestEnabled() && (gstate.getDepthTestFunction() != GE_COMP_ALWAYS || gstate.isDepthWriteEnabled())))
		renderManager->NoteDepthUsed();


	bool tess = gstate_c.submitType == SubmitType::HW_BEZIER || gstate_c.submitType == SubmitType::HW_SPLINE;

	bool textureNeedsApply = false;
	if (gstate_c.IsDirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate.isModeClear() && gstate.isTextureMapEnabled()) {
		textureCache_->SetTexture();
		gstate_c.Clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		// NOTE: After this is set, we MUST call ApplyTexture before returning.
		textureNeedsApply = true;
	} else if (gstate.getTextureAddress(0) == (gstate.getFrameBufRawAddress() | 0x04000000)) {
		// This catches the case of clearing a texture.
		gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
	}

	GEPrimitiveType prim = prevPrim_;

	// Always use software for flat shading to fix the provoking index
	// if the provoking vertex extension is not available.
	bool provokingVertexOk = (tess || gstate.getShadeMode() != GE_SHADE_FLAT);
	if (renderManager->GetVulkanContext()->GetDeviceFeatures().enabled.provokingVertex.provokingVertexLast) {
		provokingVertexOk = true;
	}
	bool useHWTransform = CanUseHardwareTransform(prim) && provokingVertexOk;

	// The optimization to avoid indexing isn't really worth it on Vulkan since it means creating more pipelines.
	// This could be avoided with the new dynamic state extensions, but not available enough on mobile.
	const bool forceIndexed = draw_->GetDeviceCaps().verySlowShaderCompiler;

	if (useHWTransform) {
		uint32_t vbOffset;

		VkBuffer vbuf = VK_NULL_HANDLE;
		// Projected texture, clamped: triangles whose every pixel reads only the texture's edge culled, the rest drawn
		// within the screen box of what reads more (projectedCullFootprint). Decoded where the CPU reads back fast.
		const bool projCull = projectedCullable();
		projFromSource_ = false;
		if (applySkinInDecode_ && (lastVType_ & GE_VTYPE_WEIGHT_MASK)) {
			// If software skinning, we're predecoding into "decoded". So make sure we're done, then push that content.
			DecodeVerts(dec_, decoded_);
			VkDeviceSize size = numDecodedVerts_ * dec_->GetDecVtxFmt().stride;
			u8 *dest = (u8 *)pushVertex_->Allocate(size, 4, &vbuf, &vbOffset);
			memcpy(dest, decoded_, size);
		} else {
			// Figure out how much pushbuffer space we need to allocate.
			int vertsToDecode = ComputeNumVertsToDecode();
			// Decode directly into the pushbuffer
			u8 *dest = pushVertex_->Allocate(vertsToDecode * dec_->GetDecVtxFmt().stride, 4, &vbuf, &vbOffset);
			// Deadstation Portable: float positions are copied by the decoder as they are, so the cull can read the game's own: decoded
			// straight into the GPU's buffer then, no copy (God of War: ~860 KB a vblank, ~4% of its GE thread)
			projFromSource_ = projCull && projPositionsInSource();
			if (projCull && !projFromSource_) {
				DecodeVerts(dec_, decoded_);
				memcpy(dest, decoded_, numDecodedVerts_ * dec_->GetDecVtxFmt().stride);
			} else {
				DecodeVerts(dec_, dest);
			}
		}

		int vertexCount;
		int maxIndex;
		bool useElements;
		DecodeIndsAndGetData(&prim, &vertexCount, &maxIndex, &useElements, false);

		bool hasColor = (lastVType_ & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate.isModeThrough()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate.getMaterialAmbientA() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate.getMaterialAmbientA() == 255) && (!gstate.isLightingEnabled() || gstate.getAmbientA() == 255);
		}
		// Deadstation Portable: whether an alpha test can fail follows the vertices' alpha (IsAlphaTestTriviallyTrue): a new
		// shader when it changes under the test
		gstate_c.vertexMinAlpha = VertexMinAlpha();
		if (gstate_c.vertexMinAlpha != lastVertexMinAlpha_) {
			lastVertexMinAlpha_ = gstate_c.vertexMinAlpha;
			if (gstate.isAlphaTestEnabled())
				gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
		}

		if (textureNeedsApply) {
			textureCache_->ApplyTexture();
			textureCache_->GetVulkanHandles(imageView, sampler);
			if (imageView == VK_NULL_HANDLE)
				imageView = (VkImageView)draw_->GetNativeObject(gstate_c.textureIsArray ? Draw::NativeObject::NULL_IMAGEVIEW_ARRAY : Draw::NativeObject::NULL_IMAGEVIEW);
			if (sampler == VK_NULL_HANDLE)
				sampler = nullSampler_;
		}

		if (!lastPipeline_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_GEOMETRYSHADER_STATE) || prim != lastPrim_) {
			if (prim != lastPrim_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE)) {
				ConvertStateToVulkanKey(*framebufferManager_, shaderManager_, prim, pipelineKey_, dynState_);
			}

			VulkanVertexShader *vshader = nullptr;
			VulkanFragmentShader *fshader = nullptr;
			VulkanGeometryShader *gshader = nullptr;

			shaderManager_->GetShaders(prim, dec_->VertexType(), &vshader, &fshader, &gshader, pipelineState_, true, useHWTessellation_, decOptions_.expandAllWeightsToFloat, applySkinInDecode_);
			_dbg_assert_msg_(vshader->UseHWTransform(), "Bad vshader");
			VulkanPipeline *pipeline = pipelineManager_->GetOrCreatePipeline(renderManager, pipelineLayout_, pipelineKey_, &dec_->decFmt, vshader, fshader, gshader, true, 0, framebufferManager_->GetMSAALevel(), false);
			if (!pipeline || !pipeline->pipeline) {
				// Already logged, let's bail out.
				ResetAfterDraw();
				return;
			}
			BindShaderBlendTex();  // This might cause copies so important to do before BindPipeline.

			if (!renderManager->BindPipeline(pipeline->pipeline, pipeline->pipelineFlags, pipelineLayout_)) {
				renderManager->ReportBadStateForDraw();
				ResetAfterDraw();
				return;
			}
			if (pipeline != lastPipeline_) {
				if (lastPipeline_ && !(lastPipeline_->UsesBlendConstant() && pipeline->UsesBlendConstant())) {
					gstate_c.Dirty(DIRTY_BLEND_STATE);
				}
				lastPipeline_ = pipeline;
			}
			ApplyDrawStateLate(renderManager, false, 0, pipeline->UsesBlendConstant());
			gstate_c.Clean(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
			gstate_c.Dirty(dirtyRequiresRecheck_);
			dirtyRequiresRecheck_ = 0;
			lastPipeline_ = pipeline;
		}
		lastPrim_ = prim;

		dirtyUniforms_ |= shaderManager_->UpdateUniforms(framebufferManager_->UseBufferedRendering());
		UpdateUBOs();

		int descCount = 6;
		if (tess)
			descCount = 9;
		int descSetIndex;
		PackedDescriptor *descriptors = renderManager->PushDescriptorSet(descCount, &descSetIndex);
		descriptors[0].image.view = imageView;
		descriptors[0].image.sampler = sampler;

		descriptors[1].image.view = boundSecondary_;
		descriptors[1].image.sampler = samplerSecondaryNearest_;

		descriptors[2].image.view = boundDepal_;
		descriptors[2].image.sampler = (boundDepal_ && boundDepalSmoothed_) ? samplerSecondaryLinear_ : samplerSecondaryNearest_;

		descriptors[3].buffer.buffer = baseBuf;
		descriptors[3].buffer.range = sizeof(UB_VS_FS_Base);
		descriptors[3].buffer.offset = 0;

		descriptors[4].buffer.buffer = lightBuf;
		descriptors[4].buffer.range = sizeof(UB_VS_Lights);
		descriptors[4].buffer.offset = 0;

		descriptors[5].buffer.buffer = boneBuf;
		descriptors[5].buffer.range = sizeof(UB_VS_Bones);
		descriptors[5].buffer.offset = 0;
		if (tess) {
			const VkDescriptorBufferInfo *bufInfo = tessDataTransferVulkan->GetBufferInfo();
			for (int j = 0; j < 3; j++) {
				descriptors[j + 6].buffer.buffer = bufInfo[j].buffer;
				descriptors[j + 6].buffer.range = bufInfo[j].range;
				descriptors[j + 6].buffer.offset = bufInfo[j].offset;
			}
		}
		// TODO: Can we avoid binding all three when not needed? Same below for hardware transform.
		// Think this will require different descriptor set layouts.
		const uint32_t dynamicUBOOffsets[3] = {
			baseUBOOffset, lightUBOOffset, boneUBOOffset,
		};
		bool footprint = false;
		if (projCull && useElements && prim == GE_PRIM_TRIANGLES && vertexCount > 0) {
			ScissorRect box;
			footprint = projectedCullFootprint(vertexCount, box);
			if (footprint && box.width == 0)
				vertexCount = 0;
			else if (footprint)
				renderManager->SetScissor(box.x, box.y, box.width, box.height);
		}
		if (vertexCount == 0) {
			// every triangle culled
		} else if (useElements) {
			VkBuffer ibuf;
			u32 ibOffset = (uint32_t)pushIndex_->Push(decIndex_, sizeof(uint16_t) * vertexCount, 4, &ibuf);
			renderManager->DrawIndexed(descSetIndex, ARRAY_SIZE(dynamicUBOOffsets), dynamicUBOOffsets, vbuf, vbOffset, ibuf, ibOffset, vertexCount, 1);
		} else {
			renderManager->Draw(descSetIndex, ARRAY_SIZE(dynamicUBOOffsets), dynamicUBOOffsets, vbuf, vbOffset, vertexCount);
		}
		if (footprint)
			renderManager->SetScissor(dynState_.scissor.x, dynState_.scissor.y, dynState_.scissor.width, dynState_.scissor.height);
		if (DrawKeepsDepthStencil())
			renderManager->NoteDrawKeptDepthStencil();
		if (useDepthRaster_) {
			DepthRasterSubmitRaw(prim, dec_, dec_->VertexType(), vertexCount);
		}
	} else {
		const VertexDecoder *swDec = dec_;
		if (swDec->nweights != 0) {
			u32 withSkinning = lastVType_ | (1 << 26);
			if (withSkinning != lastVType_) {
				swDec = GetVertexDecoder(withSkinning);
			}
		}
		int prevDecodedVerts = numDecodedVerts_;

		DecodeVerts(swDec, decoded_);
		int vertexCount = DecodeInds();

		bool hasColor = (lastVType_ & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate.isModeThrough()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate.getMaterialAmbientA() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate.getMaterialAmbientA() == 255) && (!gstate.isLightingEnabled() || gstate.getAmbientA() == 255);
		}
		// Deadstation Portable: whether an alpha test can fail follows the vertices' alpha (IsAlphaTestTriviallyTrue): a new
		// shader when it changes under the test
		gstate_c.vertexMinAlpha = VertexMinAlpha();
		if (gstate_c.vertexMinAlpha != lastVertexMinAlpha_) {
			lastVertexMinAlpha_ = gstate_c.vertexMinAlpha;
			if (gstate.isAlphaTestEnabled())
				gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
		}

		gpuStats.numUncachedVertsDrawn += vertexCount;
		prim = IndexGenerator::GeneralPrim((GEPrimitiveType)drawInds_[0].prim);

		// At this point, the output is always an index triangle/line/point list, no strips/fans.

		u16 *inds = decIndex_;
		SoftwareTransformResult result{};
		SoftwareTransformParams params{};
		params.decoded = decoded_;
		params.transformed = transformed_;
		params.transformedExpanded = transformedExpanded_;
		params.fbman = framebufferManager_;
		params.texCache = textureCache_;
		// In Vulkan, we have to force drawing of primitives if !framebufferManager_->UseBufferedRendering() because Vulkan clears
		// do not respect scissor rects.
		params.allowClear = framebufferManager_->UseBufferedRendering();
		params.allowSeparateAlphaClear = false;

		if (gstate.getShadeMode() == GE_SHADE_FLAT) {
			if (!renderManager->GetVulkanContext()->GetDeviceFeatures().enabled.provokingVertex.provokingVertexLast) {
				// If we can't have the hardware do it, we need to rotate the index buffer to simulate a different provoking vertex.
				// We do this before line expansion etc.
				IndexBufferProvokingLastToFirst(prim, inds, vertexCount);
			}
		}
		params.flippedY = true;
		params.usesHalfZ = true;

		// We need to update the viewport early because it's checked for flipping in SoftwareTransform.
		// We don't have a "DrawStateEarly" in vulkan, so...
		// TODO: Probably should eventually refactor this and feed the vp size into SoftwareTransform directly (Unknown's idea).
		if (gstate_c.IsDirty(DIRTY_VIEWPORTSCISSOR_STATE)) {
			ViewportAndScissor vpAndScissor;
			ConvertViewportAndScissor(
				framebufferManager_->UseBufferedRendering(),
				framebufferManager_->GetRenderWidth(), framebufferManager_->GetRenderHeight(),
				framebufferManager_->GetTargetBufferWidth(), framebufferManager_->GetTargetBufferHeight(),
				vpAndScissor);
			UpdateCachedViewportState(vpAndScissor);
		}

		// At this point, rect and line primitives are still preserved as such. So, it's the best time to do software depth raster.
		// We could piggyback on the viewport transform below, but it gets complicated since it's different per-backend. Which we really
		// should clean up one day...
		if (useDepthRaster_) {
			DepthRasterPredecoded(prim, decoded_, numDecodedVerts_, swDec, vertexCount);
		}

		SoftwareTransform swTransform(params);

		const Lin::Vec3 trans(gstate_c.vpXOffset, gstate_c.vpYOffset, gstate_c.vpZOffset * 0.5f + 0.5f);
		const Lin::Vec3 scale(gstate_c.vpWidthScale, gstate_c.vpHeightScale, gstate_c.vpDepthScale * 0.5f);
		swTransform.SetProjMatrix(gstate.projMatrix, gstate_c.vpWidth < 0, gstate_c.vpHeight < 0, trans, scale);

		swTransform.Transform(prim, swDec->VertexType(), swDec->GetDecVtxFmt(), numDecodedVerts_, &result);

		// Non-zero depth clears are unusual, but some drivers don't match drawn depth values to cleared values.
		// Games sometimes expect exact matches (see #12626, for example) for equal comparisons.
		if (result.action == SW_CLEAR && everUsedEqualDepth_ && gstate.isClearModeDepthMask() && result.depth > 0.0f && result.depth < 1.0f)
			result.action = SW_NOT_READY;

		if (result.action == SW_NOT_READY) {
			// decIndex_ here is always equal to inds currently, but it may not be in the future.
			swTransform.BuildDrawingParams(prim, vertexCount, swDec->VertexType(), inds, RemainingIndices(inds), numDecodedVerts_, VERTEX_BUFFER_MAX, &result);
		}

		if (result.setSafeSize)
			framebufferManager_->SetSafeSize(result.safeWidth, result.safeHeight);

		// Only here, where we know whether to clear or to draw primitives, should we actually set the current framebuffer! Because that gives use the opportunity
		// to use a "pre-clear" render pass, for high efficiency on tilers.
		if (result.action == SW_DRAW_INDEXED) {
			// A 2D draw's own bounds: what it can touch, here and for the render pass's area (VulkanRenderManager::SetDrawBounds).
			const bool boundsKnown = gstate.isModeThrough() && numDecodedVerts_ <= 4096 && gstate_c.curRTWidth > 0 && gstate_c.curRTHeight > 0;
			float boundsMinX = 1e30f, boundsMinY = 1e30f, boundsMaxX = -1e30f, boundsMaxY = -1e30f;
			if (boundsKnown) {
				for (int i = 0; i < numDecodedVerts_; i++) {
					const TransformedVertex &v = result.drawBuffer[i];
					boundsMinX = std::min(boundsMinX, v.x);
					boundsMaxX = std::max(boundsMaxX, v.x);
					boundsMinY = std::min(boundsMinY, v.y);
					boundsMaxY = std::max(boundsMaxY, v.y);
				}
			}
			// The copy fits in the upper half of the buffer: it goes in the lower.
			if (effectCopy && boundsKnown && boundsMinY >= 0.0f && ceilf(boundsMaxY) * 2 <= gstate_c.curRTHeight) {
				effectBlend.shiftY = (int)ceilf(boundsMaxY);
				effectBlend.copyShiftY = effectBlend.shiftY;
				gstate_c.SetCurRTOffset(gstate_c.curRTOffsetX, effectBlend.shiftY);
				effectCopyEnd.active = true;
			}
			if (boundsKnown) {
				framebufferManager_->NoteDrawReach(std::min((int)ceilf(boundsMaxX), gstate.getScissorX2() + 1) + std::max(gstate_c.curRTOffsetX, 0), std::min((int)ceilf(boundsMaxY), gstate.getScissorY2() + 1) + std::max(gstate_c.curRTOffsetY, 0));
			} else {
				framebufferManager_->NoteDrawReach(gstate.getScissorX2() + 1 + std::max(gstate_c.curRTOffsetX, 0), gstate.getScissorY2() + 1 + std::max(gstate_c.curRTOffsetY, 0));
			}
			if (textureNeedsApply) {
				gstate_c.pixelMapped = result.pixelMapped;
				gstate_c.dstSquared = false;
				if (boundsKnown)
					framebufferManager_->SetDrawRect((int)floorf(boundsMinX) + gstate_c.curRTOffsetX, (int)floorf(boundsMinY) + std::max(gstate_c.curRTOffsetY, 0), (int)ceilf(boundsMaxX) + gstate_c.curRTOffsetX, (int)ceilf(boundsMaxY) + std::max(gstate_c.curRTOffsetY, 0));
				textureCache_->ApplyTexture();
				framebufferManager_->ForgetDrawRect();
				gstate_c.pixelMapped = false;
				textureCache_->GetVulkanHandles(imageView, sampler);
				if (imageView == VK_NULL_HANDLE)
					imageView = (VkImageView)draw_->GetNativeObject(gstate_c.textureIsArray ? Draw::NativeObject::NULL_IMAGEVIEW_ARRAY : Draw::NativeObject::NULL_IMAGEVIEW);
				if (sampler == VK_NULL_HANDLE)
					sampler = nullSampler_;
				if (gstate_c.dstSquared) {
					gstate_c.Dirty(DIRTY_BLEND_STATE);
				}
			}
			// A framebuffer texture read through a clamp in the shader is a dependent read, for every pixel of the screen-sized draws of a
			// game's effects. A 2D draw's UVs are known: if they can't reach past the rectangle, the sampler's own clamp does as well.
			bool clampDropped = false;
			if (gstate.isModeThrough() && gstate_c.needShaderTexClamp && gstate_c.textureIsFramebuffer && gstate.isTexCoordClampedS() && gstate.isTexCoordClampedT() && gstate_c.shaderDepalMode == ShaderDepalMode::OFF && numDecodedVerts_ <= 4096) {
				const float imgW = (float)gstate_c.curTextureWidth, imgH = (float)gstate_c.curTextureHeight;
				const float xo = (float)gstate_c.curTextureXOffset, yo = (float)gstate_c.curTextureYOffset;
				const float tw = (float)gstate.getTextureWidth(0), th = (float)gstate.getTextureHeight(0);
				float minU = 1e30f, minV = 1e30f, maxU = -1e30f, maxV = -1e30f;
				for (int i = 0; i < numDecodedVerts_; i++) {
					const TransformedVertex &v = result.drawBuffer[i];
					minU = std::min(minU, v.u);
					maxU = std::max(maxU, v.u);
					minV = std::min(minV, v.v);
					maxV = std::max(maxV, v.v);
				}
				const bool leftOk = xo <= 0.0f || minU * imgW >= 0.5f;
				const bool rightOk = xo + tw >= imgW || maxU * imgW <= tw - 0.5f;
				const bool topOk = yo <= 0.0f || minV * imgH >= 0.5f;
				const bool bottomOk = yo + th >= imgH || maxV * imgH <= th - 0.5f;
				if (leftOk && rightOk && topOk && bottomOk && xo >= 0.0f && yo >= 0.0f) {
					const float du = xo / imgW, dv = yo / imgH;
					for (int i = 0; i < numDecodedVerts_; i++) {
						result.drawBuffer[i].u += du;
						result.drawBuffer[i].v += dv;
					}
					gstate_c.SetNeedShaderTexclamp(false);
					clampDropped = true;
				}
			}

			if (!lastPipeline_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_GEOMETRYSHADER_STATE) || prim != lastPrim_) {
				if (prim != lastPrim_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE)) {
					ConvertStateToVulkanKey(*framebufferManager_, shaderManager_, prim, pipelineKey_, dynState_);
				}

				VulkanVertexShader *vshader = nullptr;
				VulkanFragmentShader *fshader = nullptr;
				VulkanGeometryShader *gshader = nullptr;

				shaderManager_->GetShaders(prim, swDec->VertexType(), &vshader, &fshader, &gshader, pipelineState_, false, false, decOptions_.expandAllWeightsToFloat, true);
				_dbg_assert_msg_(!vshader->UseHWTransform(), "Bad vshader");
				VulkanPipeline *pipeline = pipelineManager_->GetOrCreatePipeline(renderManager, pipelineLayout_, pipelineKey_, &swDec->decFmt, vshader, fshader, gshader, false, 0, framebufferManager_->GetMSAALevel(), false);
				if (!pipeline || !pipeline->pipeline) {
					// Already logged, let's bail out.
					ResetAfterDraw();
					return;
				}
				BindShaderBlendTex();  // This might cause copies so super important to do before BindPipeline.

				if (!renderManager->BindPipeline(pipeline->pipeline, pipeline->pipelineFlags, pipelineLayout_)) {
					renderManager->ReportBadStateForDraw();
					ResetAfterDraw();
					return;
				}
				if (pipeline != lastPipeline_) {
					if (lastPipeline_ && !lastPipeline_->UsesBlendConstant() && pipeline->UsesBlendConstant()) {
						gstate_c.Dirty(DIRTY_BLEND_STATE);
					}
					lastPipeline_ = pipeline;
				}
				ApplyDrawStateLate(renderManager, result.setStencil, result.stencilValue, pipeline->UsesBlendConstant());
				gstate_c.Clean(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
				gstate_c.Dirty(dirtyRequiresRecheck_);
				dirtyRequiresRecheck_ = 0;
				lastPipeline_ = pipeline;
			}

			lastPrim_ = prim;

			dirtyUniforms_ |= shaderManager_->UpdateUniforms(framebufferManager_->UseBufferedRendering());

			// Even if the first draw is through-mode, make sure we at least have one copy of these uniforms buffered
			UpdateUBOs();

			int descCount = 6;
			int descSetIndex;
			PackedDescriptor *descriptors = renderManager->PushDescriptorSet(descCount, &descSetIndex);
			descriptors[0].image.view = imageView;
			descriptors[0].image.sampler = sampler;
			descriptors[1].image.view = boundSecondary_;
			descriptors[1].image.sampler = samplerSecondaryNearest_;
			descriptors[2].image.view = boundDepal_;
			descriptors[2].image.sampler = (boundDepal_ && boundDepalSmoothed_) ? samplerSecondaryLinear_ : samplerSecondaryNearest_;
			descriptors[3].buffer.buffer = baseBuf;
			descriptors[3].buffer.range = sizeof(UB_VS_FS_Base);
			descriptors[3].buffer.offset = 0;
			descriptors[4].buffer.buffer = lightBuf;
			descriptors[4].buffer.range = sizeof(UB_VS_Lights);
			descriptors[4].buffer.offset = 0;
			descriptors[5].buffer.buffer = boneBuf;
			descriptors[5].buffer.range = sizeof(UB_VS_Bones);
			descriptors[5].buffer.offset = 0;

			const uint32_t dynamicUBOOffsets[3] = {
				baseUBOOffset, lightUBOOffset, boneUBOOffset,
			};


			if (boundsKnown) {
				const float minX = boundsMinX, minY = boundsMinY, maxX = boundsMaxX, maxY = boundsMaxY;
				const VkViewport &vp = dynState_.viewport;
				const float sx = vp.width / gstate_c.curRTWidth, sy = vp.height / gstate_c.curRTHeight;
				const int x1 = (int)floorf(vp.x + minX * sx), y1 = (int)floorf(vp.y + minY * sy), x2 = (int)ceilf(vp.x + maxX * sx), y2 = (int)ceilf(vp.y + maxY * sy);
				renderManager->SetDrawBounds(x1, y1, x2, y2);
				// A leading draw that replaces all it covers, with triangles that fill the rectangle: nothing that was there is ever seen
				// (VulkanRenderManager::NoteOverwritingDraw). Color: no test, no blend but a fixed one, every channel written. Clear mode
				// writes what its masks say. Otherwise depth isn't touched (no depth test: no depth write either), and stencil, with its
				// test ALWAYS (never read), is replaced by REPLACE or ZERO through a full write mask, left by KEEP; else the run ends.
				bool overColor = false, overDepth = false, overStencil = false, runGoesOn = false;
				if (gstate.isModeClear()) {
					const bool fullMasks = gstate.getColorMask() == 0;
					overColor = gstate.isClearModeColorMask() && gstate.isClearModeAlphaMask() && fullMasks;
					overDepth = gstate.isClearModeDepthMask();
					overStencil = gstate.isClearModeAlphaMask() && fullMasks && gstate.FrameBufFormat() != GE_FORMAT_565;
					runGoesOn = overColor && (overStencil || !gstate.isClearModeAlphaMask());
				} else if (!gstate.isAlphaTestEnabled() && !gstate.isColorTestEnabled() && !gstate.isDepthTestEnabled() &&
					!gstate.isLogicOpEnabled() && gstate.getColorMask() == 0 &&
					(!gstate.isAlphaBlendEnabled() || (gstate.getBlendFuncA() == GE_SRCBLEND_FIXA && gstate.getBlendFuncB() == GE_DSTBLEND_FIXB && gstate.getFixB() == 0 && gstate.getBlendEq() == GE_BLENDMODE_MUL_AND_ADD))) {
					overColor = true;
					if (!gstate.isStencilTestEnabled()) {
						runGoesOn = true;
					} else if (gstate.getStencilTestFunction() == GE_COMP_ALWAYS) {
						const GEStencilOp op = gstate.getStencilOpZPass();
						if (op == GE_STENCILOP_KEEP) {
							runGoesOn = true;
						} else if ((op == GE_STENCILOP_REPLACE || op == GE_STENCILOP_ZERO) && gstate.getStencilWriteMask() == 0 && gstate.FrameBufFormat() != GE_FORMAT_565) {
							overStencil = true;
							runGoesOn = true;
						}
					}
				}
				// (rectangles are triangles here: expanded, two each)
				if (runGoesOn && (prim == GE_PRIM_TRIANGLES || prim == GE_PRIM_RECTANGLES) && result.drawNumTrans >= 3) {
					float area = 0.0f;
					for (int i = 0; i + 2 < result.drawNumTrans; i += 3) {
						const TransformedVertex &a = result.drawBuffer[inds[i]], &b = result.drawBuffer[inds[i + 1]], &c = result.drawBuffer[inds[i + 2]];
						area += fabsf((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) * 0.5f;
					}
					const float boxArea = (maxX - minX) * (maxY - minY);
					if (boxArea > 0.0f && fabsf(area - boxArea) <= boxArea * 0.001f && minX == floorf(minX) && minY == floorf(minY) && maxX == floorf(maxX) && maxY == floorf(maxY))
					{
						// the pixels whose centers it covers (the same as x1.. at a whole scale; fewer, never more, at another)
						const int cx1 = (int)floorf(vp.x + minX * sx + 0.5f), cy1 = (int)floorf(vp.y + minY * sy + 0.5f);
						const int cx2 = (int)floorf(vp.x + maxX * sx + 0.5f), cy2 = (int)floorf(vp.y + maxY * sy + 0.5f);
						renderManager->NoteOverwritingDraw(cx1, cy1, cx2, cy2, overColor, overDepth, overStencil);
					}
				}
			}

			VkBuffer vbuf, ibuf;
			u32 vbOffset = (uint32_t)pushVertex_->Push(result.drawBuffer, numDecodedVerts_ * sizeof(TransformedVertex), 4, &vbuf);
			u32 ibOffset = (uint32_t)pushIndex_->Push(inds, sizeof(short) * result.drawNumTrans, 4, &ibuf);
			renderManager->DrawIndexed(descSetIndex, ARRAY_SIZE(dynamicUBOOffsets), dynamicUBOOffsets, vbuf, vbOffset, ibuf, ibOffset, result.drawNumTrans, 1);
			if (DrawKeepsDepthStencil())
				renderManager->NoteDrawKeptDepthStencil();
			if (effectDeferrable)
				renderManager->NoteDrawDeferrable();
			if (clampDropped) {
				gstate_c.SetNeedShaderTexclamp(true);
			}
		} else if (result.action == SW_CLEAR) {
			framebufferManager_->NoteDrawReach(gstate_c.curRTWidth, gstate_c.curRTHeight);
			// Note: we won't get here if the clear is alpha but not color, or color but not alpha.
			bool clearColor = gstate.isClearModeColorMask();
			bool clearAlpha = gstate.isClearModeAlphaMask();  // and stencil
			bool clearDepth = gstate.isClearModeDepthMask();
			Draw::Aspect mask = Draw::Aspect::NO_BIT;
			// The Clear detection takes care of doing a regular draw instead if separate masking
			// of color and alpha is needed, so we can just treat them as the same.
			if (clearColor || clearAlpha) mask |= Draw::Aspect::COLOR_BIT;
			if (clearDepth) mask |= Draw::Aspect::DEPTH_BIT;
			if (clearAlpha) mask |= Draw::Aspect::STENCIL_BIT;
			// Note that since the alpha channel and the stencil channel are shared on the PSP,
			// when we clear alpha, we also clear stencil to the same value.
			draw_->Clear(mask, result.color, result.depth, result.color >> 24);
			if (gstate_c.Use(GPU_USE_CLEAR_RAM_HACK) && gstate.isClearModeColorMask() && (gstate.isClearModeAlphaMask() || gstate.FrameBufFormat() == GE_FORMAT_565)) {
				int scissorX1 = gstate.getScissorX1();
				int scissorY1 = gstate.getScissorY1();
				int scissorX2 = gstate.getScissorX2() + 1;
				int scissorY2 = gstate.getScissorY2() + 1;
				framebufferManager_->ApplyClearToMemory(scissorX1, scissorY1, scissorX2, scissorY2, result.color);
			}
		}
	}

	ResetAfterDrawInline();

	framebufferManager_->SetColorUpdated(gstate_c.skipDrawReason);

}

// Deadstation Portable: the smallest alpha the flush's vertices give the fragment shader: 255 when all are full, else (under an
// alpha test, the only reader) from the game's own vertex colors where they reach it unchanged (no lighting, no morph, no
// tessellation), or the material's alpha without vertex colors; 0 when unknown. Each draw's whole vertex range, as decoded.
u8 DrawEngineVulkan::VertexMinAlpha() const {
	if (gstate_c.vertexFullAlpha)
		return 255;
	if (!gstate.isAlphaTestEnabled() || (gstate.isLightingEnabled() && !gstate.isModeThrough()) || useHWTessellation_ || dec_->morphcount != 1)
		return 0;
	if (dec_->col == 0)
		return gstate.getMaterialAmbientA();
	const int size = dec_->VertexSize();
	u32 minAlpha = 255;
	for (int j = 0; j < numDrawVerts_; j++) {
		const DeferredVerts &dv = drawVerts_[j];
		const u8 *c = (const u8 *)dv.verts + dv.indexLowerBound * size + dec_->coloff;
		const int n = dv.indexUpperBound - dv.indexLowerBound + 1;
		switch (dec_->col) {
		case GE_VTYPE_COL_8888 >> GE_VTYPE_COL_SHIFT:
			for (int k = 0; k < n; k++, c += size)
				minAlpha = std::min(minAlpha, (u32)c[3]);
			break;
		case GE_VTYPE_COL_4444 >> GE_VTYPE_COL_SHIFT:
			for (int k = 0; k < n; k++, c += size)
				minAlpha = std::min(minAlpha, (u32)(c[1] >> 4) * 17);
			break;
		case GE_VTYPE_COL_5551 >> GE_VTYPE_COL_SHIFT:
			for (int k = 0; k < n; k++, c += size) {
				if (!(c[1] & 0x80))
					return 0;
			}
			break;
		case GE_VTYPE_COL_565 >> GE_VTYPE_COL_SHIFT:
			break;
		default:
			return 0;
		}
	}
	return (u8)minAlpha;
}

void DrawEngineVulkan::ResetAfterDraw() {
	indexGen.Reset();
	numDecodedVerts_ = 0;
	numDrawVerts_ = 0;
	numDrawInds_ = 0;
	vertexCountInDrawCalls_ = 0;
	decodeIndsCounter_ = 0;
	decodeVertsCounter_ = 0;
	gstate_c.vertexFullAlpha = true;
}

void DrawEngineVulkan::UpdateUBOs() {
	if ((dirtyUniforms_ & DIRTY_BASE_UNIFORMS) || baseBuf == VK_NULL_HANDLE) {
		baseUBOOffset = shaderManager_->PushBaseBuffer(pushUBO_, &baseBuf);
		dirtyUniforms_ &= ~DIRTY_BASE_UNIFORMS;
	}
	if ((dirtyUniforms_ & DIRTY_LIGHT_UNIFORMS) || lightBuf == VK_NULL_HANDLE) {
		lightUBOOffset = shaderManager_->PushLightBuffer(pushUBO_, &lightBuf);
		dirtyUniforms_ &= ~DIRTY_LIGHT_UNIFORMS;
	}
	if ((dirtyUniforms_ & DIRTY_BONE_UNIFORMS) || boneBuf == VK_NULL_HANDLE) {
		boneUBOOffset = shaderManager_->PushBoneBuffer(pushUBO_, &boneBuf);
		dirtyUniforms_ &= ~DIRTY_BONE_UNIFORMS;
	}
}

void TessellationDataTransferVulkan::SendDataToShader(const SimpleVertex *const *points, int size_u, int size_v, u32 vertType, const Spline::Weight2D &weights) {
	// SSBOs that are not simply float1 or float2 need to be padded up to a float4 size. vec3 members
	// also need to be 16-byte aligned, hence the padding.
	struct TessData {
		float pos[3]; float pad1;
		float uv[2]; float pad2[2];
		float color[4];
	};

	int size = size_u * size_v;

	int ssboAlignment = vulkan_->GetPhysicalDeviceProperties().properties.limits.minStorageBufferOffsetAlignment;
	uint8_t *data = (uint8_t *)push_->Allocate(size * sizeof(TessData), ssboAlignment, &bufInfo_[0].buffer, (uint32_t *)&bufInfo_[0].offset);
	bufInfo_[0].range = size * sizeof(TessData);

	float *pos = (float *)(data);
	float *tex = (float *)(data + offsetof(TessData, uv));
	float *col = (float *)(data + offsetof(TessData, color));
	int stride = sizeof(TessData) / sizeof(float);

	CopyControlPoints(pos, tex, col, stride, stride, stride, points, size, vertType);

	using Spline::Weight;

	// Weights U
	data = (uint8_t *)push_->Allocate(weights.size_u * sizeof(Weight), ssboAlignment, &bufInfo_[1].buffer, (uint32_t *)&bufInfo_[1].offset);
	memcpy(data, weights.u, weights.size_u * sizeof(Weight));
	bufInfo_[1].range = weights.size_u * sizeof(Weight);

	// Weights V
	data = (uint8_t *)push_->Allocate(weights.size_v * sizeof(Weight), ssboAlignment, &bufInfo_[2].buffer, (uint32_t *)&bufInfo_[2].offset);
	memcpy(data, weights.v, weights.size_v * sizeof(Weight));
	bufInfo_[2].range = weights.size_v * sizeof(Weight);
}
