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

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
#include <xsdk/log.h>
}

#include "Common/MemoryUtil.h"
#include "Common/File/FileUtil.h"
#include "Common/Log.h"
#include "Common/StringUtils.h"
#include "Common/GPU/Shader.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/Vulkan4Xenon/thin3d_v4x.h"

#include "GPU/GPUState.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/VertexShaderGenerator.h"

#include "GPU/Vulkan4Xenon/ShaderManagerVulkan4Xenon.h"

#include "ext/glslang/SPIRV/GlslangToSpv.h"

// VulkanContext.cpp is not built on Xbox 360 (no desktop Vulkan loader), so the
// v4x backend provides GLSLtoSPV with the same signature and glslang path.
enum class GLSLVariant {
	VULKAN,
	GL140,
	GLES300,
};
class SPIRVCache;
bool GLSLtoSPV(const VkShaderStageFlagBits shader_type, const char *sourceCode, GLSLVariant variant, std::vector<uint32_t> &spirv, std::string *errorMessage, SPIRVCache *cache = nullptr);

static EShLanguage V4XFindLanguage(VkShaderStageFlagBits stage) {
	switch (stage) {
	case VK_SHADER_STAGE_VERTEX_BIT: return EShLangVertex;
	case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT: return EShLangTessControl;
	case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: return EShLangTessEvaluation;
	case VK_SHADER_STAGE_GEOMETRY_BIT: return EShLangGeometry;
	case VK_SHADER_STAGE_FRAGMENT_BIT: return EShLangFragment;
	case VK_SHADER_STAGE_COMPUTE_BIT: return EShLangCompute;
	default: return EShLangVertex;
	}
}

bool GLSLtoSPV(const VkShaderStageFlagBits shader_type, const char *sourceCode, GLSLVariant variant,
	std::vector<uint32_t> &spirv, std::string *errorMessage, SPIRVCache *cache) {
	(void)cache;  // The v4x backend recompiles shaders instead of caching SPIR-V.
	static bool glslangReady = (glslang::InitializeProcess(), true);
	(void)glslangReady;

	glslang::TProgram program;
	TBuiltInResource resources{};
	InitShaderResources(resources);

	int defaultVersion = 0;
	EShMessages messages = EShMsgDefault;
	EProfile profile = ECoreProfile;
	switch (variant) {
	case GLSLVariant::VULKAN:
		messages = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);
		defaultVersion = 450;
		profile = ECoreProfile;
		break;
	case GLSLVariant::GL140:
		defaultVersion = 140;
		profile = ECompatibilityProfile;
		break;
	case GLSLVariant::GLES300:
		defaultVersion = 300;
		profile = EEsProfile;
		break;
	default:
		return false;
	}

	EShLanguage stage = V4XFindLanguage(shader_type);
	glslang::TShader shader(stage);
	shader.setStrings(&sourceCode, 1);
	if (!shader.parse(&resources, defaultVersion, profile, false, true, messages)) {
		if (errorMessage) {
			*errorMessage = shader.getInfoLog();
			*errorMessage += shader.getInfoDebugLog();
		}
		return false;
	}

	program.addShader(&shader);
	if (!program.link(messages)) {
		if (errorMessage) {
			*errorMessage = shader.getInfoLog();
			*errorMessage += shader.getInfoDebugLog();
		}
		return false;
	}

	glslang::SpvOptions options{};
	options.disableOptimizer = false;
	options.optimizeSize = false;
	options.generateDebugInfo = false;
	glslang::GlslangToSpv(*program.getIntermediate(stage), spirv, &options);
	return true;
}

static constexpr size_t CODE_BUFFER_SIZE = 32768;
static constexpr uint32_t V4X_UBO_PUSH_SIZE = 256 * 1024;
static constexpr uint32_t V4X_UBO_ALIGN = 256;

static uint32_t AlignUBO(uint32_t n) {
	return (n + V4X_UBO_ALIGN - 1) & ~(V4X_UBO_ALIGN - 1);
}

