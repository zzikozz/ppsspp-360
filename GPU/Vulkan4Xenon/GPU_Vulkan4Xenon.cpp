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

#include <thread>

#include "Common/Profiler/Profiler.h"

#include "Common/Log.h"
#include "Common/TimeUtil.h"
#include "Common/File/FileUtil.h"
#include "Common/GPU/GraphicsContext.h"
#include "Common/StringUtils.h"
#include "Common/Data/Text/StringWriter.h"
#include "Common/VR/PPSSPPVR.h"

#include "Core/Config.h"
#include "Core/Reporting.h"
#include "Core/System.h"
#include "Core/ELF/ParamSFO.h"

#include "GPU/GPUState.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/ShaderCommon.h"
#include "GPU/Vulkan4Xenon/GPU_Vulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/FramebufferManagerVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/TextureCacheVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/ShaderManagerVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/PipelineManagerVulkan4Xenon.h"

GPU_Vulkan4Xenon::GPU_Vulkan4Xenon(GraphicsContext *gfxCtx, Draw::DrawContext *draw)
	: GPUCommonHW(gfxCtx, draw), drawEngine_(draw) {
	_assert_(draw);
	(void)gfxCtx;  // No API context (VulkanContext) in the v4x backend.
	INFO_LOG(Log::G3D, "V4X: GPU ctor: checking features");

	uint32_t features = CheckGPUFeatures();
	INFO_LOG(Log::G3D, "V4X: GPU ctor: features %08x", features);
	gstate_c.SetUseFlags(features);
	INFO_LOG(Log::G3D, "V4X: GPU ctor: flags set");

	// No VulkanContext / VulkanRenderManager in this backend. The v4x DrawContext
	// owns the VkDevice / VkQueue (GetNativeObject) and the command buffer.

	INFO_LOG(Log::G3D, "V4X: GPU ctor: creating shader manager");
	shaderManagerVulkan_ = new ShaderManagerVulkan4Xenon(draw);
	INFO_LOG(Log::G3D, "V4X: GPU ctor: creating pipeline manager");
	pipelineManager_ = new PipelineManagerVulkan4Xenon(draw);
	INFO_LOG(Log::G3D, "V4X: GPU ctor: creating framebuffer manager");
	framebufferManagerVulkan_ = new FramebufferManagerVulkan4Xenon(draw);
	INFO_LOG(Log::G3D, "V4X: GPU ctor: framebuffer manager created");
	framebufferManager_ = framebufferManagerVulkan_;
	drawEngineCommon_ = &drawEngine_;
	INFO_LOG(Log::G3D, "V4X: GPU ctor: creating texture cache");
	textureCacheVulkan_ = new TextureCacheVulkan4Xenon(draw, framebufferManager_->GetDraw2D(), nullptr);  // VulkanContext not used by v4x.
	textureCache_ = textureCacheVulkan_;
	shaderManager_ = shaderManagerVulkan_;
	INFO_LOG(Log::G3D, "V4X: GPU ctor: managers created");

	drawEngine_.SetGPUCommon(this);
	drawEngine_.SetTextureCache(textureCacheVulkan_);
	drawEngine_.SetFramebufferManager(framebufferManagerVulkan_);
	drawEngine_.SetShaderManager(shaderManagerVulkan_);
	drawEngine_.SetPipelineManager(pipelineManager_);
	drawEngine_.Init();
	framebufferManagerVulkan_->SetTextureCache(textureCacheVulkan_);
	framebufferManagerVulkan_->SetDrawEngine(&drawEngine_);
	framebufferManagerVulkan_->SetShaderManager(shaderManagerVulkan_);
	textureCacheVulkan_->SetFramebufferManager(framebufferManagerVulkan_);
	textureCacheVulkan_->SetShaderManager(shaderManagerVulkan_);
	textureCacheVulkan_->SetDrawEngine(&drawEngine_);

	// Sanity check gstate
	if ((int *)&gstate.transferstart - (int *)&gstate != 0xEA) {
		ERROR_LOG(Log::G3D, "gstate has drifted out of sync!");
	}

	BuildReportingInfo();

	textureCache_->NotifyConfigChanged();

	drawEngine_.InitDeviceObjects();  // Creates the pipeline layout. Required for loading the disk cache.

	framebufferManagerVulkan_->Init(msaaLevel_);

	// Load shader cache. The pipelines are created in the background, see IsLoadingShaderCache.
	std::string discID = g_paramSFO.GetDiscID();
	if (discID.size()) {
		File::CreateFullPath(GetSysDirectory(DIRECTORY_APP_CACHE));
		shaderCachePath_ = GetSysDirectory(DIRECTORY_APP_CACHE) / (discID + ".vkshadercache");
		LoadCache(shaderCachePath_);
	}

	InitDeviceObjects();
}

