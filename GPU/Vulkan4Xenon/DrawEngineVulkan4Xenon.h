// Copyright (c) 2015- PPSSPP Project.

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

#pragma once

// Vulkan4Xenon port of GPU/Vulkan/DrawEngineVulkan.h.
//
// Unlike the desktop Vulkan backend, this one does NOT go through VulkanContext /
// VulkanRenderManager. It talks to the raw VkDevice / VkQueue that the v4x
// Draw::DrawContext exposes through GetNativeObject(), and uses host-visible
// V4X-style push buffers (created through Draw::DrawContext::CreateBuffer) for
// the per-draw vertex/index/uniform streams.

#include "Common/CommonTypes.h"
#include "Common/Data/Collections/Hashmaps.h"
#include "Common/GPU/thin3d.h"
#include "GPU/Common/DrawEngineCommon.h"

// StateMappingVulkan.h only pulls VulkanLoader.h (-> ext/vulkan/vulkan.h); it does
// NOT pull VulkanContext.h / PPSSPP_VK, so it is safe on Xbox 360. It provides the
// raw Vk types plus VulkanPipelineRasterStateKey / VulkanDynamicState.
#include "GPU/Vulkan/StateMappingVulkan.h"
#include "GPU/Common/DrawBindings.h"

#include "GPU/GPUState.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/IndexGenerator.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/GPUStateUtils.h"

struct DecVtxFormat;
struct UVScale;

class ShaderManagerVulkan4Xenon;
class PipelineManagerVulkan4Xenon;
class TextureCacheVulkan4Xenon;
class FramebufferManagerVulkan4Xenon;

// Forward declaration only: the v4x backend has no VulkanPushPool (PUSH_POOL native
// object resolves to null). The pointer is passed through to the shader manager and
// never dereferenced here.
class VulkanPushPool;

struct DrawEngineVulkan4XenonStats {
	int pushVertexSpaceUsed;
	int pushIndexSpaceUsed;
};

// Handles transform, lighting and drawing for the Vulkan4Xenon backend.
class DrawEngineVulkan4Xenon : public DrawEngineCommon {
public:
	DrawEngineVulkan4Xenon(Draw::DrawContext *draw);
	~DrawEngineVulkan4Xenon();

	// We reference feature flags, so this is called after construction.
	void InitDeviceObjects();

	void SetShaderManager(ShaderManagerVulkan4Xenon *shaderManager) {
		shaderManager_ = shaderManager;
	}
	void SetPipelineManager(PipelineManagerVulkan4Xenon *pipelineManager) {
		pipelineManager_ = pipelineManager;
	}
	void SetTextureCache(TextureCacheVulkan4Xenon *textureCache) {
		textureCache_ = textureCache;
	}
	void SetFramebufferManager(FramebufferManagerVulkan4Xenon *fbManager) {
		framebufferManager_ = fbManager;
	}

	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;

	void Flush() override;

	void FinishDeferred() {
		// Decode any pending vertices. And also flush while we're at it, for simplicity.
		Flush();
	}

	// Raw VkPipelineLayout built in InitDeviceObjects (6 bindings).
	VkPipelineLayout GetPipelineLayout() const {
		return pipelineLayout_;
	}

	void BeginFrame() override;
	void EndFrame();

	void DirtyAllUBOs();

	void DirtyPipeline() {
		lastPipeline_ = nullptr;
	}

	const DrawEngineVulkan4XenonStats &GetStats() const {
		return stats_;
	}

	void SetDepalTexture(VkImageView depal, bool smooth) {
		if (boundDepal_ != depal) {
			boundDepal_ = depal;
			boundDepalSmoothed_ = smooth;
			gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
		}
	}

private:
	void Invalidate(InvalidationCallbackFlags flags);

	void ApplyDrawStateLate(bool applyStencilRef, uint8_t stencilRef, bool useBlendConstant);
	void ConvertStateToVulkanKey(FramebufferManagerVulkan4Xenon &fbManager, ShaderManagerVulkan4Xenon *shaderManager, int prim, VulkanPipelineRasterStateKey &key, VulkanDynamicState &dynState);
	void BindShaderBlendTex();

	void DestroyDeviceObjects();

	void UpdateUBOs();

	NO_INLINE void ResetAfterSkippedDraw();

	Draw::DrawContext *draw_ = nullptr;

	// Raw handles, fetched from the v4x DrawContext (never a VulkanContext).
	VkDevice device_ = VK_NULL_HANDLE;
	VkQueue queue_ = VK_NULL_HANDLE;

	// Shared descriptor set layout / pipeline layout for all PSP draws.
	VkDescriptorSetLayout descSetLayout_ = VK_NULL_HANDLE;
	VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
	VkDescriptorPool descPool_ = VK_NULL_HANDLE;

