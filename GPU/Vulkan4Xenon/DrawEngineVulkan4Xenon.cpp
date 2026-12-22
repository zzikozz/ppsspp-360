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

#include "ppsspp_config.h"

#include <algorithm>
#include <functional>
#include <cerrno>
#include <cstring>
#include <vector>

extern "C" {
#include <xsdk/log.h>
}

#include "Common/Profiler/Profiler.h"

#include "Common/Log.h"
#include "Common/TimeUtil.h"
#include "Common/GPU/Vulkan4Xenon/thin3d_v4x.h"

// Temporary bring-up breadcrumb: only the first few draws are logged.
static void V4XDrawStep(const char *what) { (void)what; }

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

#include "GPU/GPUCommon.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/DrawBindings.h"
#include "GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/TextureCacheVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/ShaderManagerVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/PipelineManagerVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/FramebufferManagerVulkan4Xenon.h"
#include "Core/MemMap.h"

// Per-draw V4XDRAW/V4XSKIPSW diagnostics. Off by default: formatting and logging every
// sampled draw measurably costs frame time on the 360. Build with
// -DV4X_VERBOSE_DRAW_LOGS=1 to re-enable them for draw debugging.
#ifndef V4X_VERBOSE_DRAW_LOGS
#define V4X_VERBOSE_DRAW_LOGS 0
#endif

// Lightweight software-transform timing: one V4X swsplit line per 60 frames, kept
// separate from the noisy PPSSPP_TEMP_DIAG dumps (which have their own log).
#ifndef V4X_PROFILE_SWSPLIT
#define V4X_PROFILE_SWSPLIT (!PPSSPP_TEMP_DIAG)
#endif

enum {
	TRANSFORMED_VERTEX_BUFFER_SIZE = VERTEX_BUFFER_MAX * sizeof(TransformedVertex)
};

// Minimal host-visible push buffer, backed by a Draw::Buffer created through the
// v4x DrawContext (V4XBuffer). Mirrors the small subset of VulkanPushPool used by
// the draw engine: Allocate()/Push()/BeginFrame()/GetUsedThisFrame().
namespace {
class V4XPushBuffer {
public:
	V4XPushBuffer(Draw::DrawContext *draw, const char *name, size_t capacity, int align, uint32_t usage)
		: draw_(draw), usage_(usage) {
		(void)name;
		(void)align;
		host_.resize(capacity);
		buf_ = draw_->CreateBuffer(capacity, usage);
	}

	~V4XPushBuffer() {
		// Buffers are owned by the draw context in this bring-up; do not destroy here.
	}

	void BeginFrame() { used_ = 0; synced_ = 0; }

	size_t GetUsedThisFrame() const { return used_; }

	Draw::Buffer *Buffer() const { return buf_; }

	uint8_t *Allocate(size_t size, int align, VkBuffer *out, uint32_t *offset) {
		size_t off = (used_ + (align - 1)) & ~(size_t)(align - 1);
		if (off + size > host_.size()) {
			// Grow the host scratch and recreate the GPU buffer at the new size.
			// synced_ resets so the next Sync() re-uploads everything (host_ already
			// holds the bytes). The old buffer leaks to the draw context; draws
			// recorded against it earlier this frame keep its still-valid VkBuffer.
			size_t newSize = host_.size() * 2 + size;
			host_.resize(newSize);
			buf_ = draw_->CreateBuffer(newSize, usage_);
			synced_ = 0;
		}
		used_ = off + size;
		*out = VK_NULL_HANDLE;  // binding goes through Buffer() / BindVertexBuffer.
		*offset = (uint32_t)off;
		return host_.data() + off;
	}

	uint32_t Push(const void *data, size_t size, int align, VkBuffer *out) {
		uint32_t offset;
		uint8_t *dest = Allocate(size, align, out, &offset);
		memcpy(dest, data, size);
		return offset;
	}

	// Upload only the not-yet-synced tail. Re-uploading [0, used_) on every draw made
	// copying quadratic in the number of draws per frame.
	void Sync() {
		if (buf_ && used_ > synced_) {
			draw_->UpdateBuffer(buf_, host_.data() + synced_, synced_, used_ - synced_, (Draw::UpdateBufferFlags)0);
			synced_ = used_;
		}
	}

private:
	Draw::DrawContext *draw_ = nullptr;
	uint32_t usage_ = 0;
	size_t used_ = 0;
	size_t synced_ = 0;
	std::vector<uint8_t> host_;
	Draw::Buffer *buf_ = nullptr;
};
}  // namespace

DrawEngineVulkan4Xenon::DrawEngineVulkan4Xenon(Draw::DrawContext *draw)
	: draw_(draw) {
	decOptions_.expand8BitNormalsToFloat = false;
	cpuCullSupported_ = true;
	cpuLitStreamSupported_ = true;
}

void DrawEngineVulkan4Xenon::InitDeviceObjects() {
	// All resources we need for PSP drawing. Bindings:
	//   0: main texture/sampler
	//   1: secondary (framebuffer-read / shader blend) texture/sampler
	//   2: depal palette texture/sampler
	//   3: base UBO (fragment state)
	//   4: light UBO
	//   5: bone UBO
	device_ = (VkDevice)draw_->GetNativeObject(Draw::NativeObject::DEVICE);
	queue_ = (VkQueue)draw_->GetNativeObject(Draw::NativeObject::QUEUE);
	(void)queue_;  // The v4x DrawContext owns submission; the queue is exposed for completeness.

	VkDescriptorSetLayoutBinding bindings[DRAW_BINDING_COUNT] = {};
	bindings[DRAW_BINDING_TEXTURE].binding = DRAW_BINDING_TEXTURE;
	bindings[DRAW_BINDING_TEXTURE].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[DRAW_BINDING_TEXTURE].descriptorCount = 1;
	bindings[DRAW_BINDING_TEXTURE].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	bindings[DRAW_BINDING_2ND_TEXTURE].binding = DRAW_BINDING_2ND_TEXTURE;
	bindings[DRAW_BINDING_2ND_TEXTURE].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[DRAW_BINDING_2ND_TEXTURE].descriptorCount = 1;
	bindings[DRAW_BINDING_2ND_TEXTURE].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	bindings[DRAW_BINDING_DEPAL_TEXTURE].binding = DRAW_BINDING_DEPAL_TEXTURE;
	bindings[DRAW_BINDING_DEPAL_TEXTURE].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[DRAW_BINDING_DEPAL_TEXTURE].descriptorCount = 1;
	bindings[DRAW_BINDING_DEPAL_TEXTURE].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	bindings[DRAW_BINDING_DYNUBO_BASE].binding = DRAW_BINDING_DYNUBO_BASE;
	bindings[DRAW_BINDING_DYNUBO_BASE].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	bindings[DRAW_BINDING_DYNUBO_BASE].descriptorCount = 1;
	bindings[DRAW_BINDING_DYNUBO_BASE].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	bindings[DRAW_BINDING_DYNUBO_LIGHT].binding = DRAW_BINDING_DYNUBO_LIGHT;
	bindings[DRAW_BINDING_DYNUBO_LIGHT].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	bindings[DRAW_BINDING_DYNUBO_LIGHT].descriptorCount = 1;
	bindings[DRAW_BINDING_DYNUBO_LIGHT].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	bindings[DRAW_BINDING_DYNUBO_BONE].binding = DRAW_BINDING_DYNUBO_BONE;
	bindings[DRAW_BINDING_DYNUBO_BONE].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	bindings[DRAW_BINDING_DYNUBO_BONE].descriptorCount = 1;
	bindings[DRAW_BINDING_DYNUBO_BONE].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

	VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dslci.bindingCount = DRAW_BINDING_COUNT;
	dslci.pBindings = bindings;
	VkResult res = vkCreateDescriptorSetLayout(device_, &dslci, nullptr, &descSetLayout_);
	_dbg_assert_(VK_SUCCESS == res);

	VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	plci.setLayoutCount = 1;
	plci.pSetLayouts = &descSetLayout_;
	res = vkCreatePipelineLayout(device_, &plci, nullptr, &pipelineLayout_);
	_dbg_assert_(VK_SUCCESS == res);

	// Descriptor pool for the per-draw descriptor sets.
	VkDescriptorPoolSize poolSizes[3] = {};
	poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	poolSizes[0].descriptorCount = 24576;
	poolSizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
	poolSizes[1].descriptorCount = 16384;
	poolSizes[2].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	poolSizes[2].descriptorCount = 8192;
	VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	dpci.maxSets = 8192;
	dpci.poolSizeCount = 3;
	dpci.pPoolSizes = poolSizes;
	res = vkCreateDescriptorPool(device_, &dpci, nullptr, &descPool_);
	_dbg_assert_(VK_SUCCESS == res);

	// Host-visible vertex/index push buffers (V4X-style).
	pushUBO_ = (VulkanPushPool *)draw_->GetNativeObject(Draw::NativeObject::PUSH_POOL);
	pushVertexPair_[0] = new V4XPushBuffer(draw_, "v4x_pushVertex", 4 * 1024 * 1024, 4, Draw::VERTEXDATA);
	pushIndexPair_[0] = new V4XPushBuffer(draw_, "v4x_pushIndex", 512 * 1024, 4, Draw::INDEXDATA);
	pushVertex_ = pushVertexPair_[0];
	pushIndex_ = pushIndexPair_[0];

	// Zero-filled CPU-lit stream for hardware-transform draws where DrawEngineCommon
	// lit on the CPU but produced no clipped-vertex stream (desktop ZeroCpuLitStream).
	zeroLitBuf_ = draw_->CreateBuffer((size_t)VERTEX_BUFFER_MAX * 8, Draw::VERTEXDATA);
	if (zeroLitBuf_) {
		std::vector<uint8_t> zeros((size_t)VERTEX_BUFFER_MAX * 8, 0);
		draw_->UpdateBuffer(zeroLitBuf_, zeros.data(), 0, zeros.size(), (Draw::UpdateBufferFlags)0);
	}

	VkSamplerCreateInfo samp{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	samp.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samp.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samp.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	samp.magFilter = VK_FILTER_LINEAR;
	samp.minFilter = VK_FILTER_LINEAR;
	samp.maxLod = VK_LOD_CLAMP_NONE;
	res = vkCreateSampler(device_, &samp, nullptr, &samplerSecondaryLinear_);
	samp.magFilter = VK_FILTER_NEAREST;
	samp.minFilter = VK_FILTER_NEAREST;
	res = vkCreateSampler(device_, &samp, nullptr, &samplerSecondaryNearest_);
	_dbg_assert_(VK_SUCCESS == res);
	res = vkCreateSampler(device_, &samp, nullptr, &nullSampler_);
	_dbg_assert_(VK_SUCCESS == res);
}

DrawEngineVulkan4Xenon::~DrawEngineVulkan4Xenon() {
	DestroyDeviceObjects();
}

void DrawEngineVulkan4Xenon::DestroyDeviceObjects() {
	if (!draw_) {
		// We've already done this from LostDevice.
		return;
	}

	draw_->SetInvalidationCallback(InvalidationCallback());
	invalidationCallbackInstalled_ = false;

	pushUBO_ = nullptr;

	if (pushVertex_) {
		delete (V4XPushBuffer *)pushVertex_;
		pushVertex_ = nullptr;
	}
	if (pushIndex_) {
		delete (V4XPushBuffer *)pushIndex_;
		pushIndex_ = nullptr;
	}

	if (samplerSecondaryNearest_ != VK_NULL_HANDLE)
		vkDestroySampler(device_, samplerSecondaryNearest_, nullptr);
	if (samplerSecondaryLinear_ != VK_NULL_HANDLE)
		vkDestroySampler(device_, samplerSecondaryLinear_, nullptr);
	if (nullSampler_ != VK_NULL_HANDLE)
		vkDestroySampler(device_, nullSampler_, nullptr);
	samplerSecondaryNearest_ = samplerSecondaryLinear_ = nullSampler_ = VK_NULL_HANDLE;

	if (descPool_ != VK_NULL_HANDLE) {
		vkDestroyDescriptorPool(device_, descPool_, nullptr);
		descPool_ = VK_NULL_HANDLE;
	}
	if (pipelineLayout_ != VK_NULL_HANDLE) {
		vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
		pipelineLayout_ = VK_NULL_HANDLE;
	}
	if (descSetLayout_ != VK_NULL_HANDLE) {
		vkDestroyDescriptorSetLayout(device_, descSetLayout_, nullptr);
		descSetLayout_ = VK_NULL_HANDLE;
	}
}

void DrawEngineVulkan4Xenon::DeviceLost() {
	DestroyDeviceObjects();
	DirtyAllUBOs();
	lastPipeline_ = nullptr;
	boundDepal_ = VK_NULL_HANDLE;
	boundSecondary_ = VK_NULL_HANDLE;
	draw_ = nullptr;
	device_ = VK_NULL_HANDLE;
	queue_ = VK_NULL_HANDLE;
}

void DrawEngineVulkan4Xenon::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
	InitDeviceObjects();
}

