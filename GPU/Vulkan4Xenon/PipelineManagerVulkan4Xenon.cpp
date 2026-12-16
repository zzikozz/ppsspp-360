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

#include "ppsspp_config.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

extern "C" {
#include <xsdk/log.h>
}

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "Common/StringUtils.h"
#include "Common/Data/Text/StringWriter.h"
#include "Common/File/FileUtil.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/DataFormat.h"
#include "Common/GPU/Vulkan4Xenon/thin3d_v4x.h"

#include "GPU/GPUDefinitions.h"
#include "GPU/GPU.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/ShaderId.h"

#include "GPU/Vulkan4Xenon/PipelineManagerVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/ShaderManagerVulkan4Xenon.h"

static Draw::Primitive V4XPrimitiveFromVk(VkPrimitiveTopology topology) {
	switch (topology) {
	case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return Draw::Primitive::POINT_LIST;
	case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: return Draw::Primitive::LINE_LIST;
	case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: return Draw::Primitive::LINE_STRIP;
	case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: return Draw::Primitive::TRIANGLE_STRIP;
	case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN: return Draw::Primitive::TRIANGLE_FAN;
	case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
	default:
		return Draw::Primitive::TRIANGLE_LIST;
	}
}

// Map a DEC_* vertex component format to the closest Draw::DataFormat. The v4x
// DrawContext only understands a small set (see ToVkDataFormat in thin3d_v4x.cpp);
// anything it doesn't map falls back to R32G32B32A32_SFLOAT there.
static Draw::DataFormat V4XDataFormatForDec(int fmt) {
	switch (fmt) {
	case DEC_FLOAT_1: return Draw::DataFormat::R32_FLOAT;
	case DEC_FLOAT_2: return Draw::DataFormat::R32G32_FLOAT;
	case DEC_FLOAT_3: return Draw::DataFormat::R32G32B32_FLOAT;
	case DEC_FLOAT_4: return Draw::DataFormat::R32G32B32A32_FLOAT;
	case DEC_S8_3:    return Draw::DataFormat::R8G8B8A8_SNORM;
	case DEC_S16_3:   return Draw::DataFormat::R16G16B16A16_FLOAT;
	case DEC_U8_1:
	case DEC_U8_2:
	case DEC_U8_3:
	case DEC_U8_4:    return Draw::DataFormat::R8G8B8A8_UNORM;
	case DEC_U16_1:
	case DEC_U16_2:   return Draw::DataFormat::R16G16_FLOAT;
	case DEC_U16_3:
	case DEC_U16_4:   return Draw::DataFormat::R16G16B16A16_FLOAT;
	default:          return Draw::DataFormat::R8G8B8A8_UNORM;
	}
}

static void V4XAttribSetup(std::vector<Draw::AttributeDesc> *attrs, int fmt, int offset, int location, int binding = 0) {
	Draw::AttributeDesc a{};
	a.location = location;
	a.format = V4XDataFormatForDec(fmt);
	a.offset = offset;
	a.binding = binding;
	attrs->push_back(a);
}

static int V4XSetupVertexAttribs(std::vector<Draw::AttributeDesc> *attrs, const DecVtxFormat &decFmt) {
	int count = 0;
	if (decFmt.cpuLit) {
		// From the second stream, like desktop Vulkan (PipelineManagerVulkan.cpp).
		V4XAttribSetup(attrs, DEC_U8_4, decFmt.cpuLitOff, (int)PspAttributeLocation::CPU_LIT0, 1);
		V4XAttribSetup(attrs, DEC_U8_4, decFmt.cpuLitOff + 4, (int)PspAttributeLocation::CPU_LIT1, 1);
		count += 2;
	}
	if (decFmt.uvfmt != 0) {
		V4XAttribSetup(attrs, decFmt.uvfmt, decFmt.uvoff, (int)PspAttributeLocation::TEXCOORD);
		count++;
	}
	if (decFmt.c0fmt != 0) {
		V4XAttribSetup(attrs, decFmt.c0fmt, decFmt.c0off, (int)PspAttributeLocation::COLOR0);
		count++;
	}
	if (decFmt.c1fmt != 0) {
		V4XAttribSetup(attrs, decFmt.c1fmt, decFmt.c1off, (int)PspAttributeLocation::COLOR1);
		count++;
	}
	if (decFmt.nrmfmt != 0) {
		V4XAttribSetup(attrs, decFmt.nrmfmt, decFmt.nrmoff, (int)PspAttributeLocation::NORMAL);
		count++;
	}
	// Position is always there.
	V4XAttribSetup(attrs, DecVtxFormat::PosFmt(), decFmt.posoff, (int)PspAttributeLocation::POSITION);
	count++;
	return count;
}

