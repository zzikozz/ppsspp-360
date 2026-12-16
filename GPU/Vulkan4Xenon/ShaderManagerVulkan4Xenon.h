// Copyright (c) 2016- PPSSPP Project.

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

// Vulkan4Xenon port of GPU/Vulkan/ShaderManagerVulkan.h.
//
// GLSL -> SPIR-V path (GLSLVariant::VULKAN + GLSLtoSPV) feeding the v4x
// Draw::DrawContext::CreateShaderModule. It does NOT use VulkanContext /
// VulkanRenderManager / PPSSPP_VK. The resulting Draw::ShaderModule is what the
// pipeline manager hands to DrawContext::CreateGraphicsPipeline.

#include <cstdio>
#include <cstdint>
#include <string>

#include "Common/GPU/thin3d.h"
#include "Common/Data/Collections/Hashmaps.h"

#include "GPU/Common/ShaderCommon.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/GPUStateUtils.h"  // ComputedPipelineState
#include "GPU/GPUState.h"              // gstate_c (BaseBufferSize)
#include "GPU/GPUCommon.h"            // GPU_USE_VIRTUAL_REALITY

// Raw Vulkan handle types (VkBuffer) without pulling in VulkanContext / VulkanUtil.
#include "GPU/Vulkan/StateMappingVulkan.h"

class VulkanPushPool;            // Pointer only, never dereferenced on v4x.
class DrawEngineVulkan4Xenon;

class V4XVertexShader {
public:
	V4XVertexShader() = default;
	V4XVertexShader(Draw::DrawContext *draw, VShaderID id, VertexShaderFlags flags, const char *code, bool useHWTransform);
	~V4XVertexShader();

	const std::string &source() const { return source_; }
	bool UseHWTransform() const { return useHWTransform_; }
	VertexShaderFlags Flags() const { return flags_; }
	std::string GetShaderString(DebugShaderStringType type) const;
	Draw::ShaderModule *GetModule() const { return module_; }
	const VShaderID &GetID() const { return id_; }

private:
	Draw::ShaderModule *module_ = nullptr;
	std::string source_;
	bool useHWTransform_ = false;
	VShaderID id_;
	VertexShaderFlags flags_{};
};

class V4XFragmentShader {
public:
	V4XFragmentShader() = default;
	V4XFragmentShader(Draw::DrawContext *draw, FShaderID id, FragmentShaderFlags flags, const char *code);
	~V4XFragmentShader();

	const std::string &source() const { return source_; }
	FragmentShaderFlags Flags() const { return flags_; }
	std::string GetShaderString(DebugShaderStringType type) const;
	Draw::ShaderModule *GetModule() const { return module_; }
	const FShaderID &GetID() const { return id_; }

private:
	Draw::ShaderModule *module_ = nullptr;
	std::string source_;
	FShaderID id_;
	FragmentShaderFlags flags_{};
};

struct V4XUniforms {
	UB_VS_FS_Base ub_base{};
	UB_VS_VR ub_vr{};  // Right after ub_base, pushed with it in VR.
	UB_VS_Lights ub_lights{};
};

class ShaderManagerVulkan4Xenon : public ShaderManagerCommon {
public:
	ShaderManagerVulkan4Xenon(Draw::DrawContext *draw);
	~ShaderManagerVulkan4Xenon();

	void GetShaderIDs(int prim, u32 vertexType, VShaderID *vshader, FShaderID *fshader, const ComputedPipelineState &pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags);
	void ClearShaders() override;

	int GetNumVertexShaders() const { return (int)vsCache_.size(); }
	int GetNumFragmentShaders() const { return (int)fsCache_.size(); }

	const V4XVertexShader *GetVertexShaderFromID(VShaderID VSID);
	const V4XFragmentShader *GetFragmentShaderFromID(FShaderID FSID);

	uint64_t UpdateUniforms(bool useBufferedRendering, bool pixelMapped);
	const UB_VS_FS_Base &GetBaseUniformsForDiag() const { return uniforms_->ub_base; }  // TEMP-DIAG
	FShaderID GetLastFSIDForDiag() const { return lastFSID_; }

	// v4x has no VulkanPushPool. These write into small host-visible ring buffers
	// owned here; the returned offset is passed as a dynamic UBO offset.
	uint32_t PushBaseBuffer(VulkanPushPool *dest, VkBuffer *buf);
	uint32_t PushLightBuffer(VulkanPushPool *dest, VkBuffer *buf);
	void ResetPushBuffers();

	static uint32_t BaseBufferSize() {
		return gstate_c.Use(GPU_USE_VIRTUAL_REALITY) ? (uint32_t)(sizeof(UB_VS_FS_Base) + sizeof(UB_VS_VR)) : (uint32_t)sizeof(UB_VS_FS_Base);
	}

	static bool LoadCacheFlags(FILE *f, DrawEngineVulkan4Xenon *drawEngine);
	bool LoadCache(FILE *f);
	void SaveCache(FILE *f, DrawEngineVulkan4Xenon *drawEngine);

	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;

	std::vector<std::string> DebugGetShaderIDs(DebugShaderType type) override;
	std::string DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) override;

private:
	void Clear();

	ShaderLanguageDesc compat_;

	typedef DenseHashMap<FShaderID, V4XFragmentShader *> FSCache;
	FSCache fsCache_;

	typedef DenseHashMap<VShaderID, V4XVertexShader *> VSCache;
	VSCache vsCache_;

	char *codeBuffer_ = nullptr;

	V4XUniforms *uniforms_ = nullptr;
	FShaderID lastFSID_;
	VShaderID lastVSID_;

	void *baseUBO_ = nullptr;
	void *lightUBO_ = nullptr;
	uint32_t baseOffset_ = 0;
	uint32_t lightOffset_ = 0;
};