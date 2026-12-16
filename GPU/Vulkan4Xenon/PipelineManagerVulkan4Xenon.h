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

// Vulkan4Xenon port of GPU/Vulkan/PipelineManagerVulkan.h.
//
// Produces Draw::Pipeline objects via Draw::DrawContext::CreateGraphicsPipeline.
// It does NOT use VulkanContext / VulkanRenderManager / VulkanPipeline /
// VKRGraphicsPipeline / VulkanQueueRunner / PPSSPP_VK. The returned Draw::Pipeline*
// is bound with DrawContext::BindPipeline.

#include <cstring>
#include <string>
#include <vector>

#include "Common/GPU/thin3d.h"
#include "Common/Data/Collections/Hashmaps.h"

#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/ShaderCommon.h"

// Vk types (VkPipelineLayout) + VulkanPipelineRasterStateKey, without VulkanContext.
#include "GPU/Vulkan/StateMappingVulkan.h"

class ShaderManagerVulkan4Xenon;
class DrawEngineVulkan4Xenon;

// Stored in the shader cache on disk. Changing it requires bumpping V4X_CACHE_VERSION
// in ShaderManagerVulkan4Xenon.cpp.
struct Vulkan4XenonPipelineKey {
	VulkanPipelineRasterStateKey raster;  // prim is included here
	VShaderID vid;
	FShaderID fid;
	uint32_t vtxFmtId;  // Decoded format ID (not the source format) when useHWTransform.
	bool useHWTransform;

	void ToString(std::string *str) const {
		str->resize(sizeof(*this));
		memcpy(&(*str)[0], this, sizeof(*this));
	}
	void FromString(const std::string &str) {
		memcpy(this, &str[0], sizeof(*this));
	}
	bool operator < (const Vulkan4XenonPipelineKey &other) const {
		return memcmp(this, &other, sizeof(*this)) < 0;
	}
	std::string GetDescription(DebugShaderStringType stringType) const;
};

class PipelineManagerVulkan4Xenon {
public:
	PipelineManagerVulkan4Xenon(Draw::DrawContext *draw);
	~PipelineManagerVulkan4Xenon();

	// variantMask / multiSampleLevel / cacheLoad are accepted for signature parity with
	// the desktop backend; the v4x DrawContext creates a single-sample pipeline and does
	// not expose a pipeline cache, so they are ignored here.
	Draw::Pipeline *GetOrCreatePipeline(ShaderManagerVulkan4Xenon *shaderManager, VkPipelineLayout layout, const VulkanPipelineRasterStateKey &rasterKey, const DecVtxFormat *decFmt,
		VShaderID vid, FShaderID fid, bool useHwTransform, u32 variantMask, int multiSampleLevel, bool cacheLoad);

	int GetNumPipelines() const { return (int)pipelines_.size(); }

	void Clear();

	void DeviceLost();
	void DeviceRestore(Draw::DrawContext *draw);

	void InvalidateMSAAPipelines() {}  // Single-sample only on v4x.

	std::string DebugGetObjectString(const std::string &id, DebugShaderType type, DebugShaderStringType stringType);
	std::vector<std::string> DebugGetObjectIDs(DebugShaderType type) const;

	void SavePipelineCache(FILE *file, bool saveRawPipelineCache, ShaderManagerVulkan4Xenon *shaderManager, Draw::DrawContext *drawContext);
	bool LoadPipelineCache(FILE *file, bool loadRawPipelineCache, ShaderManagerVulkan4Xenon *shaderManager, Draw::DrawContext *drawContext, VkPipelineLayout layout, int multiSampleLevel);

private:
	DenseHashMap<Vulkan4XenonPipelineKey, Draw::Pipeline *> pipelines_;
	// Input layouts handed to CreateGraphicsPipeline. The v4x pipeline keeps a raw
	// pointer to the layout, so we own them here and release on Clear/DeviceLost.
	std::vector<Draw::InputLayout *> ownedLayouts_;
	Draw::DrawContext *draw_ = nullptr;
};