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

// Vulkan4Xenon port of GPU/Vulkan/GPU_Vulkan.h.
//
// This backend is driven by the v4x Draw::DrawContext (Common/GPU/Vulkan4Xenon).
// It does NOT create or use a VulkanContext / VulkanRenderManager / PPSSPP_VK
// loader - the raw VkDevice / VkQueue are obtained from the DrawContext through
// GetNativeObject().

#include <string>
#include <vector>
#include <thread>

#include "Common/File/Path.h"

#include "GPU/GPUCommonHW.h"
#include "GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.h"
#include "GPU/Common/TextureShaderCommon.h"

class FramebufferManagerVulkan4Xenon;
class ShaderManagerVulkan4Xenon;
class LinkedShader;
class TextureCacheVulkan4Xenon;
class PipelineManagerVulkan4Xenon;
class StringWriter;

class GPU_Vulkan4Xenon : public GPUCommonHW {
public:
	GPU_Vulkan4Xenon(GraphicsContext *gfxCtx, Draw::DrawContext *draw);
	~GPU_Vulkan4Xenon();

	bool IsLoadingShaderCache() const override;

	// This gets called on startup and when we get back from settings.
	u32 CheckGPUFeatures() const override;

	// These are where we can reset command buffers etc.
	void BeginHostFrame(const DisplayLayoutConfig &config) override;
	void EndHostFrame() override;

	void GetStats(StringWriter &w) override;
	void DeviceLost() override;  // Only happens on Android. Drop all textures and shaders.
	void DeviceRestore(Draw::DrawContext *draw) override;

	// Using string because it's generic - makes no assumptions on the size of the shader IDs of this backend.
	std::vector<std::string> DebugGetShaderIDs(DebugShaderType shader) override;
	std::string DebugGetShaderString(std::string id, DebugShaderType shader, DebugShaderStringType stringType) override;

	TextureCacheVulkan4Xenon *GetTextureCache() { return textureCacheVulkan_; }
	const PipelineManagerVulkan4Xenon *GetPipelineManager() const { return pipelineManager_; }

protected:
	void FinishDeferred() override;
	void CheckRenderResized(const DisplayLayoutConfig &config) override;

private:
	void BuildReportingInfo() override;

	void InitDeviceObjects();
	void DestroyDeviceObjects();

	void LoadCache(const Path &filename);
	void SaveCache(const Path &filename);

	FramebufferManagerVulkan4Xenon *framebufferManagerVulkan_;
	TextureCacheVulkan4Xenon *textureCacheVulkan_;
	DrawEngineVulkan4Xenon drawEngine_;

	// Manages shaders and UBO data
	ShaderManagerVulkan4Xenon *shaderManagerVulkan_;

	// Manages state and pipeline objects
	PipelineManagerVulkan4Xenon *pipelineManager_;

	Path shaderCachePath_;
};