bool GPU_Vulkan4Xenon::IsLoadingShaderCache() const {
	// No render manager / background pipeline compilation in the v4x bring-up.
	return false;
}

void GPU_Vulkan4Xenon::LoadCache(const Path &filename) {
	_dbg_assert_(draw_);
	if (!g_Config.bShaderCache) {
		WARN_LOG(Log::G3D, "Shader cache disabled. Not loading.");
		return;
	}

	FILE *f = File::OpenCFile(filename, "rb");
	if (!f)
		return;
	if (!VerifyShaderCacheChecksum(filename)) {
		WARN_LOG(Log::G3D, "Old or damaged Vulkan shader cache (no matching checksum) - rebuilding.");
		fclose(f);
		File::Delete(filename);
		return;
	}

	bool result = ShaderManagerVulkan4Xenon::LoadCacheFlags(f, &drawEngine_);
	if (!result) {
		WARN_LOG(Log::G3D, "ShaderManagerVulkan4Xenon failed to load cache header.");
	}
	if (result) {
		gstate_c.SetUseFlags(CheckGPUFeatures());
		result = shaderManagerVulkan_->LoadCache(f);
		if (!result) {
			WARN_LOG(Log::G3D, "ShaderManagerVulkan4Xenon failed to load cache.");
		}
	}
	if (result) {
		result = pipelineManager_->LoadPipelineCache(f, false, shaderManagerVulkan_, draw_, drawEngine_.GetPipelineLayout(), msaaLevel_);
	}
	fclose(f);

	if (!result) {
		WARN_LOG(Log::G3D, "Incompatible Vulkan pipeline cache - rebuilding.");
		File::Delete(filename);
	} else {
		INFO_LOG(Log::G3D, "Loaded Vulkan pipeline cache.");
	}
}

void GPU_Vulkan4Xenon::SaveCache(const Path &filename) {
	if (!g_Config.bShaderCache) {
		INFO_LOG(Log::G3D, "Shader cache disabled. Not saving.");
		return;
	}

	if (!draw_) {
		WARN_LOG(Log::G3D, "Not saving shaders - shutting down from in-game.");
		return;
	}

	FILE *f = File::OpenCFile(filename, "wb");
	if (!f)
		return;
	shaderManagerVulkan_->SaveCache(f, &drawEngine_);
	pipelineManager_->SavePipelineCache(f, false, shaderManagerVulkan_, draw_);
	fclose(f);
	if (AppendShaderCacheChecksum(filename)) {
		INFO_LOG(Log::G3D, "Saved Vulkan pipeline cache");
	} else {
		ERROR_LOG(Log::G3D, "Failed to write the Vulkan pipeline cache");
		File::Delete(filename);
	}
	// Note: g_spirvCache is a VulkanContext concept and is not used by the v4x backend.
}

GPU_Vulkan4Xenon::~GPU_Vulkan4Xenon() {
	SaveCache(shaderCachePath_);

	delete pipelineManager_;
	pipelineManager_ = nullptr;

	// Note: We save the cache in DeviceLost
	DestroyDeviceObjects();
	drawEngine_.DeviceLost();
	shaderManager_->ClearShaders();

	// other managers are deleted in ~GPUCommonHW.
}

