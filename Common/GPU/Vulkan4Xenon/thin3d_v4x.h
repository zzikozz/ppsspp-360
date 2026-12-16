#pragma once

#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

#include "Common/GPU/thin3d.h"
#include "Common/GPU/Shader.h"

namespace Draw {
constexpr const char *V4X_GAME_PIPELINE_TAG = "v4x_game";

// The fixed-function state of a PSP game pipeline, using the Vulkan enum values
// that GPU/Vulkan/StateMappingVulkan.h's VulkanPipelineRasterStateKey holds.
// Going through Draw's thinner state descs and back would need two lossy mappings;
// game pipelines store the Vulkan values directly.
struct Vulkan4XenonPipelineState {
	// Blend (VkBlendFactor / VkBlendOp), color mask is VkColorComponentFlagBits.
	bool blendEnable = false;
	uint32_t srcColor = 0;
	uint32_t dstColor = 0;
	uint32_t srcAlpha = 0;
	uint32_t dstAlpha = 0;
	uint32_t blendOpColor = 0;
	uint32_t blendOpAlpha = 0;
	bool logicOpEnable = false;
	uint32_t logicOp = 0;
	uint32_t colorWriteMask = 0xF;

	// Depth/stencil (VkCompareOp / VkStencilOp).
	bool depthClampEnable = false;
	bool depthTestEnable = false;
	bool depthWriteEnable = false;
	uint32_t depthCompareOp = 0;
	bool stencilTestEnable = false;
	uint32_t stencilCompareOp = 0;
	uint32_t stencilPassOp = 0;
	uint32_t stencilFailOp = 0;
	uint32_t stencilDepthFailOp = 0;

	// Rasterizer (VkCullModeFlagBits).
	uint32_t cullMode = 0;
};

class Vulkan4XenonDrawContext : public DrawContext {
public:
	virtual ~Vulkan4XenonDrawContext() = default;
	// Binds a descriptor set laid out with GPU/Common/DrawBindings.h, with one dynamic
	// offset per bound UBO. Used by the PSP draw engine for game pipelines.
	virtual void BindGameDescriptorSet(uint64_t descriptorSet, const uint32_t *dynamicOffsets, uint32_t dynamicOffsetCount) = 0;
	// Second vertex stream for CPU-lit colors (binding 1), bound by the PSP draw engine
	// on hardware-transform draws with cpuLit set. Null clears it.
	virtual void BindLitBuffer(Buffer *buffer, int offset) { (void)buffer; (void)offset; }
	// Host-visible UBO storage for PSP game uniforms. The context owns the allocations.
	virtual void *CreateGameUBO(uint32_t size) = 0;
	virtual uint64_t GetGameUBOBuffer(void *ubo) = 0;
	virtual void WriteGameUBO(void *ubo, uint32_t offset, const void *data, size_t size) = 0;
	// Game pipelines carry the full PSP pipeline state in Vulkan enum values.
	virtual Pipeline *CreateGameGraphicsPipeline(const PipelineDesc &desc, const Vulkan4XenonPipelineState &state, const char *tag) = 0;
	// Native VkSampler behind a Draw::SamplerState, for the PSP texture cache's
	// filtered samplers. 0 if the state isn't a v4x sampler.
	virtual uint64_t GetSamplerVk(SamplerState *state) = 0;
};
Vulkan4XenonDrawContext *T3DCreateVulkan4XenonContext();
}  // namespace Draw

#endif