	Draw::Pipeline *lastPipeline_ = nullptr;
	VkDescriptorSet lastDs_ = VK_NULL_HANDLE;
	// TEMP-DIAG (frame-by-frame slowdown): ms spent in Flush over the last 60 GE frames.
	double diagFlushMs_ = 0;
	// ... and its software-transform breakdown, in the same window.
	double diagSwSetupMs_ = 0;
	double diagSwXformMs_ = 0;
	double diagSwPipeMs_ = 0;
	double diagSwDrawMs_ = 0;
	// Lightweight software-transform profile (V4X_PROFILE_SWSPLIT), same split over
	// the last 60 GE frames, reported once per window as V4X swsplit.
	double profFlushMs_ = 0;
	double profPreTimeMs_ = 0;
	double profHwMs_ = 0;
	double profSwSetupMs_ = 0;
	double profSwXformMs_ = 0;
	double profSwPipeMs_ = 0;
	double profSwDrawMs_ = 0;
	double profSwOtherMs_ = 0;
	double profTailMs_ = 0;
	uint32_t profFlushes_ = 0;
	uint32_t profHwDraws_ = 0;
	uint32_t profSwDraws_ = 0;
	uint32_t profSwSkips_ = 0;
	uint32_t profSwClears_ = 0;
	// TEMP-DIAG (Sonic Rivals composite): shader IDs of the last draw, for V4XFBDRAW.
	uint64_t diagVsId_ = 0;
	uint64_t diagFsId_ = 0;
	// Descriptor-set reuse key: the set lastDs_ was written with (this frame).
	bool dsCacheValid_ = false;
	VkImageView dsCacheImg_[3] = {};
	VkSampler dsCacheSamp_[3] = {};
	VkBuffer dsCacheBuf_[2] = {};

	// Secondary texture for shader blending
	VkImageView boundSecondary_ = VK_NULL_HANDLE;

	// CLUT texture for shader depal
	VkImageView boundDepal_ = VK_NULL_HANDLE;
	bool boundDepalSmoothed_ = false;
	VkSampler samplerSecondaryLinear_ = VK_NULL_HANDLE;
	VkSampler samplerSecondaryNearest_ = VK_NULL_HANDLE;

	GEPrimitiveType lastPrim_ = GE_PRIM_INVALID;

	// Host-visible push buffers (V4X-style), created through the DrawContext.
	VulkanPushPool *pushUBO_ = nullptr;  // Uniform stream (still a thin3d push pool).
	void *pushVertex_ = nullptr;         // V4XPushBuffer (host-visible vertex stream).
	void *pushIndex_ = nullptr;          // V4XPushBuffer (host-visible index stream).
	void *pushVertexPair_[1] = {};
	void *pushIndexPair_[1] = {};
	Draw::Buffer *zeroLitBuf_ = nullptr;  // Zero-filled CPU-lit stream (binding 1 fallback).
	VkBuffer zeroCpuLitBuf_ = VK_NULL_HANDLE;
	bool zeroCpuLitCreated_ = false;

	// Other
	ShaderManagerVulkan4Xenon *shaderManager_ = nullptr;
	PipelineManagerVulkan4Xenon *pipelineManager_ = nullptr;
	TextureCacheVulkan4Xenon *textureCache_ = nullptr;
	FramebufferManagerVulkan4Xenon *framebufferManager_ = nullptr;

	// State cache
	uint64_t dirtyUniforms_ = 0;
	uint32_t baseUBOOffset = 0;
	uint32_t lightUBOOffset = 0;
	uint32_t boneUBOOffset = 0;
	VkBuffer baseBuf = VK_NULL_HANDLE;
	VkBuffer lightBuf = VK_NULL_HANDLE;
	VkBuffer boneBuf = VK_NULL_HANDLE;
	VkImageView imageView = VK_NULL_HANDLE;
	VkSampler sampler = VK_NULL_HANDLE;

	// For null texture
	VkSampler nullSampler_ = VK_NULL_HANDLE;

	DrawEngineVulkan4XenonStats stats_{};

	VulkanPipelineRasterStateKey pipelineKey_{};
	VulkanDynamicState dynState_{};

	int tessOffset_ = 0;
	FBOTexState fboTexBindState_ = FBO_TEX_NONE;
	bool fboTexBound_ = false;

	// Sampled per-draw diagnostics; off unless V4X_VERBOSE_DRAW_LOGS (see .cpp).
	int frameCount_ = 0;
	bool sampleFrame_ = false;
	bool descPoolResetPending_ = true;
	void LogDrawSample(int prim, int vertexCount, bool hw, const TransformedVertex *verts = nullptr, int vertCountForBounds = 0);
};