static int V4XSetupVertexAttribsPretransformed(std::vector<Draw::AttributeDesc> *attrs, bool needsUV, bool needsColor1, bool needsFog) {
	int count = 0;
	V4XAttribSetup(attrs, DEC_FLOAT_4, offsetof(TransformedVertex, pos), (int)PspAttributeLocation::POSITION);
	count++;
	if (needsUV) {
		V4XAttribSetup(attrs, DEC_FLOAT_3, offsetof(TransformedVertex, uv), (int)PspAttributeLocation::TEXCOORD);
		count++;
	}
	V4XAttribSetup(attrs, DEC_U8_4, offsetof(TransformedVertex, color0_32), (int)PspAttributeLocation::COLOR0);
	count++;
	if (needsColor1) {
		V4XAttribSetup(attrs, DEC_U8_4, offsetof(TransformedVertex, color1_32), (int)PspAttributeLocation::COLOR1);
		count++;
	}
	if (needsFog) {
		V4XAttribSetup(attrs, DEC_FLOAT_1, offsetof(TransformedVertex, fog), (int)PspAttributeLocation::NORMAL);
		count++;
	}
	return count;
}

PipelineManagerVulkan4Xenon::PipelineManagerVulkan4Xenon(Draw::DrawContext *draw) : pipelines_(16), draw_(draw) {}

PipelineManagerVulkan4Xenon::~PipelineManagerVulkan4Xenon() {
	Clear();
}

void PipelineManagerVulkan4Xenon::Clear() {
	pipelines_.Iterate([&](const Vulkan4XenonPipelineKey &key, Draw::Pipeline *value) {
		if (value)
			value->Release();
	});
	pipelines_.Clear();
	for (Draw::InputLayout *layout : ownedLayouts_) {
		if (layout)
			layout->Release();
	}
	ownedLayouts_.clear();
}

void PipelineManagerVulkan4Xenon::DeviceLost() {
	Clear();
	draw_ = nullptr;
}

void PipelineManagerVulkan4Xenon::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
}