// The v4x DrawContext compiles GLSL to SPIR-V in CreateShaderModule, like the
// desktop Vulkan backend. Passing SPIR-V here would compile the binary a second time.
static Draw::ShaderModule *CompileV4XModule(Draw::DrawContext *draw, ShaderStage drawStage, const char *code, const char *tag) {
	return draw->CreateShaderModule(drawStage, ShaderLanguage::GLSL_VULKAN, (const uint8_t *)code, strlen(code), tag);
}

V4XVertexShader::V4XVertexShader(Draw::DrawContext *draw, VShaderID id, VertexShaderFlags flags, const char *code, bool useHWTransform)
	: source_(code), useHWTransform_(useHWTransform), id_(id), flags_(flags) {
	std::string tag = id_.Description();
	module_ = CompileV4XModule(draw, ShaderStage::Vertex, source_.c_str(), tag.c_str());
}

V4XVertexShader::~V4XVertexShader() {
	if (module_)
		module_->Release();
}

std::string V4XVertexShader::GetShaderString(DebugShaderStringType type) const {
	switch (type) {
	case SHADER_STRING_SOURCE_CODE:
		return source_;
	case SHADER_STRING_SHORT_DESC:
		return id_.Description();
	default:
		return "N/A";
	}
}

V4XFragmentShader::V4XFragmentShader(Draw::DrawContext *draw, FShaderID id, FragmentShaderFlags flags, const char *code)
	: source_(code), id_(id), flags_(flags) {
	std::string tag = id_.Description();
	module_ = CompileV4XModule(draw, ShaderStage::Fragment, source_.c_str(), tag.c_str());
}

V4XFragmentShader::~V4XFragmentShader() {
	if (module_)
		module_->Release();
}

std::string V4XFragmentShader::GetShaderString(DebugShaderStringType type) const {
	switch (type) {
	case SHADER_STRING_SOURCE_CODE:
		return source_;
	case SHADER_STRING_SHORT_DESC:
		return id_.Description();
	default:
		return "N/A";
	}
}

ShaderManagerVulkan4Xenon::ShaderManagerVulkan4Xenon(Draw::DrawContext *draw)
	: ShaderManagerCommon(draw), compat_(GLSL_VULKAN), fsCache_(16), vsCache_(16) {
	// Keep generated shaders inside the subset xost can translate.
	compat_.bitwiseOps = false;
	compat_.texelFetch = nullptr;  // xost has no OpImageFetch; sample the framebuffer texture with textureLod instead.
	codeBuffer_ = new char[CODE_BUFFER_SIZE];
	// No VulkanContext to query minUniformBufferOffsetAlignment; 256 is the Vulkan
	// spec minimum and is what the v4x bring-up uses.
	uniforms_ = (V4XUniforms *)AllocateAlignedMemory(sizeof(V4XUniforms), 16);
	_assert_(uniforms_);

	static_assert(sizeof(uniforms_->ub_base) <= 512, "ub_base grew too big");
	static_assert(offsetof(V4XUniforms, ub_vr) == sizeof(UB_VS_FS_Base), "ub_vr must follow ub_base");
	static_assert(sizeof(uniforms_->ub_lights) <= 512, "ub_lights grew too big");

	auto *v4xDraw = static_cast<Draw::Vulkan4XenonDrawContext *>(draw);
	baseUBO_ = v4xDraw->CreateGameUBO(V4X_UBO_PUSH_SIZE);
	lightUBO_ = v4xDraw->CreateGameUBO(V4X_UBO_PUSH_SIZE);
}

ShaderManagerVulkan4Xenon::~ShaderManagerVulkan4Xenon() {
	FreeAlignedMemory(uniforms_);
	Clear();
	delete[] codeBuffer_;
}