u32 GPU_Vulkan4Xenon::CheckGPUFeatures() const {
	uint32_t features = GPUCommonHW::CheckGPUFeatures();
	INFO_LOG(Log::G3D, "V4X: CheckGPUFeatures: base %08x", features);

	// No VulkanContext: pre-rotation is not available in the v4x bring-up.

	if (!draw_->GetBugs().Has(Draw::Bugs::PVR_BAD_16BIT_TEXFORMATS)) {
		uint32_t fmt4444 = draw_->GetDataFormatSupport(Draw::DataFormat::B4G4R4A4_UNORM_PACK16);
		uint32_t fmt1555 = draw_->GetDataFormatSupport(Draw::DataFormat::A1R5G5B5_UNORM_PACK16);
		uint32_t fmt565 = draw_->GetDataFormatSupport(Draw::DataFormat::R5G6B5_UNORM_PACK16);
		if ((fmt4444 & Draw::FMT_TEXTURE) && (fmt565 & Draw::FMT_TEXTURE) && (fmt1555 & Draw::FMT_TEXTURE)) {
			features |= GPU_USE_16BIT_FORMATS;
		} else {
			INFO_LOG(Log::G3D, "Deficient texture format support: 4444: %d  1555: %d  565: %d", fmt4444, fmt1555, fmt565);
		}
	}
	INFO_LOG(Log::G3D, "V4X: CheckGPUFeatures: formats %08x", features);

	if (IsVREnabled() || g_Config.bForceVR) {
		features |= GPU_USE_VIRTUAL_REALITY;
		features &= ~GPU_USE_VS_RANGE_CULLING;
		if (IsVREnabled() && GetVRPassesCount() > 1 && draw_->GetDeviceCaps().multiViewSupported) {
			features |= GPU_USE_SINGLE_PASS_STEREO;
		}
	} else if (g_Config.bStereoRendering && draw_->GetDeviceCaps().multiViewSupported) {
		features |= GPU_USE_SINGLE_PASS_STEREO;
		features |= GPU_USE_SIMPLE_STEREO_PERSPECTIVE;
	}
	INFO_LOG(Log::G3D, "V4X: CheckGPUFeatures: VR %08x", features);

	if (draw_->GetBugs().Has(Draw::Bugs::UNIFORM_INDEXING_BROKEN)) {
		features &= ~GPU_USE_LIGHT_UBERSHADER;
	}

	// No framebuffer-read copy path yet: BindShaderBlendTex() is a stub and
	// ConvertStateToVulkanKey passes fbReadAllowed=false, so shader blending
	// replacements could never sample the target. Stop advertising it; hardware
	// blend handles the standard modes. Re-enable with the fb-read implementation.
	features &= ~GPU_USE_SHADER_BLENDING;

	features |= GPU_USE_FRAMEBUFFER_ARRAYS;
	uint32_t result = CheckGPUFeaturesLate(features);
	INFO_LOG(Log::G3D, "V4X: CheckGPUFeatures: late %08x", result);
	return result;
}