void DrawEngineVulkan4Xenon::BeginFrame() {
	DrawEngineCommon::BeginFrame();
	++frameCount_;
	sampleFrame_ = V4X_VERBOSE_DRAW_LOGS != 0 &&
		((frameCount_ % 60) == 0 || frameCount_ >= 2000);
	// Descriptor sets are allocated per draw and consumed by this frame's single
	// submission. They may only be reset after the previous submission completed,
	// which the fence wait in the thin3d BeginFrame (called after this) guarantees
	// before any allocation this frame - so just flag it here and reset lazily.
	descPoolResetPending_ = true;
	if (!invalidationCallbackInstalled_) {
		draw_->SetInvalidationCallback(std::bind(&DrawEngineVulkan4Xenon::Invalidate, this, std::placeholders::_1));
		invalidationCallbackInstalled_ = true;
	}

	lastPipeline_ = nullptr;

	boundDepal_ = VK_NULL_HANDLE;
	boundSecondary_ = VK_NULL_HANDLE;
	lastDs_ = VK_NULL_HANDLE;  // pool resets this frame; never bind last frame's set
	dsCacheValid_ = false;

	((V4XPushBuffer *)pushVertex_)->BeginFrame();
	((V4XPushBuffer *)pushIndex_)->BeginFrame();

	DirtyAllUBOs();
	if (shaderManager_)
		shaderManager_->ResetPushBuffers();

	AssertEmpty();
}

void DrawEngineVulkan4Xenon::EndFrame() {
	stats_.pushVertexSpaceUsed = (int)((V4XPushBuffer *)pushVertex_)->GetUsedThisFrame();
	stats_.pushIndexSpaceUsed = (int)((V4XPushBuffer *)pushIndex_)->GetUsedThisFrame();

#if V4X_PROFILE_SWSPLIT
	if ((frameCount_ % 60) == 0) {
		xsdk_log_write("V4X swsplit f=%d flush=%.1f n=%u pre=%.1f hw=%.1f hwn=%u swS=%.1f swX=%.1f swP=%.1f swD=%.1f swn=%u swO=%.1f skp=%u clr=%u tail=%.1f ms",
			(int)frameCount_, profFlushMs_, (unsigned)profFlushes_, profPreTimeMs_, profHwMs_, (unsigned)profHwDraws_,
			profSwSetupMs_, profSwXformMs_, profSwPipeMs_, profSwDrawMs_, (unsigned)profSwDraws_, profSwOtherMs_,
			(unsigned)profSwSkips_, (unsigned)profSwClears_, profTailMs_);
		profFlushMs_ = profPreTimeMs_ = profHwMs_ = profSwSetupMs_ = profSwXformMs_ = profSwPipeMs_ = profSwDrawMs_ = profSwOtherMs_ = profTailMs_ = 0;
		profFlushes_ = profHwDraws_ = profSwDraws_ = profSwSkips_ = profSwClears_ = 0;
	}
#endif

#if PPSSPP_TEMP_DIAG
	// TEMP-DIAG (Daxter black screen): does the guest present draws at all?
	{
		static int diagFrame = 0;
		if ((diagFrame++ % 60) == 0) {
			NOTICE_LOG(Log::G3D, "TEMP-DIAG v4xstats flip=%d draws=%d verts=%d view=[%g %g %g | %g %g %g] proj=[%g %g %g %g] rt=%d,%d disp=%p cur=%p off=%d,%d",
				(int)gpuStats.totals.numFlips, gpuStats.perFrame.numDrawCalls, gpuStats.perFrame.numVertsDrawn,
				gstate.viewMatrix[0], gstate.viewMatrix[4], gstate.viewMatrix[8],
				gstate.viewMatrix[9], gstate.viewMatrix[10], gstate.viewMatrix[11],
				gstate.projMatrix[0], gstate.projMatrix[5], gstate.projMatrix[10], gstate.projMatrix[15],
				gstate_c.curRTWidth, gstate_c.curRTHeight,
				(void *)(framebufferManager_->GetDisplayVFB() ? framebufferManager_->GetDisplayVFB()->fbo : nullptr),
				(void *)(framebufferManager_->GetCurrentRenderVFB() ? framebufferManager_->GetCurrentRenderVFB()->fbo : nullptr),
				gstate.getOffsetX16(), gstate.getOffsetY16());
			NOTICE_LOG(Log::G3D, "TEMP-DIAG v4xfbs disp=%08x/%dx%d cur=%08x/%dx%d flushMs=%.1f swSetup=%.1f swXform=%.1f swPipe=%.1f swDraw=%.1f",
				framebufferManager_->GetDisplayVFB() ? framebufferManager_->GetDisplayVFB()->fb_address : 0,
				framebufferManager_->GetDisplayVFB() ? framebufferManager_->GetDisplayVFB()->width : 0,
				framebufferManager_->GetDisplayVFB() ? framebufferManager_->GetDisplayVFB()->height : 0,
				framebufferManager_->GetCurrentRenderVFB() ? framebufferManager_->GetCurrentRenderVFB()->fb_address : 0,
				framebufferManager_->GetCurrentRenderVFB() ? framebufferManager_->GetCurrentRenderVFB()->width : 0,
				framebufferManager_->GetCurrentRenderVFB() ? framebufferManager_->GetCurrentRenderVFB()->height : 0,
				diagFlushMs_);
			diagFlushMs_ = 0;
			NOTICE_LOG(Log::G3D, "TEMP-DIAG swsplit setup=%.1f xform=%.1f pipe=%.1f draw=%.1f",
				diagSwSetupMs_, diagSwXformMs_, diagSwPipeMs_, diagSwDrawMs_);
			diagSwSetupMs_ = diagSwXformMs_ = diagSwPipeMs_ = diagSwDrawMs_ = 0;
			for (VirtualFramebuffer *v : framebufferManager_->Framebuffers()) {
				NOTICE_LOG(Log::G3D, "TEMP-DIAG vfb fbo=%p addr=%08x z=%08x stride=%d/%d %dx%d buf=%dx%d fmt=%d usage=%08x lastRender=%d lastFailed=%d",
					(void *)v->fbo, v->fb_address, v->z_address, v->fb_stride, v->z_stride,
					v->width, v->height, v->bufferWidth, v->bufferHeight, (int)v->fb_format,
					v->usageFlags, (int)v->last_frame_render, (int)v->last_frame_failed);
			}
		}
	}
#endif

	AssertEmpty();
}

void DrawEngineVulkan4Xenon::DirtyAllUBOs() {
	baseUBOOffset = 0;
	lightUBOOffset = 0;
	boneUBOOffset = 0;
	baseBuf = VK_NULL_HANDLE;
	lightBuf = VK_NULL_HANDLE;
	boneBuf = VK_NULL_HANDLE;
	dirtyUniforms_ = DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS;
	imageView = VK_NULL_HANDLE;
	sampler = VK_NULL_HANDLE;
	gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
}