void ShaderManagerVulkan4Xenon::Clear() {
	fsCache_.Iterate([&](const FShaderID &key, V4XFragmentShader *shader) {
		delete shader;
	});
	vsCache_.Iterate([&](const VShaderID &key, V4XVertexShader *shader) {
		delete shader;
	});
	fsCache_.Clear();
	vsCache_.Clear();
	lastFSID_.set_invalid();
	lastVSID_.set_invalid();
	gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void ShaderManagerVulkan4Xenon::ClearShaders() {
	Clear();
	lastFSID_.set_invalid();
	lastVSID_.set_invalid();
	gstate_c.Dirty(DIRTY_ALL_UNIFORMS | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void ShaderManagerVulkan4Xenon::DeviceLost() {
	Clear();
	draw_ = nullptr;
}

void ShaderManagerVulkan4Xenon::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
}

uint64_t ShaderManagerVulkan4Xenon::UpdateUniforms(bool useBufferedRendering, bool pixelMapped) {
	DirtyDepalForDraw(pixelMapped);
	uint64_t dirty = gstate_c.GetDirtyUniforms();
	if (dirty != 0) {
		if (dirty & DIRTY_BASE_UNIFORMS)
			BaseUpdateUniforms(&uniforms_->ub_base, dirty, useBufferedRendering, pixelMapped);
		if (dirty & DIRTY_LIGHT_UNIFORMS)
			LightUpdateUniforms(&uniforms_->ub_lights, dirty);
	}
	if (gstate_c.Use(GPU_USE_VIRTUAL_REALITY)) {
		VRUpdateUniforms(&uniforms_->ub_base, &uniforms_->ub_vr, dirty);
		dirty |= DIRTY_VIEWMATRIX;
	}
	gstate_c.CleanUniforms();
	return dirty;
}

uint32_t ShaderManagerVulkan4Xenon::PushBaseBuffer(VulkanPushPool *dest, VkBuffer *buf) {
	(void)dest;
	const uint32_t size = BaseBufferSize();
	uint32_t offset = baseOffset_;
	if (offset + size > V4X_UBO_PUSH_SIZE)
		offset = 0;
	baseOffset_ = offset + AlignUBO(size);
	auto *v4xDraw = static_cast<Draw::Vulkan4XenonDrawContext *>(draw_);
	v4xDraw->WriteGameUBO(baseUBO_, offset, &uniforms_->ub_base, size);
	if (buf)
		*buf = (VkBuffer)v4xDraw->GetGameUBOBuffer(baseUBO_);
	return offset;
}

uint32_t ShaderManagerVulkan4Xenon::PushLightBuffer(VulkanPushPool *dest, VkBuffer *buf) {
	(void)dest;
	const uint32_t size = (uint32_t)sizeof(uniforms_->ub_lights);
	uint32_t offset = lightOffset_;
	if (offset + size > V4X_UBO_PUSH_SIZE)
		offset = 0;
	lightOffset_ = offset + AlignUBO(size);
	auto *v4xDraw = static_cast<Draw::Vulkan4XenonDrawContext *>(draw_);
	v4xDraw->WriteGameUBO(lightUBO_, offset, &uniforms_->ub_lights, size);
	if (buf)
		*buf = (VkBuffer)v4xDraw->GetGameUBOBuffer(lightUBO_);
	return offset;
}

void ShaderManagerVulkan4Xenon::ResetPushBuffers() {
	baseOffset_ = 0;
	lightOffset_ = 0;
}

const V4XVertexShader *ShaderManagerVulkan4Xenon::GetVertexShaderFromID(VShaderID VSID) {
	V4XVertexShader *vs = vsCache_.GetOrNull(VSID);
	if (vs)
		return vs;

	std::string genErrorString;
	uint64_t uniformMask = 0;
	uint32_t attributeMask = 0;
	VertexShaderFlags flags{};
	bool success = GenerateVertexShader(VSID, codeBuffer_, compat_, draw_->GetBugs(), &attributeMask, &uniformMask, &flags, &genErrorString);
	_assert_msg_(success, "VS gen error: %s", genErrorString.c_str());
	_assert_msg_(strlen(codeBuffer_) < CODE_BUFFER_SIZE, "VS length error: %d", (int)strlen(codeBuffer_));

	const bool useHWTransform = VSID.Bit(VS_BIT_USE_HW_TRANSFORM);
	vs = new V4XVertexShader(draw_, VSID, flags, codeBuffer_, useHWTransform);
	vsCache_.Insert(VSID, vs);
	return vs;
}

const V4XFragmentShader *ShaderManagerVulkan4Xenon::GetFragmentShaderFromID(FShaderID FSID) {
	V4XFragmentShader *fs = fsCache_.GetOrNull(FSID);
	if (fs)
		return fs;

	std::string genErrorString;
	uint64_t uniformMask = 0;
	FragmentShaderFlags flags{};
	bool success = GenerateFragmentShader(FSID, codeBuffer_, compat_, draw_->GetBugs(), &uniformMask, &flags, &genErrorString);
	_assert_msg_(success, "FS gen error: %s", genErrorString.c_str());
	_assert_msg_(strlen(codeBuffer_) < CODE_BUFFER_SIZE, "FS length error: %d", (int)strlen(codeBuffer_));

	fs = new V4XFragmentShader(draw_, FSID, flags, codeBuffer_);
	fsCache_.Insert(FSID, fs);
	return fs;
}

void ShaderManagerVulkan4Xenon::GetShaderIDs(int prim, u32 vertexType, VShaderID *vshader, FShaderID *fshader, const ComputedPipelineState &pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags) {
	bool recomputedVS = false;
	VShaderID VSID;
	if (gstate_c.IsDirty(DIRTY_VERTEXSHADER_STATE)) {
		gstate_c.Clean(DIRTY_VERTEXSHADER_STATE);
		ComputeVertexShaderID(&VSID, vertexType, useHWTransform, clipInfoFlags);
		lastVSID_ = VSID;
		*vshader = VSID;
		recomputedVS = true;
	} else {
		VSID = lastVSID_;
		*vshader = lastVSID_;
	}

	FShaderID FSID;
	bool recomputedFS = false;
	if (gstate_c.IsDirty(DIRTY_FRAGMENTSHADER_STATE)) {
		gstate_c.Clean(DIRTY_FRAGMENTSHADER_STATE);
		ComputeFragmentShaderID(&FSID, pipelineState, draw_->GetBugs(), clipInfoFlags);
		lastFSID_ = FSID;
		*fshader = FSID;
		recomputedFS = true;
	} else {
		FSID = lastFSID_;
		*fshader = lastFSID_;
	}

	(void)prim;
	(void)recomputedVS;
	(void)recomputedFS;
}

std::vector<std::string> ShaderManagerVulkan4Xenon::DebugGetShaderIDs(DebugShaderType type) {
	std::vector<uint64_t> ids;
	switch (type) {
	case SHADER_TYPE_VERTEX:
		vsCache_.Iterate([&](const VShaderID &id, V4XVertexShader *shader) {
			ids.push_back(id.ToUint64());
		});
		break;
	case SHADER_TYPE_FRAGMENT:
		fsCache_.Iterate([&](const FShaderID &id, V4XFragmentShader *shader) {
			ids.push_back(id.ToUint64());
		});
		break;
	default:
		break;
	}
	return ToSortedDebugShaderIdVec(ids);
}

std::string ShaderManagerVulkan4Xenon::DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) {
	ShaderID shaderId;
	shaderId.FromString(id);
	switch (type) {
	case SHADER_TYPE_VERTEX: {
		V4XVertexShader *vs;
		if (vsCache_.Get(VShaderID(shaderId), &vs)) {
			return vs ? vs->GetShaderString(stringType) : "null (bad)";
		}
		return "";
	}
	case SHADER_TYPE_FRAGMENT: {
		V4XFragmentShader *fs;
		if (fsCache_.Get(FShaderID(shaderId), &fs)) {
			return fs ? fs->GetShaderString(stringType) : "null (bad)";
		}
		return "";
	}
	default:
		return "N/A";
	}
}

// Shader cache. Unlike the desktop Vulkan backend this does not store a SPIR-V blob
// (that is a VulkanContext concept); it stores the shader IDs and recompiles from GLSL.
#define V4X_CACHE_HEADER_MAGIC 0xff51f421
#define V4X_CACHE_VERSION 1

struct V4XCacheHeader {
	uint32_t magic;
	uint32_t version;
	uint32_t useFlags;
	int numVertexShaders;
	int numFragmentShaders;
};

bool ShaderManagerVulkan4Xenon::LoadCacheFlags(FILE *f, DrawEngineVulkan4Xenon *drawEngine) {
	(void)drawEngine;
	V4XCacheHeader header{};
	int64_t pos = File::Ftell(f);
	bool success = fread(&header, sizeof(header), 1, f) == 1;
	success = success && File::Fseek(f, pos, SEEK_SET) == 0;
	if (!success || header.magic != V4X_CACHE_HEADER_MAGIC) {
		WARN_LOG(Log::G3D, "V4X shader cache magic mismatch");
		return false;
	}
	if (header.version != V4X_CACHE_VERSION) {
		WARN_LOG(Log::G3D, "V4X shader cache version mismatch, %d, expected %d", header.version, V4X_CACHE_VERSION);
		return false;
	}
	return true;
}

bool ShaderManagerVulkan4Xenon::LoadCache(FILE *f) {
	V4XCacheHeader header{};
	bool success = fread(&header, sizeof(header), 1, f) == 1;
	if (!success) {
		return false;
	}
	if (header.useFlags != gstate_c.GetUseFlags()) {
		WARN_LOG(Log::G3D, "V4X shader cache useFlags mismatch, %08x, expected %08x", header.useFlags, gstate_c.GetUseFlags());
	}

	int failCount = 0;
	for (int i = 0; i < header.numVertexShaders; i++) {
		VShaderID id;
		if (fread(&id, sizeof(id), 1, f) != 1) {
			ERROR_LOG(Log::G3D, "V4X shader cache truncated (in VertexShaders)");
			return false;
		}
		bool useHWTransform = id.Bit(VS_BIT_USE_HW_TRANSFORM);
		std::string genErrorString;
		uint32_t attributeMask = 0;
		uint64_t uniformMask = 0;
		VertexShaderFlags flags;
		if (!GenerateVertexShader(id, codeBuffer_, compat_, draw_->GetBugs(), &attributeMask, &uniformMask, &flags, &genErrorString)) {
			failCount++;
			continue;
		}
		if (!vsCache_.ContainsKey(id)) {
			vsCache_.Insert(id, new V4XVertexShader(draw_, id, flags, codeBuffer_, useHWTransform));
		}
	}
	for (int i = 0; i < header.numFragmentShaders; i++) {
		FShaderID id;
		if (fread(&id, sizeof(id), 1, f) != 1) {
			ERROR_LOG(Log::G3D, "V4X shader cache truncated (in FragmentShaders)");
			return false;
		}
		std::string genErrorString;
		uint64_t uniformMask = 0;
		FragmentShaderFlags flags;
		if (!GenerateFragmentShader(id, codeBuffer_, compat_, draw_->GetBugs(), &uniformMask, &flags, &genErrorString)) {
			failCount++;
			continue;
		}
		if (!fsCache_.ContainsKey(id)) {
			fsCache_.Insert(id, new V4XFragmentShader(draw_, id, flags, codeBuffer_));
		}
	}
	NOTICE_LOG(Log::G3D, "V4X ShaderCache: Loaded %d vertex and %d fragment shaders (failed %d)", header.numVertexShaders, header.numFragmentShaders, failCount);
	return true;
}

void ShaderManagerVulkan4Xenon::SaveCache(FILE *f, DrawEngineVulkan4Xenon *drawEngine) {
	(void)drawEngine;
	V4XCacheHeader header{};
	header.magic = V4X_CACHE_HEADER_MAGIC;
	header.version = V4X_CACHE_VERSION;
	header.useFlags = gstate_c.GetUseFlags();
	header.numVertexShaders = (int)vsCache_.size();
	header.numFragmentShaders = (int)fsCache_.size();
	bool writeFailed = fwrite(&header, sizeof(header), 1, f) != 1;
	vsCache_.Iterate([&](const VShaderID &id, V4XVertexShader *vs) {
		writeFailed = writeFailed || fwrite(&id, sizeof(id), 1, f) != 1;
	});
	fsCache_.Iterate([&](const FShaderID &id, V4XFragmentShader *fs) {
		writeFailed = writeFailed || fwrite(&id, sizeof(id), 1, f) != 1;
	});
	if (writeFailed) {
		ERROR_LOG(Log::G3D, "Failed to write V4X shader cache, disk full?");
	} else {
		NOTICE_LOG(Log::G3D, "Saved %d vertex and %d fragment shaders", header.numVertexShaders, header.numFragmentShaders);
	}
}