Draw::Pipeline *PipelineManagerVulkan4Xenon::GetOrCreatePipeline(ShaderManagerVulkan4Xenon *shaderManager, VkPipelineLayout layout, const VulkanPipelineRasterStateKey &rasterKey, const DecVtxFormat *decFmt,
	VShaderID vid, FShaderID fid, bool useHwTransform, u32 variantMask, int multiSampleLevel, bool cacheLoad) {
	(void)layout;          // The v4x DrawContext builds its own pipeline layout.
	(void)variantMask;     // Single-sample, no variants on v4x.
	(void)multiSampleLevel;
	(void)cacheLoad;       // No raw pipeline cache on v4x.

	if (!draw_) {
		xsdk_log_write("V4X: PipelineManager: no DrawContext");
		return nullptr;
	}

	Vulkan4XenonPipelineKey key{};
	memset(&key, 0, sizeof(key));
	key.raster = rasterKey;
	key.useHWTransform = useHwTransform;
	key.vid = vid;
	key.fid = fid;
	key.vtxFmtId = useHwTransform && decFmt ? decFmt->id : 0;

	Draw::Pipeline *pipeline = nullptr;
	if (pipelines_.Get(key, &pipeline)) {
		return pipeline;
	}

	const V4XFragmentShader *fs = shaderManager ? shaderManager->GetFragmentShaderFromID(fid) : nullptr;
	const V4XVertexShader *vs = shaderManager ? shaderManager->GetVertexShaderFromID(vid) : nullptr;
	if (!fs || !fs->GetModule()) {
		xsdk_log_write("V4X: PipelineManager: fragment shader missing (fid=%016llx)", (unsigned long long)fid.ToUint64());
		return nullptr;
	}
	if (!vs || !vs->GetModule()) {
		xsdk_log_write("V4X: PipelineManager: vertex shader missing (vid=%016llx)", (unsigned long long)vid.ToUint64());
		return nullptr;
	}

	// Build the vertex input layout.
	std::vector<Draw::AttributeDesc> attrs;
	int vertexStride = 0;
	if (useHwTransform && decFmt) {
		V4XSetupVertexAttribs(&attrs, *decFmt);
		vertexStride = decFmt->stride;
	} else {
		bool needsColor1 = vs->GetID().Bit(VS_BIT_LMODE);
		V4XSetupVertexAttribsPretransformed(&attrs, /*needsUV*/ true, needsColor1, /*needsFog*/ true);
		vertexStride = (int)sizeof(TransformedVertex);
	}

	Draw::InputLayoutDesc layoutDesc{};
	layoutDesc.stride = vertexStride;
	layoutDesc.attributes = attrs;
	Draw::InputLayout *inputLayout = draw_->CreateInputLayout(layoutDesc);
	if (!inputLayout) {
		xsdk_log_write("V4X: PipelineManager: CreateInputLayout failed");
		return nullptr;
	}
	ownedLayouts_.push_back(inputLayout);

	Draw::PipelineDesc desc{};
	desc.prim = V4XPrimitiveFromVk((VkPrimitiveTopology)rasterKey.topology);
	desc.shaders.push_back(vs->GetModule());
	desc.shaders.push_back(fs->GetModule());
	desc.inputLayout = inputLayout;

	xsdk_log_write("V4X: pipekey blend=%d srcC=%u dstC=%u srcA=%u dstA=%u opC=%u opA=%u wmask=%x cull=%x depth=%d/%d/%u stencil=%d logic=%d",
		(int)rasterKey.blendEnable, rasterKey.srcColor, rasterKey.destColor, rasterKey.srcAlpha, rasterKey.destAlpha,
		rasterKey.blendOpColor, rasterKey.blendOpAlpha, rasterKey.colorWriteMask, rasterKey.cullMode,
		(int)rasterKey.depthTestEnable, (int)rasterKey.depthWriteEnable, rasterKey.depthCompareOp,
		(int)rasterKey.stencilTestEnable, (int)rasterKey.logicOpEnable);

	// The full fixed-function state, straight from the state mapping key. These are
	// Vulkan enum values, which is what the v4x DrawContext expects for game pipelines.
	Draw::Vulkan4XenonPipelineState state{};
	state.blendEnable = rasterKey.blendEnable;
	state.srcColor = rasterKey.srcColor;
	state.dstColor = rasterKey.destColor;
	state.srcAlpha = rasterKey.srcAlpha;
	state.dstAlpha = rasterKey.destAlpha;
	state.blendOpColor = rasterKey.blendOpColor;
	state.blendOpAlpha = rasterKey.blendOpAlpha;
	state.logicOpEnable = rasterKey.logicOpEnable;
	state.logicOp = rasterKey.logicOp;
	state.colorWriteMask = rasterKey.colorWriteMask;
	state.depthClampEnable = rasterKey.depthClampEnable;
	state.depthTestEnable = rasterKey.depthTestEnable;
	state.depthWriteEnable = rasterKey.depthWriteEnable;
	state.depthCompareOp = rasterKey.depthCompareOp;
	state.stencilTestEnable = rasterKey.stencilTestEnable;
	state.stencilCompareOp = rasterKey.stencilCompareOp;
	state.stencilPassOp = rasterKey.stencilPassOp;
	state.stencilFailOp = rasterKey.stencilFailOp;
	state.stencilDepthFailOp = rasterKey.stencilDepthFailOp;
	state.cullMode = rasterKey.cullMode;

	pipeline = static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->CreateGameGraphicsPipeline(desc, state, Draw::V4X_GAME_PIPELINE_TAG);
	if (!pipeline) {
		xsdk_log_write("V4X: PipelineManager: CreateGraphicsPipeline failed");
		// Keep the null entry out of the cache; the layout is still owned above.
		return nullptr;
	}

	pipelines_.Insert(key, pipeline);
	gpuStats.totals.numPipelinesCreated++;
	return pipeline;
}