void DrawEngineVulkan4Xenon::Invalidate(InvalidationCallbackFlags flags) {
	if (flags & InvalidationCallbackFlags::RENDER_PASS_STATE) {
		gstate_c.Dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		lastPipeline_ = nullptr;
	}
}

void DrawEngineVulkan4Xenon::Flush() {
	if (!numDrawVerts_) {
		return;
	}

#if PPSSPP_TEMP_DIAG || V4X_PROFILE_SWSPLIT
	const double diagFlushStart = time_now_d();
#endif
#if V4X_PROFILE_SWSPLIT
	profFlushes_++;
#endif

	PROFILE_THIS_SCOPE("flush");
	GEPrimitiveType prim = prevPrim_;

	bool provokingVertexOk = gstate.getShadeMode() != GE_SHADE_FLAT;
	bool useHWTransform = CanUseHardwareTransform(prim) && provokingVertexOk;
	if (clipInfoFlags_ & ClipInfoFlags::Valid) {
		if (clipInfoFlags_ & ClipInfoFlags::SoftClipCull) {
			useHWTransform = false;
		}
	}
	// TEMP-DIAG (Sonic Rivals composite): the SW transform path leaves these draws
	// without pixels on this backend; draw framebuffer-sampling quads on the HW path.
	if (gstate_c.textureIsFramebuffer && CanUseHardwareTransform(prim)) {
		useHWTransform = true;
	}
	// (TEMP-DIAG force-SW removed: SW transform is garbage on BE for skinned draws.)
	// (TEMP-DIAG depth A/Bs removed: see FINDINGS 2026-12-14.)
	// (TEMP-DIAG nodclamp A/B removed: fragment depth path innocent.)
	CheckSkinnedMinMaxZ(useHWTransform);
	if (clipInfoFlags_ != lastClipInfoFlags_) {
		ClipInfoFlags changed = (ClipInfoFlags)((u32)clipInfoFlags_ ^ (u32)lastClipInfoFlags_);
		if (changed & (ClipInfoFlags::DepthClampFragment | ClipInfoFlags::MinMaxZDiscard)) {
			gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		}
		if (changed & ClipInfoFlags::NoNearClip) {
			gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE);
		}
		if (changed & ClipInfoFlags::FlatZ) {
			gstate_c.Dirty(DIRTY_TEXTURE_PARAMS);
		}
		lastClipInfoFlags_ = clipInfoFlags_;
	}

	if (useHWTransform != lastUseHwTransform_) {
		gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		lastUseHwTransform_ = useHWTransform;
	}

	const bool forceIndexed = draw_->GetDeviceCaps().verySlowShaderCompiler;
	(void)forceIndexed;  // Unused in this bring-up (kept to mirror the Vulkan backend).

	CpuClip cpuClip = BeginCpuClip(useHWTransform);

	V4XPushBuffer *pushVertex = (V4XPushBuffer *)pushVertex_;
	V4XPushBuffer *pushIndex = (V4XPushBuffer *)pushIndex_;

#if V4X_PROFILE_SWSPLIT
	// Everything before the HW/SW split: state checks, skinning min/max, CPU clip setup.
	profPreTimeMs_ += (time_now_d() - diagFlushStart) * 1000.0;
#endif

	if (useHWTransform) {
#if V4X_PROFILE_SWSPLIT
		const double _h0 = time_now_d();
#endif
		uint32_t vbOffset;
		VkBuffer vbuf = VK_NULL_HANDLE;
		int vertexCount;
		int maxIndex;
		bool useElements;
		u8 *hwDecoded = nullptr;
		int hwDecodedCount = 0;
		if (cpuClip.active || (lastVType_ & GE_VTYPE_WEIGHT_MASK)) {
			if (cpuClip.active) {
				DecodeClipCull(&cpuClip, &prim, &vertexCount, &maxIndex, &useElements);
			} else {
				DecodeVerts(dec_, decoded_);
				cpuClip.numVerts = numDecodedVerts_;
			}
			VkDeviceSize size = cpuClip.numVerts * cpuClip.fmt.stride;
			u8 *dest = (u8 *)pushVertex->Allocate(size, 4, &vbuf, &vbOffset);
			memcpy(dest, decoded_, size);
			hwDecoded = dest;
			hwDecodedCount = cpuClip.numVerts;
		} else {
			int vertsToDecode = ComputeNumVertsToDecode();
			u8 *dest = pushVertex->Allocate(vertsToDecode * dec_->GetDecVtxFmt().stride, 4, &vbuf, &vbOffset);
			DecodeVerts(dec_, dest);
			hwDecoded = dest;
			hwDecodedCount = vertsToDecode;
		}

		if (!cpuClip.active) {
			DecodeIndsAndGetData(&prim, &vertexCount, &maxIndex, &useElements, false);
		}
		gpuStats.perFrame.numVertsDrawn += vertexCount;

		Draw::Buffer *litBuf = nullptr;
		uint32_t cpuLitOffset = 0;
		if (cpuClip.cpuLit) {
			if (cpuClip.cpuLitStream) {
				const uint32_t size = cpuClip.numVerts * 8;
				VkBuffer dummyBuf = VK_NULL_HANDLE;
				u8 *dest = (u8 *)pushVertex->Allocate(size, 4, &dummyBuf, &cpuLitOffset);
				memcpy(dest, cpuClip.cpuLitStream, size);
				litBuf = pushVertex->Buffer();
			} else {
				litBuf = zeroLitBuf_;
			}
		}

		bool hasColor = (lastVType_ & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate.isModeThrough()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate.getMaterialAmbientA() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate.getMaterialAmbientA() == 255) && (!gstate.isLightingEnabled() || gstate.getAmbientA() == 255);
		}

		if (gstate_c.IsDirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate.isModeClear() && gstate.isTextureMapEnabled()) {
			gstate_c.Clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
			const TextureApplyResult textureResult = textureCache_->ApplyTexture(true);
			textureCache_->ApplySampler(textureResult, clipInfoFlags_ & ClipInfoFlags::FlatZ, false);
			textureCache_->GetVulkanHandles(imageView, sampler);
			if (imageView == VK_NULL_HANDLE)
				imageView = (VkImageView)draw_->GetNativeObject(gstate_c.textureIsArray ? Draw::NativeObject::NULL_IMAGEVIEW_ARRAY : Draw::NativeObject::NULL_IMAGEVIEW);
			if (sampler == VK_NULL_HANDLE)
				sampler = nullSampler_;
		} else if (gstate.getTextureAddress(0) == (gstate.getFrameBufRawAddress() | 0x04000000)) {
			gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
		}

		if (!lastPipeline_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE) || prim != lastPrim_) {
			if (prim != lastPrim_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE)) {
				ConvertStateToVulkanKey(*framebufferManager_, shaderManager_, prim, pipelineKey_, dynState_);
			}
			// Arm the dump.marker diagnostics on the first framebuffer composite.
			if (Draw::g_v4xLevelDumpCountdown < 0 && gstate_c.textureIsFramebuffer) {
				Draw::g_v4xLevelDumpCountdown = 1800;
			}

			VShaderID vshaderID;
			FShaderID fshaderID;

			shaderManager_->GetShaderIDs(prim, dec_->VertexType(), &vshaderID, &fshaderID, pipelineState_, true, cpuClip.ShaderFlags(clipInfoFlags_));
#if V4X_VERBOSE_DRAW_LOGS
			diagVsId_ = vshaderID.ToUint64();
			diagFsId_ = fshaderID.ToUint64();
#endif
			_dbg_assert_msg_(vshaderID.Bit(VS_BIT_USE_HW_TRANSFORM) == true, "Bad vshader ID");
			Draw::Pipeline *pipeline = pipelineManager_->GetOrCreatePipeline(shaderManager_, pipelineLayout_, pipelineKey_, &cpuClip.fmt, vshaderID, fshaderID, true, 0, framebufferManager_->GetMSAALevel(), false);
			if (!pipeline) {
				ResetAfterSkippedDraw();
				return;
			}
			V4XDrawStep("hw pipeline ready");
			BindShaderBlendTex();
			V4XDrawStep("blend tex bound");

			// Bind the v4x Draw::Pipeline through the DrawContext. Helper draws
			// (Draw2D's depal passes) bind their own pipelines through the same
			// context, so lastPipeline_ alone doesn't say what's bound now.
			Draw::Pipeline *currentPipeline = static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->GetCurrentPipeline();
			if (pipeline != lastPipeline_ || currentPipeline != pipeline) {
				gstate_c.Dirty(DIRTY_BLEND_STATE);
				lastPipeline_ = pipeline;
				draw_->BindPipeline(pipeline);
				V4XDrawStep("pipeline bound");
			} else {
#if V4X_VERBOSE_DRAW_LOGS
				if (sampleFrame_) {
					// TEMP-DIAG (Sonic Rivals composite): a draw kept the bound pipeline.
					xsdk_log_write("V4X: pipebind f=%d hw=1 bind=0 pipe=%p cur=%p", frameCount_, (void *)pipeline, (void *)currentPipeline);
				}
#endif
			}
			ApplyDrawStateLate(false, 0, dynState_.useBlendColor);
			V4XDrawStep("draw state applied");
			gstate_c.Clean(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
			gstate_c.Dirty(dirtyRequiresRecheck_);
			dirtyRequiresRecheck_ = 0;
			lastPipeline_ = pipeline;
		}
		lastPrim_ = prim;

		dirtyUniforms_ |= shaderManager_->UpdateUniforms(framebufferManager_->UseBufferedRendering(), false);
#if PPSSPP_TEMP_DIAG
		{ static int blurDump = 0; if (blurDump < 12 && shaderManager_->GetLastFSIDForDiag().ToUint64() == 0x2007228601e00032ULL) { blurDump++; const UB_VS_FS_Base &ub = shaderManager_->GetBaseUniformsForDiag(); xsdk_log_write("TEMP-DIAG blurdraw #%d f=%d xywh=%g,%g,%g,%g rt=%d,%d blendFixA=%g,%g,%g fbTex=%d", blurDump, frameCount_, ub.xywh[0], ub.xywh[1], ub.xywh[2], ub.xywh[3], gstate_c.curRTWidth, gstate_c.curRTHeight, ub.blendFixA[0], ub.blendFixA[1], ub.blendFixA[2], (int)gstate_c.textureIsFramebuffer); } }