void GPU_Vulkan4Xenon::BeginHostFrame(const DisplayLayoutConfig &config) {
	GPUCommonHW::BeginHostFrame(config);

	drawEngine_.BeginFrame();
	textureCache_->StartFrame();

	framebufferManager_->BeginFrame(config);

	gstate_c.Dirty(DIRTY_ALL);

	if (gstate_c.useFlagsChanged) {
		WARN_LOG(Log::G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		pipelineManager_->Clear();
		shaderManager_->ClearShaders();
		framebufferManager_->ClearAllDepthBuffers();
		gstate_c.useFlagsChanged = false;
	}

	if (dumpNextFrame_) {
		NOTICE_LOG(Log::G3D, "DUMPING THIS FRAME");
		dumpThisFrame_ = true;
		dumpNextFrame_ = false;
	} else if (dumpThisFrame_) {
		dumpThisFrame_ = false;
	}
}

void GPU_Vulkan4Xenon::EndHostFrame() {
	drawEngine_.EndFrame();

	GPUCommonHW::EndHostFrame();
}

// Needs to be called on GPU thread, not reporting thread.
void GPU_Vulkan4Xenon::BuildReportingInfo() {
	// No VulkanContext: report the device name from the DrawContext caps.
	const Draw::DeviceCaps &caps = draw_->GetDeviceCaps();
	reportingPrimaryInfo_ = caps.deviceName;
	reportingFullInfo_ = StringFromFormat("Vulkan4Xenon (%s)", caps.deviceName);

	Reporting::UpdateConfig();
}

void GPU_Vulkan4Xenon::FinishDeferred() {
	drawEngine_.FinishDeferred();
}

void GPU_Vulkan4Xenon::InitDeviceObjects() {
	INFO_LOG(Log::G3D, "GPU_Vulkan4Xenon::InitDeviceObjects");
	// No VulkanRenderManager queue-runner hacks in the v4x bring-up.
}

void GPU_Vulkan4Xenon::DestroyDeviceObjects() {
	INFO_LOG(Log::G3D, "GPU_Vulkan4Xenon::DestroyDeviceObjects");
}

void GPU_Vulkan4Xenon::CheckRenderResized(const DisplayLayoutConfig &config) {
	if (renderResized_) {
		GPUCommonHW::CheckRenderResized(config);
		pipelineManager_->InvalidateMSAAPipelines();
		framebufferManager_->ReleasePipelines();
	}
}

void GPU_Vulkan4Xenon::DeviceLost() {
	if (shaderCachePath_.Valid()) {
		SaveCache(shaderCachePath_);
	}
	DestroyDeviceObjects();
	pipelineManager_->DeviceLost();

	GPUCommonHW::DeviceLost();
}

void GPU_Vulkan4Xenon::DeviceRestore(Draw::DrawContext *draw) {
	GPUCommonHW::DeviceRestore(draw);  // this updates draw_.
	pipelineManager_->DeviceRestore(nullptr);

	InitDeviceObjects();

	if (shaderCachePath_.Valid()) {
		LoadCache(shaderCachePath_);
	}
}

void GPU_Vulkan4Xenon::GetStats(StringWriter &w) {
	const DrawEngineVulkan4XenonStats &drawStats = drawEngine_.GetStats();
	w.F("Vertex, Fragment, Pipelines loaded: %i, %i, %i\n"
		"Pushbuffer space used: Vtx %d, Idx %d\n",
		shaderManagerVulkan_->GetNumVertexShaders(),
		shaderManagerVulkan_->GetNumFragmentShaders(),
		pipelineManager_->GetNumPipelines(),
		drawStats.pushVertexSpaceUsed,
		drawStats.pushIndexSpaceUsed);
	textureCacheVulkan_->GetStats(w);
	FormatGPUStatsCommon(w);
}

std::vector<std::string> GPU_Vulkan4Xenon::DebugGetShaderIDs(DebugShaderType type) {
	switch (type) {
	case SHADER_TYPE_PIPELINE:
		return pipelineManager_->DebugGetObjectIDs(type);
	case SHADER_TYPE_SAMPLER:
		return textureCacheVulkan_->DebugGetSamplerIDs();
	default:
		return GPUCommonHW::DebugGetShaderIDs(type);
	}
}

std::string GPU_Vulkan4Xenon::DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) {
	switch (type) {
	case SHADER_TYPE_PIPELINE:
		return pipelineManager_->DebugGetObjectString(id, type, stringType);
	case SHADER_TYPE_SAMPLER:
		return textureCacheVulkan_->DebugGetSamplerString(id, stringType);
	default:
		return GPUCommonHW::DebugGetShaderString(id, type, stringType);
	}
}