std::vector<std::string> PipelineManagerVulkan4Xenon::DebugGetObjectIDs(DebugShaderType type) const {
	std::vector<std::string> ids;
	if (type != SHADER_TYPE_PIPELINE)
		return ids;
	ids.reserve(pipelines_.size());
	pipelines_.Iterate([&](const Vulkan4XenonPipelineKey &key, Draw::Pipeline *value) {
		std::string id;
		key.ToString(&id);
		ids.push_back(id);
	});
	return ids;
}

static constexpr const char *v4x_topologies[8] = {
	"POINTS",
	"LINES",
	"LINESTRIP",
	"TRIS",
	"TRISTRIP",
	"TRIFAN",
};

std::string Vulkan4XenonPipelineKey::GetDescription(DebugShaderStringType stringType) const {
	(void)stringType;
	char temp[256];
	StringWriter str(temp);
	str.W(v4x_topologies[raster.topology & 7]).C(" ");
	if (useHWTransform)
		str.C("HWX ");
	if (vtxFmtId)
		str.F("Vfmt(%08x) ", vtxFmtId);
	else
		str.C("SWX ");
	return str.as_string();
}

std::string PipelineManagerVulkan4Xenon::DebugGetObjectString(const std::string &id, DebugShaderType type, DebugShaderStringType stringType) {
	if (type != SHADER_TYPE_PIPELINE)
		return "N/A";
	Vulkan4XenonPipelineKey key;
	key.FromString(id);
	Draw::Pipeline *pipeline;
	if (!pipelines_.Get(key, &pipeline)) {
		return "N/A (missing)";
	}
	std::string keyDescription = key.GetDescription(stringType);
	return StringFromFormat("%s. %s", keyDescription.c_str(), pipeline ? "bound" : "null");
}

// Pipeline ID cache. No raw VkPipelineCache (that is a VulkanContext concept); we
// only store the keys and recreate the Draw::Pipelines from the shader manager.
void PipelineManagerVulkan4Xenon::SavePipelineCache(FILE *file, bool saveRawPipelineCache, ShaderManagerVulkan4Xenon *shaderManager, Draw::DrawContext *drawContext) {
	(void)saveRawPipelineCache;
	(void)shaderManager;
	(void)drawContext;

	std::set<Vulkan4XenonPipelineKey> keys;
	pipelines_.Iterate([&keys](const Vulkan4XenonPipelineKey &pkey, Draw::Pipeline *value) {
		keys.insert(pkey);
	});

	uint32_t size = (uint32_t)keys.size();
	fwrite(&size, sizeof(size), 1, file);
	for (const Vulkan4XenonPipelineKey &key : keys) {
		fwrite(&key, sizeof(key), 1, file);
	}
	NOTICE_LOG(Log::G3D, "Saved V4X pipeline ID cache (%d unique pipelines/%d).", (int)keys.size(), (int)pipelines_.size());
}

bool PipelineManagerVulkan4Xenon::LoadPipelineCache(FILE *file, bool loadRawPipelineCache, ShaderManagerVulkan4Xenon *shaderManager, Draw::DrawContext *drawContext, VkPipelineLayout layout, int multiSampleLevel) {
	(void)loadRawPipelineCache;
	draw_ = drawContext;

	uint32_t size = 0;
	bool failed = fread(&size, sizeof(size), 1, file) != 1;
	NOTICE_LOG(Log::G3D, "Creating %d V4X pipelines from cache (%dx MSAA)...", size, (1 << multiSampleLevel));
	int failCount = 0;
	for (uint32_t i = 0; i < size && !failed; i++) {
		Vulkan4XenonPipelineKey key;
		failed = fread(&key, sizeof(key), 1, file) != 1;
		if (failed) {
			ERROR_LOG(Log::G3D, "Truncated V4X pipeline cache file, stopping.");
			break;
		}
		DecVtxFormat fmt;
		fmt.InitializeFromID(key.vtxFmtId);
		Draw::Pipeline *pipeline = GetOrCreatePipeline(shaderManager, layout, key.raster, key.useHWTransform ? &fmt : nullptr, key.vid, key.fid, key.useHWTransform, 0, multiSampleLevel, true);
		if (!pipeline) {
			failCount++;
		}
	}
	if (failCount) {
		xsdk_log_write("V4X: PipelineManager: %d pipelines failed to load from cache", failCount);
	}
	return true;
}