#endif
		UpdateUBOs();
		V4XDrawStep("UBOs updated");

#if V4X_DIAG_DUMPS
		if (sampleFrame_ && (frameCount_ == 601 || frameCount_ == 602)) {
			// TEMP-DIAG (flicker): every HW draw's decoded verts, indices and
			// matrices, for offline screen projection.
			static int dumpFrame = -1;
			static int dumpIdx = 0;
			if (dumpFrame != (int)frameCount_) { dumpFrame = (int)frameCount_; dumpIdx = 0; }
			char path[80];
			snprintf(path, sizeof(path), "game:/v4xhw_%04d_%03d.bin", (int)frameCount_, dumpIdx);
			FILE *f = fopen(path, "wb");
			if (f) {
				if (hwDecoded && hwDecodedCount > 0)
					fwrite(hwDecoded, dec_->GetDecVtxFmt().stride, hwDecodedCount, f);
				fclose(f);
			}
			snprintf(path, sizeof(path), "game:/v4xhi_%04d_%03d.bin", (int)frameCount_, dumpIdx);
			f = fopen(path, "wb");
			if (f) {
				if (useElements && vertexCount > 0)
					fwrite(decIndex_, sizeof(u16), vertexCount, f);
				fclose(f);
			}
			snprintf(path, sizeof(path), "game:/v4xhm_%04d_%03d.bin", (int)frameCount_, dumpIdx);
			f = fopen(path, "wb");
			if (f) {
				float vp[6] = { gstate.getViewportXCenter(), gstate.getViewportYCenter(), gstate.getViewportZCenter(),
					gstate.getViewportXScale(), gstate.getViewportYScale(), gstate.getViewportZScale() };
				fwrite(gstate.worldMatrix, sizeof(float), 12, f);
				fwrite(gstate.viewMatrix, sizeof(float), 12, f);
				fwrite(gstate.projMatrix, sizeof(float), 16, f);
				fwrite(vp, sizeof(float), 6, f);
				uint32_t meta[6] = { (uint32_t)lastVType_, (uint32_t)dec_->GetDecVtxFmt().stride, (uint32_t)dec_->GetDecVtxFmt().posoff,
					(uint32_t)vertexCount, (uint32_t)hwDecodedCount, useElements ? 1 : 0 };
				fwrite(meta, sizeof(uint32_t), 6, f);
				fclose(f);
			}
			snprintf(path, sizeof(path), "game:/v4xgw_%04d_%03d.bin", (int)frameCount_, dumpIdx);
			f = fopen(path, "wb");
			if (f) {
				const u8 *gp = Memory::GetPointerUnchecked(gstate_c.vertexAddr);
				if (gp && hwDecodedCount > 0)
					fwrite(gp, dec_->VertexSize(), hwDecodedCount, f);
				fclose(f);
			}
			{
				const float *dp = hwDecoded ? (const float *)(hwDecoded + dec_->GetDecVtxFmt().posoff) : nullptr;
				xsdk_log_write("TEMP-DIAG hwdump f=%d idx=%d vtype=%08x verts=%d stride=%d indices=%d useElem=%d maxIndex=%d cpuClip=%d clip=%d fmtPos=%d fmtStride=%d vaddr=%08x gsize=%d decpos0=%g,%g,%g bone0=%g,%g,%g",
					(int)frameCount_, dumpIdx, (unsigned)lastVType_, hwDecodedCount, (int)dec_->GetDecVtxFmt().stride, vertexCount, (int)useElements, maxIndex,
					(int)cpuClip.active, (int)clipInfoFlags_, (int)cpuClip.fmt.posoff, (int)cpuClip.fmt.stride, (unsigned)gstate_c.vertexAddr, (int)dec_->VertexSize(),
					dp ? dp[0] : 0.0f, dp ? dp[1] : 0.0f, dp ? dp[2] : 0.0f,
					gstate.boneMatrix[0], gstate.boneMatrix[1], gstate.boneMatrix[2]);
			}
			dumpIdx++;
		}
#endif
#if V4X_VERBOSE_DRAW_LOGS
		LogDrawSample(prim, vertexCount, true);
#endif

		// (TEMP-DIAG skip A/Bs removed: particles confirmed as glow source.)

		// Descriptor set (bindings 0..5). Written with raw Vulkan, then bound
		// through the v4x draw context for the active game pipeline. Reused
		// when every handle in it is unchanged (UBO offsets are dynamic).
		VkImageView nullImageView = (VkImageView)draw_->GetNativeObject(Draw::NativeObject::NULL_IMAGEVIEW);
		VkDescriptorImageInfo img[3] = {};
		img[0].imageView = imageView ? imageView : nullImageView; img[0].sampler = sampler;
		img[1].imageView = boundSecondary_ ? boundSecondary_ : nullImageView; img[1].sampler = samplerSecondaryNearest_;
		img[2].imageView = boundDepal_ ? boundDepal_ : nullImageView; img[2].sampler = (boundDepal_ && boundDepalSmoothed_) ? samplerSecondaryLinear_ : samplerSecondaryNearest_;
		VkDescriptorBufferInfo buf[2] = {};
		buf[0].buffer = baseBuf; buf[0].offset = 0; buf[0].range = ShaderManagerVulkan4Xenon::BaseBufferSize();
		buf[1].buffer = lightBuf; buf[1].offset = 0; buf[1].range = sizeof(UB_VS_Lights);
		const bool dsReused = dsCacheValid_ && lastDs_ != VK_NULL_HANDLE &&
			img[0].imageView == dsCacheImg_[0] && img[1].imageView == dsCacheImg_[1] && img[2].imageView == dsCacheImg_[2] &&
			img[0].sampler == dsCacheSamp_[0] && img[1].sampler == dsCacheSamp_[1] && img[2].sampler == dsCacheSamp_[2] &&
			buf[0].buffer == dsCacheBuf_[0] && buf[1].buffer == dsCacheBuf_[1];
		VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		dsai.descriptorPool = descPool_;
		dsai.descriptorSetCount = 1;
		dsai.pSetLayouts = &descSetLayout_;
		VkDescriptorSet ds = VK_NULL_HANDLE;
		VkResult dsResult = VK_SUCCESS;
		if (!dsReused) {
			if (descPoolResetPending_) { vkResetDescriptorPool(device_, descPool_, 0); descPoolResetPending_ = false; }
			dsResult = vkAllocateDescriptorSets(device_, &dsai, &ds);
		}
		if (dsReused || dsResult == VK_SUCCESS) {
			if (!dsReused) {
			V4XDrawStep("descriptor set allocated");
			VkWriteDescriptorSet w[5] = {};
			w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[0].dstSet = ds; w[0].dstBinding = DRAW_BINDING_TEXTURE; w[0].descriptorCount = 1; w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[0].pImageInfo = &img[0];
			w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[1].dstSet = ds; w[1].dstBinding = DRAW_BINDING_2ND_TEXTURE; w[1].descriptorCount = 1; w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1].pImageInfo = &img[1];
			w[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[2].dstSet = ds; w[2].dstBinding = DRAW_BINDING_DEPAL_TEXTURE; w[2].descriptorCount = 1; w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[2].pImageInfo = &img[2];
			w[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[3].dstSet = ds; w[3].dstBinding = DRAW_BINDING_DYNUBO_BASE; w[3].descriptorCount = 1; w[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[3].pBufferInfo = &buf[0];
			w[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[4].dstSet = ds; w[4].dstBinding = DRAW_BINDING_DYNUBO_LIGHT; w[4].descriptorCount = 1; w[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[4].pBufferInfo = &buf[1];
			vkUpdateDescriptorSets(device_, 5, w, 0, nullptr);
			V4XDrawStep("descriptors written");
			lastDs_ = ds;
			for (int i = 0; i < 3; i++) { dsCacheImg_[i] = img[i].imageView; dsCacheSamp_[i] = img[i].sampler; }
			dsCacheBuf_[0] = buf[0].buffer; dsCacheBuf_[1] = buf[1].buffer;
			dsCacheValid_ = true;
			}
		} else {
			ERROR_LOG(Log::G3D, "V4X: vkAllocateDescriptorSets failed (%d), skipping draw", (int)dsResult);
			ResetAfterSkippedDraw();
			return;
		}

		const uint32_t dynamicUBOOffsets[2] = { baseUBOOffset, lightUBOOffset };
		static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->BindGameDescriptorSet(lastDs_, dynamicUBOOffsets, 2);
		V4XDrawStep("descriptor set bound");

		// Upload the host scratch and bind through the DrawContext.
		pushVertex->Sync();
		draw_->BindVertexBuffer(pushVertex->Buffer(), vbOffset);
		static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->BindLitBuffer(litBuf, (int)cpuLitOffset);
		V4XDrawStep("vertex buffer bound");
		if (useElements) {
			if (vertexCount > 0) {
				VkBuffer ibuf;
				u32 ibOffset = (uint32_t)pushIndex->Push(decIndex_, sizeof(uint16_t) * vertexCount, 4, &ibuf);
				pushIndex->Sync();
				draw_->BindIndexBuffer(pushIndex->Buffer(), ibOffset);
				V4XDrawStep("index buffer bound");
				draw_->DrawIndexed(vertexCount, 0);
				V4XDrawStep("DrawIndexed done");
			}
		} else {
			draw_->Draw(vertexCount, 0);
			V4XDrawStep("Draw done");
		}
		if (useDepthRaster_) {
			DepthRasterSubmitHW(prim, vertexCount, cpuClip);
		}
#if V4X_PROFILE_SWSPLIT
		profHwMs_ += (time_now_d() - _h0) * 1000.0;
		profHwDraws_++;
#endif
	} else {
		gpuStats.perFrame.numSoftTransformedDraws++;

		PROFILE_LABEL("soft");
#if PPSSPP_TEMP_DIAG || V4X_PROFILE_SWSPLIT
		const double _t0 = time_now_d();
#endif
#if V4X_PROFILE_SWSPLIT
		double _swEnd = _t0;
#endif
		DecodeVerts(dec_, decoded_);
		int vertexCount = DecodeInds();

		bool hasColor = (lastVType_ & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate.isModeThrough()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate.getMaterialAmbientA() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate.getMaterialAmbientA() == 255) && (!gstate.isLightingEnabled() || gstate.getAmbientA() == 255);
		}

		gpuStats.perFrame.numVertsDrawn += vertexCount;
		prim = IndexGenerator::GeneralPrim((GEPrimitiveType)drawInds_[0].prim);

		if (useDepthRaster_) {
			DepthRasterPredecoded(prim, decoded_, numDecodedVerts_, dec_, vertexCount);
		}

		u16 *inds = decIndex_;

		if (gstate.getShadeMode() == GE_SHADE_FLAT) {
			IndexBufferProvokingLastToFirst(prim, inds, vertexCount);
		}

		bool textureNeedsApply = false;
		TextureApplyResult textureResult;

		if (gstate_c.IsDirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate.isModeClear() && gstate.isTextureMapEnabled()) {
			gstate_c.Clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
			gstate_c.dstSquared = false;

			textureResult = textureCache_->ApplyTexture(true);
			textureNeedsApply = true;
#if V4X_VERBOSE_DRAW_LOGS
			if (sampleFrame_ && textureResult.framebuffer) {
				const VirtualFramebuffer *src = textureResult.framebuffer;
				const VirtualFramebuffer *dst = framebufferManager_->GetCurrentRenderVFB();
				xsdk_log_write("V4XFBSRC f=%d prim=%d dst=%08x/%08x %dx%d src=%08x/%08x %dx%d tex=%08x fmt=%d",
					frameCount_, prim, dst ? dst->fb_address : 0, dst ? dst->fb_stride : 0,
					dst ? dst->width : 0, dst ? dst->height : 0,
					src->fb_address, src->fb_stride, src->width, src->height,
					gstate.getTextureAddress(0), (int)gstate.getTextureFormat());
			}
#endif
		} else if (gstate.getTextureAddress(0) == (gstate.getFrameBufRawAddress() | 0x04000000)) {
			gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
		}

#if PPSSPP_TEMP_DIAG || V4X_PROFILE_SWSPLIT
		const double _t1 = time_now_d();
#endif
		SoftwareTransformResult result{};
		SoftwareTransformParams params{};
		params.decoded = decoded_;
		params.transformed = transformed_;
		params.transformedExpanded = transformedExpanded_;
		params.allowClear = framebufferManager_->UseBufferedRendering();
		params.allowSeparateAlphaClear = false;
		params.everUsedEqualDepth = everUsedEqualDepth_;
		params.clipInfoFlags = clipInfoFlags_;
		params.trianglesReversed = BatchTrianglesReversed();

		const SoftwareTransformAction action = RunSoftwareTransform(params, prim, dec_->VertexType(), dec_->GetDecVtxFmt(), numDecodedVerts_, VERTEX_BUFFER_MAX, vertexCount, inds, RemainingIndices(inds), &result);
#if PPSSPP_TEMP_DIAG || V4X_PROFILE_SWSPLIT
		const double _t2 = time_now_d();
#endif
#if V4X_VERBOSE_DRAW_LOGS
		if (sampleFrame_ && action != SW_DRAW_INDEXED && action != SW_CLEAR) {
			xsdk_log_write("V4XSKIPSW f=%d action=%d prim=%d verts=%d texAddr=%08x texFmt=%d thru=%d clear=%d sc=%d,%d,%d,%d skipReason=%x",
				frameCount_, (int)action, prim, vertexCount, gstate.getTextureAddress(0), (int)gstate.getTextureFormat(),
				(int)gstate.isModeThrough(), (int)gstate.isModeClear(),
				dynState_.scissor.x, dynState_.scissor.y, dynState_.scissor.width, dynState_.scissor.height, (unsigned)gstate_c.skipDrawReason);
		}
#endif
		if (action == SW_DRAW_INDEXED) {
			if (textureNeedsApply) {
				textureCache_->ApplySampler(textureResult, clipInfoFlags_ & ClipInfoFlags::FlatZ, result.pixelMapped);
				textureCache_->GetVulkanHandles(imageView, sampler);
				if (imageView == VK_NULL_HANDLE)
					imageView = (VkImageView)draw_->GetNativeObject(gstate_c.textureIsArray ? Draw::NativeObject::NULL_IMAGEVIEW_ARRAY : Draw::NativeObject::NULL_IMAGEVIEW);
				if (sampler == VK_NULL_HANDLE)
					sampler = nullSampler_;
				if (gstate_c.dstSquared) {
					gstate_c.Dirty(DIRTY_BLEND_STATE);
				}
			}
			if (!lastPipeline_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE) || prim != lastPrim_) {
				if (prim != lastPrim_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE)) {
					ConvertStateToVulkanKey(*framebufferManager_, shaderManager_, prim, pipelineKey_, dynState_);
				}

				VShaderID vshaderID;
				FShaderID fshaderID;

				shaderManager_->GetShaderIDs(prim, dec_->VertexType(), &vshaderID, &fshaderID, pipelineState_, false, clipInfoFlags_);
#if V4X_VERBOSE_DRAW_LOGS
				diagVsId_ = vshaderID.ToUint64();
				diagFsId_ = fshaderID.ToUint64();
#endif
				_dbg_assert_msg_(vshaderID.Bit(VS_BIT_USE_HW_TRANSFORM) == false, "Bad vshader ID");
				Draw::Pipeline *pipeline = pipelineManager_->GetOrCreatePipeline(shaderManager_, pipelineLayout_, pipelineKey_, &dec_->decFmt, vshaderID, fshaderID, false, 0, framebufferManager_->GetMSAALevel(), false);
				if (!pipeline) {
					ResetAfterSkippedDraw();
					return;
				}
				V4XDrawStep("sw pipeline ready");
				BindShaderBlendTex();
				V4XDrawStep("sw blend tex bound");

				// Bind the v4x Draw::Pipeline through the DrawContext (see HW path note).
				Draw::Pipeline *currentPipeline = static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->GetCurrentPipeline();
				if (pipeline != lastPipeline_ || currentPipeline != pipeline) {
					gstate_c.Dirty(DIRTY_BLEND_STATE);
					lastPipeline_ = pipeline;
					draw_->BindPipeline(pipeline);
					V4XDrawStep("sw pipeline bound");
				} else {
#if V4X_VERBOSE_DRAW_LOGS
					if (sampleFrame_) {
						// TEMP-DIAG (Sonic Rivals composite): a draw kept the bound pipeline.
						xsdk_log_write("V4X: pipebind f=%d hw=0 bind=0 pipe=%p cur=%p", frameCount_, (void *)pipeline, (void *)currentPipeline);
					}
#endif
				}
				ApplyDrawStateLate(result.setStencil, result.stencilValue, dynState_.useBlendColor);
				V4XDrawStep("sw draw state applied");
				gstate_c.Clean(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
				gstate_c.Dirty(dirtyRequiresRecheck_);
				dirtyRequiresRecheck_ = 0;
				lastPipeline_ = pipeline;
			}
#if PPSSPP_TEMP_DIAG || V4X_PROFILE_SWSPLIT
			const double _t3 = time_now_d();
#endif

			lastPrim_ = prim;

			dirtyUniforms_ |= shaderManager_->UpdateUniforms(framebufferManager_->UseBufferedRendering(), result.pixelMapped);

			UpdateUBOs();
			V4XDrawStep("sw UBOs updated");

#if V4X_DIAG_DUMPS
			if (sampleFrame_ && frameCount_ >= 600 && frameCount_ < 608) {
				// TEMP-DIAG (flicker): per-draw screen-space verts + drawn indices.
				static int swDumpFrame = -1;
				static int swDumpIdx = 0;
				if (swDumpFrame != (int)frameCount_) { swDumpFrame = (int)frameCount_; swDumpIdx = 0; }
				char path[80];
				snprintf(path, sizeof(path), "game:/v4xsd_%04d_%03d.bin", (int)frameCount_, swDumpIdx);
				FILE *f = fopen(path, "wb");
				if (f) {
					fwrite(result.drawBuffer, sizeof(TransformedVertex), result.drawVertexCount, f);
					fclose(f);
				}
				snprintf(path, sizeof(path), "game:/v4xsi_%04d_%03d.bin", (int)frameCount_, swDumpIdx);
				f = fopen(path, "wb");
				if (f) {
					fwrite(inds, sizeof(u16), result.drawIndexCount, f);
					fclose(f);
				}
				xsdk_log_write("TEMP-DIAG swdump f=%d idx=%d prim=%d verts=%d indices=%d", (int)frameCount_, swDumpIdx, prim, result.drawVertexCount, result.drawIndexCount);
				swDumpIdx++;
			}
#endif
#if V4X_VERBOSE_DRAW_LOGS
			LogDrawSample(prim, vertexCount, false, result.drawBuffer, result.drawVertexCount);
#endif

			// Descriptor set (bindings 0..5), bound through the v4x draw context.
			// Reused when every handle in it is unchanged (see HW path).
			VkImageView nullImageView = (VkImageView)draw_->GetNativeObject(Draw::NativeObject::NULL_IMAGEVIEW);
			VkDescriptorImageInfo img[3] = {};
			img[0].imageView = imageView ? imageView : nullImageView; img[0].sampler = sampler;
			img[1].imageView = boundSecondary_ ? boundSecondary_ : nullImageView; img[1].sampler = samplerSecondaryNearest_;
			img[2].imageView = boundDepal_ ? boundDepal_ : nullImageView; img[2].sampler = (boundDepal_ && boundDepalSmoothed_) ? samplerSecondaryLinear_ : samplerSecondaryNearest_;
			VkDescriptorBufferInfo buf[2] = {};
			buf[0].buffer = baseBuf; buf[0].offset = 0; buf[0].range = ShaderManagerVulkan4Xenon::BaseBufferSize();
			buf[1].buffer = lightBuf; buf[1].offset = 0; buf[1].range = sizeof(UB_VS_Lights);
			const bool dsReused = dsCacheValid_ && lastDs_ != VK_NULL_HANDLE &&
				img[0].imageView == dsCacheImg_[0] && img[1].imageView == dsCacheImg_[1] && img[2].imageView == dsCacheImg_[2] &&
				img[0].sampler == dsCacheSamp_[0] && img[1].sampler == dsCacheSamp_[1] && img[2].sampler == dsCacheSamp_[2] &&
				buf[0].buffer == dsCacheBuf_[0] && buf[1].buffer == dsCacheBuf_[1];
			VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
			dsai.descriptorPool = descPool_;
			dsai.descriptorSetCount = 1;
			dsai.pSetLayouts = &descSetLayout_;
			VkDescriptorSet ds = VK_NULL_HANDLE;
			VkResult dsResult = VK_SUCCESS;
			if (!dsReused) {
				if (descPoolResetPending_) { vkResetDescriptorPool(device_, descPool_, 0); descPoolResetPending_ = false; }
				dsResult = vkAllocateDescriptorSets(device_, &dsai, &ds);
			}
			if (dsReused || dsResult == VK_SUCCESS) {
				if (!dsReused) {
				V4XDrawStep("sw descriptor set allocated");
				VkWriteDescriptorSet w[5] = {};
				w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[0].dstSet = ds; w[0].dstBinding = DRAW_BINDING_TEXTURE; w[0].descriptorCount = 1; w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[0].pImageInfo = &img[0];
				w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[1].dstSet = ds; w[1].dstBinding = DRAW_BINDING_2ND_TEXTURE; w[1].descriptorCount = 1; w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1].pImageInfo = &img[1];
				w[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[2].dstSet = ds; w[2].dstBinding = DRAW_BINDING_DEPAL_TEXTURE; w[2].descriptorCount = 1; w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[2].pImageInfo = &img[2];
				w[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[3].dstSet = ds; w[3].dstBinding = DRAW_BINDING_DYNUBO_BASE; w[3].descriptorCount = 1; w[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[3].pBufferInfo = &buf[0];
				w[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[4].dstSet = ds; w[4].dstBinding = DRAW_BINDING_DYNUBO_LIGHT; w[4].descriptorCount = 1; w[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[4].pBufferInfo = &buf[1];
				V4XDrawStep("sw descriptors prepared");
#if PPSSPP_TEMP_DIAG
				static bool loggedDescHandles = false;
				if (!loggedDescHandles) {
					loggedDescHandles = true;
					INFO_LOG(Log::G3D, "V4X: desc handles ds=%llx img=%llx samp=%llx sec=%llx depal=%llx base=%llx light=%llx",
						(unsigned long long)ds, (unsigned long long)imageView, (unsigned long long)sampler,
						(unsigned long long)boundSecondary_, (unsigned long long)boundDepal_,
						(unsigned long long)baseBuf, (unsigned long long)lightBuf);
				}
#endif
				vkUpdateDescriptorSets(device_, 5, w, 0, nullptr);
				V4XDrawStep("sw descriptors written");
				lastDs_ = ds;
				for (int i = 0; i < 3; i++) { dsCacheImg_[i] = img[i].imageView; dsCacheSamp_[i] = img[i].sampler; }
				dsCacheBuf_[0] = buf[0].buffer; dsCacheBuf_[1] = buf[1].buffer;
				dsCacheValid_ = true;
				}
			} else {
				ERROR_LOG(Log::G3D, "V4X: vkAllocateDescriptorSets failed (%d), skipping draw", (int)dsResult);
				ResetAfterSkippedDraw();
				return;
			}

			const uint32_t dynamicUBOOffsets[2] = { baseUBOOffset, lightUBOOffset };
			static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->BindGameDescriptorSet(lastDs_, dynamicUBOOffsets, 2);
			V4XDrawStep("sw descriptor set bound");

			VkBuffer vbuf, ibuf;
			u32 vbOffset = (uint32_t)pushVertex->Push(result.drawBuffer, result.drawVertexCount * sizeof(TransformedVertex), 4, &vbuf);
			u32 ibOffset = (uint32_t)pushIndex->Push(inds, sizeof(short) * result.drawIndexCount, 4, &ibuf);
			pushVertex->Sync();
			pushIndex->Sync();
			V4XDrawStep("sw buffers pushed");
			draw_->BindVertexBuffer(pushVertex->Buffer(), vbOffset);
			static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->BindLitBuffer(nullptr, 0);
			draw_->BindIndexBuffer(pushIndex->Buffer(), ibOffset);
			V4XDrawStep("sw buffers bound");
			draw_->DrawIndexed(result.drawIndexCount, 0);
			V4XDrawStep("sw DrawIndexed done");
#if PPSSPP_TEMP_DIAG || V4X_PROFILE_SWSPLIT
			const double _t4 = time_now_d();
#if PPSSPP_TEMP_DIAG
			diagSwSetupMs_ += (_t1 - _t0) * 1000.0;
			diagSwXformMs_ += (_t2 - _t1) * 1000.0;
			diagSwPipeMs_ += (_t3 - _t2) * 1000.0;
			diagSwDrawMs_ += (_t4 - _t3) * 1000.0;
#endif
#if V4X_PROFILE_SWSPLIT
			profSwSetupMs_ += (_t1 - _t0) * 1000.0;
			profSwXformMs_ += (_t2 - _t1) * 1000.0;
			profSwPipeMs_ += (_t3 - _t2) * 1000.0;
			profSwDrawMs_ += (_t4 - _t3) * 1000.0;
			profSwDraws_++;
			_swEnd = _t4;
#endif
#endif
		} else if (action == SW_CLEAR) {
			bool clearColor = gstate.isClearModeColorMask();
			bool clearAlpha = gstate.isClearModeAlphaMask();
			bool clearDepth = gstate.isClearModeDepthMask();
			Draw::Aspect mask = Draw::Aspect::NO_BIT;
			if (clearColor || clearAlpha) mask |= Draw::Aspect::COLOR_BIT;
			if (clearDepth) mask |= Draw::Aspect::DEPTH_BIT;
			if (clearAlpha) mask |= Draw::Aspect::STENCIL_BIT;
			draw_->Clear(mask, result.color, result.depth, result.color >> 24);
			if (gstate_c.Use(GPU_USE_CLEAR_RAM_HACK) && gstate.isClearModeColorMask() && (gstate.isClearModeAlphaMask() || gstate.FrameBufFormat() == GE_FORMAT_565)) {
				int scissorX1 = gstate.getScissorX1();
				int scissorY1 = gstate.getScissorY1();
				int scissorX2 = gstate.getScissorX2() + 1;
				int scissorY2 = gstate.getScissorY2() + 1;
				framebufferManager_->ApplyClearToMemory(scissorX1, scissorY1, scissorX2, scissorY2, result.color);
			}
		}
#if V4X_PROFILE_SWSPLIT
		// Everything in the SW branch outside the timed draw window (skips, clears, index fixes).
		profSwOtherMs_ += (time_now_d() - _swEnd) * 1000.0;
		if (action == SW_CLEAR) {
			profSwClears_++;
		} else if (action != SW_DRAW_INDEXED) {
			profSwSkips_++;
		}
#endif
	}

#if V4X_PROFILE_SWSPLIT
	const double _tail0 = time_now_d();
#endif
	ResetAfterDrawInline();

	framebufferManager_->SetColorUpdated(gstate_c.skipDrawReason);

#if PPSSPP_TEMP_DIAG || V4X_PROFILE_SWSPLIT
	const double flushElapsedMs = (time_now_d() - diagFlushStart) * 1000.0;
#endif
#if V4X_PROFILE_SWSPLIT
	profTailMs_ += (time_now_d() - _tail0) * 1000.0;
#endif
#if PPSSPP_TEMP_DIAG
	diagFlushMs_ += flushElapsedMs;
#endif
#if V4X_PROFILE_SWSPLIT
	profFlushMs_ += flushElapsedMs;
#endif
	gpuCommon_->NotifyFlush();
}

void DrawEngineVulkan4Xenon::ResetAfterSkippedDraw() {
	indexGen.Reset();
	numDecodedVerts_ = 0;
	numDrawVerts_ = 0;
	numDrawInds_ = 0;
	vertexCountInDrawCalls_ = 0;
	expandedVertsInDrawCalls_ = 0;
	numVertsToDecode_ = 0;
	decodeIndsCounter_ = 0;
	decodeVertsCounter_ = 0;
	gstate_c.vertexFullAlpha = true;
}

void DrawEngineVulkan4Xenon::UpdateUBOs() {
	if ((dirtyUniforms_ & DIRTY_BASE_UNIFORMS) || baseBuf == VK_NULL_HANDLE) {
		baseUBOOffset = shaderManager_->PushBaseBuffer(pushUBO_, &baseBuf);
		dirtyUniforms_ &= ~DIRTY_BASE_UNIFORMS;
	}
	if ((dirtyUniforms_ & DIRTY_LIGHT_UNIFORMS) || lightBuf == VK_NULL_HANDLE) {
		lightUBOOffset = shaderManager_->PushLightBuffer(pushUBO_, &lightBuf);
		dirtyUniforms_ &= ~DIRTY_LIGHT_UNIFORMS;
	}
}

#if V4X_VERBOSE_DRAW_LOGS
void DrawEngineVulkan4Xenon::LogDrawSample(int prim, int vertexCount, bool hw, const TransformedVertex *verts, int vertCountForBounds) {
	if (!sampleFrame_)
		return;
	float minX = 0, minY = 0, maxX = 0, maxY = 0;
	if (verts && vertCountForBounds > 0) {
		minX = maxX = verts[0].x;
		minY = maxY = verts[0].y;
		for (int i = 1; i < vertCountForBounds; i++) {
			minX = std::min(minX, verts[i].x);
			maxX = std::max(maxX, verts[i].x);
			minY = std::min(minY, verts[i].y);
			maxY = std::max(maxY, verts[i].y);
		}
	}
	// (TEMP-DIAG vertex dump removed: per-draw dumps now in the SW draw path.)
	if (gstate_c.textureIsFramebuffer && verts && vertCountForBounds > 0 && vertCountForBounds <= 8) {
		char vbuf[8 * 64] = {};
		int off = 0;
		for (int i = 0; i < vertCountForBounds && off < (int)sizeof(vbuf) - 64; i++) {
			off += snprintf(vbuf + off, sizeof(vbuf) - off, "(%.1f,%.1f z%.3f w%.3f u%.2f v%.2f uw%.2f)",
				verts[i].x, verts[i].y, verts[i].z, verts[i].pos_w, verts[i].u, verts[i].v, verts[i].uv_w);
		}
		xsdk_log_write("V4XFBDRAW f=%d prim=%d n=%d vp=%.0f,%.0f,%.0f,%.0f off=%.1f,%.1f vpS=%.1f,%.1f vpO=%.1f,%.1f clip=%x vs=%016llx fs=%016llx %s", frameCount_, prim, vertCountForBounds,
			dynState_.viewport.x, dynState_.viewport.y, dynState_.viewport.width, dynState_.viewport.height,
			gstate.getOffsetX(), gstate.getOffsetY(),
			gstate.getViewportXScale(), gstate.getViewportYScale(), gstate.getViewportXCenter(), gstate.getViewportYCenter(),
			(unsigned)clipInfoFlags_, (unsigned long long)diagVsId_, (unsigned long long)diagFsId_, vbuf);
	}
	const VirtualFramebuffer *rtVfb = framebufferManager_ ? framebufferManager_->GetCurrentRenderVFB() : nullptr;
	xsdk_log_write("V4XDRAW f=%d %s prim=%d verts=%d vtype=%08x rt=%p texEn=%d texAddr=%08x texFmt=%d fb=%d depal=%d depalBound=%d img=%llx blend=%d srcC=%u dstC=%u wmask=%x cull=%u depthT=%d dwrite=%d dfunc=%d cmpOp=%d stencil=%d logic=%d vp=%.0f,%.0f,%.0f,%.0f sc=%d,%d,%d,%d imgNull=%d sampFallback=%d aTest=%d cTest=%d fog=%d clear=%d thru=%d bnd=%.0f,%.0f-%.0f,%.0f",
		frameCount_, hw ? "HW" : "SW", prim, vertexCount, (unsigned)lastVType_, (void *)(rtVfb ? rtVfb->fbo : nullptr),
		(int)gstate.isTextureMapEnabled(), gstate.getTextureAddress(0), (int)gstate.getTextureFormat(),
		(int)gstate_c.textureIsFramebuffer, (int)gstate_c.shaderDepalMode, boundDepal_ != VK_NULL_HANDLE, (unsigned long long)imageView,
		(int)pipelineKey_.blendEnable, pipelineKey_.srcColor, pipelineKey_.destColor, pipelineKey_.colorWriteMask,
		pipelineKey_.cullMode, (int)pipelineKey_.depthTestEnable, (int)pipelineKey_.depthWriteEnable, (int)gstate.getDepthTestFunction(), (int)pipelineKey_.depthCompareOp, (int)pipelineKey_.stencilTestEnable, (int)pipelineKey_.logicOpEnable,
		dynState_.viewport.x, dynState_.viewport.y, dynState_.viewport.width, dynState_.viewport.height,
		dynState_.scissor.x, dynState_.scissor.y, dynState_.scissor.width, dynState_.scissor.height,
		(int)(imageView == VK_NULL_HANDLE), (int)(sampler == nullSampler_),
		(int)gstate.isAlphaTestEnabled(), (int)gstate.isColorTestEnabled(), (int)gstate.isFogEnabled(),
		(int)gstate.isModeClear(), (int)gstate.isModeThrough(), minX, minY, maxX, maxY);
}
#endif

void DrawEngineVulkan4Xenon::ApplyDrawStateLate(bool applyStencilRef, uint8_t stencilRef, bool useBlendConstant) {
	// The DrawContext resets its viewport and scissor to the whole target whenever a
	// render pass starts, and did not record that in gstate_c, so always set them.
	draw_->SetScissorRect(dynState_.scissor.x, dynState_.scissor.y, dynState_.scissor.width, dynState_.scissor.height);
	Draw::Viewport vp;
	vp.TopLeftX = dynState_.viewport.x;
	vp.TopLeftY = dynState_.viewport.y;
	vp.Width = dynState_.viewport.width;
	vp.Height = dynState_.viewport.height;
	vp.MinDepth = dynState_.viewport.minDepth;
	vp.MaxDepth = dynState_.viewport.maxDepth;
	draw_->SetViewport(vp);
	if ((gstate_c.IsDirty(DIRTY_DEPTHSTENCIL_STATE) && dynState_.useStencil) || applyStencilRef) {
		draw_->SetStencilParams(dynState_.stencilWriteMask, dynState_.stencilCompareMask, applyStencilRef ? stencilRef : dynState_.stencilRef);
	}
	if (gstate_c.IsDirty(DIRTY_BLEND_STATE) && useBlendConstant) {
		draw_->SetBlendFactor(dynState_.blendColor);
	}
}

// These tables all fit into u8s.
static constexpr VkBlendFactor vkBlendFactorLookup[(size_t)BlendFactor::COUNT] = {
	VK_BLEND_FACTOR_ZERO,
	VK_BLEND_FACTOR_ONE,
	VK_BLEND_FACTOR_SRC_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
	VK_BLEND_FACTOR_DST_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
	VK_BLEND_FACTOR_SRC_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
	VK_BLEND_FACTOR_DST_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
	VK_BLEND_FACTOR_CONSTANT_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
	VK_BLEND_FACTOR_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_SRC1_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
	VK_BLEND_FACTOR_SRC1_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
	VK_BLEND_FACTOR_MAX_ENUM,
};

static constexpr VkBlendOp vkBlendEqLookup[(size_t)BlendEq::COUNT] = {
	VK_BLEND_OP_ADD,
	VK_BLEND_OP_SUBTRACT,
	VK_BLEND_OP_REVERSE_SUBTRACT,
	VK_BLEND_OP_MIN,
	VK_BLEND_OP_MAX,
};

static constexpr VkCompareOp compareOps[] = {
	VK_COMPARE_OP_NEVER,
	VK_COMPARE_OP_ALWAYS,
	VK_COMPARE_OP_EQUAL,
	VK_COMPARE_OP_NOT_EQUAL,
	VK_COMPARE_OP_LESS,
	VK_COMPARE_OP_LESS_OR_EQUAL,
	VK_COMPARE_OP_GREATER,
	VK_COMPARE_OP_GREATER_OR_EQUAL,
};

static constexpr VkStencilOp stencilOps[] = {
	VK_STENCIL_OP_KEEP,
	VK_STENCIL_OP_ZERO,
	VK_STENCIL_OP_REPLACE,
	VK_STENCIL_OP_INVERT,
	VK_STENCIL_OP_INCREMENT_AND_CLAMP,
	VK_STENCIL_OP_DECREMENT_AND_CLAMP,
	VK_STENCIL_OP_KEEP, // reserved
	VK_STENCIL_OP_KEEP, // reserved
};

static constexpr VkPrimitiveTopology primToVulkan[8] = {
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, // We convert points to triangles.
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, // We convert lines to triangles.
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, // We convert line strips to triangles.
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,  // Vulkan doesn't do quads.
};

static constexpr VkLogicOp logicOps[] = {
	VK_LOGIC_OP_CLEAR,
	VK_LOGIC_OP_AND,
	VK_LOGIC_OP_AND_REVERSE,
	VK_LOGIC_OP_COPY,
	VK_LOGIC_OP_AND_INVERTED,
	VK_LOGIC_OP_NO_OP,
	VK_LOGIC_OP_XOR,
	VK_LOGIC_OP_OR,
	VK_LOGIC_OP_NOR,
	VK_LOGIC_OP_EQUIVALENT,
	VK_LOGIC_OP_INVERT,
	VK_LOGIC_OP_OR_REVERSE,
	VK_LOGIC_OP_COPY_INVERTED,
	VK_LOGIC_OP_OR_INVERTED,
	VK_LOGIC_OP_NAND,
	VK_LOGIC_OP_SET,
};

void DrawEngineVulkan4Xenon::ConvertStateToVulkanKey(FramebufferManagerVulkan4Xenon &fbManager, ShaderManagerVulkan4Xenon *shaderManager, int prim, VulkanPipelineRasterStateKey &key, VulkanDynamicState &dynState) {
	(void)shaderManager;
	key.topology = primToVulkan[prim];

	bool useBufferedRendering = framebufferManager_->UseBufferedRendering();

	if (gstate_c.IsDirty(DIRTY_BLEND_STATE)) {
		if (gstate.isModeClear()) {
			key.logicOpEnable = false;
			key.logicOp = VK_LOGIC_OP_CLEAR;
			key.blendEnable = false;
			key.blendOpColor = VK_BLEND_OP_ADD;
			key.blendOpAlpha = VK_BLEND_OP_ADD;
			key.srcColor = VK_BLEND_FACTOR_ONE;
			key.srcAlpha = VK_BLEND_FACTOR_ONE;
			key.destColor = VK_BLEND_FACTOR_ZERO;
			key.destAlpha = VK_BLEND_FACTOR_ZERO;
			dynState.useBlendColor = false;

			// The bits match VK_COLOR_COMPONENT_R_BIT etc.
			key.colorWriteMask = ClearModeChannelMask();
		} else {
			// The second texture is not bound yet, so no framebuffer read: the shader-side
			// blending replacements can't sample the target. Hardware blend handles the
			// standard modes; the rest fall back to whatever the GE state maps to.
			pipelineState_.Convert(draw_->GetShaderLanguageDesc().bitwiseOps, false);
			GenericMaskState &maskState = pipelineState_.maskState;
			GenericBlendState &blendState = pipelineState_.blendState;
			GenericLogicState &logicState = pipelineState_.logicState;

			if (pipelineState_.FramebufferRead() && useBufferedRendering) {
				ApplyFramebufferRead(&fboTexBindState_);
				// The shader takes over the responsibility for blending, so recompute.
				// We might still end up using blend to write something to alpha.
				ApplyStencilReplaceAndLogicOpIgnoreBlend(blendState.replaceAlphaWithStencil, blendState);
				dirtyRequiresRecheck_ |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
			} else {
				if (fboTexBound_) {
					boundSecondary_ = VK_NULL_HANDLE;
					fboTexBound_ = false;
					dirtyRequiresRecheck_ |= DIRTY_FRAGMENTSHADER_STATE;
					gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
				}
			}

			if (blendState.blendEnabled) {
				key.blendEnable = true;
				key.blendOpColor = vkBlendEqLookup[(size_t)blendState.eqColor];
				key.blendOpAlpha = vkBlendEqLookup[(size_t)blendState.eqAlpha];
				key.srcColor = vkBlendFactorLookup[(size_t)blendState.srcColor];
				key.srcAlpha = vkBlendFactorLookup[(size_t)blendState.srcAlpha];
				key.destColor = vkBlendFactorLookup[(size_t)blendState.dstColor];
				key.destAlpha = vkBlendFactorLookup[(size_t)blendState.dstAlpha];
				if (blendState.dirtyShaderBlendFixValues) {
					dirtyRequiresRecheck_ |= DIRTY_SHADERBLEND;
					gstate_c.Dirty(DIRTY_SHADERBLEND);
				}
				dynState.useBlendColor = blendState.useBlendColor;
				if (blendState.useBlendColor) {
					blendState.blendColorToFloat4(dynState.blendColor);
				}
			} else {
				key.blendEnable = false;
				key.blendOpColor = VK_BLEND_OP_ADD;
				key.blendOpAlpha = VK_BLEND_OP_ADD;
				key.srcColor = VK_BLEND_FACTOR_ONE;
				key.srcAlpha = VK_BLEND_FACTOR_ONE;
				key.destColor = VK_BLEND_FACTOR_ZERO;
				key.destAlpha = VK_BLEND_FACTOR_ZERO;
				dynState.useBlendColor = false;
			}

			key.colorWriteMask = maskState.channelMask;  // flags match

			if (logicState.logicOpEnabled) {
				key.logicOpEnable = true;
				key.logicOp = logicOps[(int)logicState.logicOp];
			} else {
				key.logicOpEnable = false;
				key.logicOp = VK_LOGIC_OP_COPY;
			}
		}
	}

	if (gstate_c.IsDirty(DIRTY_RASTER_STATE)) {
		bool wantCull = !gstate.isModeClear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate.isCullEnabled();
		key.cullMode = wantCull ? (gstate.getCullMode() ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT) : VK_CULL_MODE_NONE;
		// The v4x layer refuses depthClampEnable, and the caps don't advertise the feature.
		key.depthClampEnable = false;
	}

	if (gstate_c.IsDirty(DIRTY_DEPTHSTENCIL_STATE)) {
		GenericStencilFuncState stencilState;
		ConvertStencilFuncState(stencilState);

		if (gstate.isModeClear()) {
			key.depthTestEnable = true;
			key.depthCompareOp = VK_COMPARE_OP_ALWAYS;
			key.depthWriteEnable = gstate.isClearModeDepthMask();

			// Stencil Test
			bool alphaMask = gstate.isClearModeAlphaMask();
			if (alphaMask) {
				key.stencilTestEnable = true;
				key.stencilCompareOp = VK_COMPARE_OP_ALWAYS;
				key.stencilPassOp = VK_STENCIL_OP_REPLACE;
				key.stencilFailOp = VK_STENCIL_OP_REPLACE;
				key.stencilDepthFailOp = VK_STENCIL_OP_REPLACE;
				dynState.useStencil = true;
				// In clear mode, the stencil value is set to the alpha value of the vertex.
				dynState.stencilRef = 0xFF;
				dynState.stencilWriteMask = stencilState.writeMask;
			} else {
				key.stencilTestEnable = false;
				key.stencilCompareOp = VK_COMPARE_OP_ALWAYS;
				key.stencilPassOp = VK_STENCIL_OP_REPLACE;
				key.stencilFailOp = VK_STENCIL_OP_REPLACE;
				key.stencilDepthFailOp = VK_STENCIL_OP_REPLACE;
				dynState.useStencil = false;
			}
		} else {
			// Depth Test
			if (!IsDepthTestEffectivelyDisabled()) {
				key.depthTestEnable = true;
				key.depthCompareOp = compareOps[DepthTestFunctionForDraw()];
				key.depthWriteEnable = gstate.isDepthWriteEnabled();
				UpdateEverUsedEqualDepth(gstate.getDepthTestFunction());
				// (TEMP-DIAG depth A/Bs removed: see FINDINGS 2026-12-14.)
			} else {
				key.depthTestEnable = false;
				key.depthWriteEnable = false;
				key.depthCompareOp = VK_COMPARE_OP_ALWAYS;
			}

			// Stencil Test
			if (stencilState.enabled) {
				key.stencilTestEnable = true;
				key.stencilCompareOp = compareOps[stencilState.testFunc];
				key.stencilPassOp = stencilOps[stencilState.zPass];
				key.stencilFailOp = stencilOps[stencilState.sFail];
				key.stencilDepthFailOp = stencilOps[stencilState.zFail];
				dynState.useStencil = true;
				dynState.stencilRef = stencilState.testRef;
				dynState.stencilCompareMask = stencilState.testMask;
				dynState.stencilWriteMask = stencilState.writeMask;

				// Nasty special case for Spongebob and similar where it tries to write zeros to alpha/stencil during
				// depth-fail. We can't write to alpha then because the pixel is killed. However, we can invert the depth
				// test and modify the alpha function...
				if (SpongebobDepthInverseConditions(stencilState)) {
					key.blendEnable = true;
					key.blendOpAlpha = VK_BLEND_OP_ADD;
					key.blendOpColor = VK_BLEND_OP_ADD;
					key.srcColor = VK_BLEND_FACTOR_ZERO;
					key.destColor = VK_BLEND_FACTOR_ZERO;
					key.logicOpEnable = false;
					key.srcAlpha = VK_BLEND_FACTOR_ZERO;
					key.destAlpha = VK_BLEND_FACTOR_ZERO;
					key.colorWriteMask = VK_COLOR_COMPONENT_A_BIT;
					key.depthCompareOp = VK_COMPARE_OP_LESS;  // Inverse of GREATER_EQUAL
					key.stencilCompareOp = VK_COMPARE_OP_ALWAYS;
					// Invert
					key.stencilPassOp = VK_STENCIL_OP_ZERO;
					key.stencilFailOp = VK_STENCIL_OP_ZERO;
					key.stencilDepthFailOp = VK_STENCIL_OP_KEEP;

					dirtyRequiresRecheck_ |= DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE;
					gstate_c.Dirty(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
				}
			} else {
				key.stencilTestEnable = false;
				key.stencilCompareOp = VK_COMPARE_OP_ALWAYS;
				key.stencilPassOp = VK_STENCIL_OP_REPLACE;
				key.stencilFailOp = VK_STENCIL_OP_REPLACE;
				key.stencilDepthFailOp = VK_STENCIL_OP_REPLACE;
				dynState.useStencil = false;
			}
		}
	}

	if (gstate_c.IsDirty(DIRTY_VIEWPORTSCISSOR_STATE)) {
		ViewportAndScissor vpAndScissor;
		ConvertViewportAndScissor(
			fbManager.GetDisplayLayoutConfigCopy(),
			fbManager.UseBufferedRendering(),
			(float)fbManager.GetRenderWidth(), (float)fbManager.GetRenderHeight(),
			fbManager.GetTargetBufferWidth(), fbManager.GetTargetBufferHeight(),
			vpAndScissor);
		VkViewport &vp = dynState.viewport;
		vp.x = vpAndScissor.viewportX;
		vp.y = vpAndScissor.viewportY;
		vp.width = vpAndScissor.viewportW;
		vp.height = vpAndScissor.viewportH;
		vp.minDepth = 0.0f;
		vp.maxDepth = 1.0f;
		ScissorRect &scissor = dynState.scissor;
		scissor.x = vpAndScissor.scissorX;
		scissor.y = vpAndScissor.scissorY;
		scissor.width = std::max(0, vpAndScissor.scissorW);
		scissor.height = std::max(0, vpAndScissor.scissorH);
	}
}

void DrawEngineVulkan4Xenon::BindShaderBlendTex() {
	if (!gstate.isModeClear() && fboTexBindState_ == FBO_TEX_COPY_BIND_TEX) {
		VirtualFramebuffer *curRenderVfb = framebufferManager_->GetCurrentRenderVFB();
		bool bindResult = framebufferManager_->BindFramebufferAsColorTexture(1, curRenderVfb, ShaderReadBindFlags(), Draw::ALL_LAYERS);
		_dbg_assert_(bindResult);
		boundSecondary_ = (VkImageView)draw_->GetNativeObject(Draw::NativeObject::BOUND_TEXTURE1_IMAGEVIEW);
		fboTexBound_ = true;
		fboTexBindState_ = FBO_TEX_NONE;
		// Must dirty blend state here so we re-copy next time.  Example: Lunar's spell effects.
		dirtyRequiresRecheck_ |= DIRTY_BLEND_STATE;
	} else {
		boundSecondary_ = VK_NULL_HANDLE;
	}
}
