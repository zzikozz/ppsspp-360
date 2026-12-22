#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

#include "Common/GPU/Vulkan4Xenon/thin3d_v4x.h"

#include <vulkan/vulkan.h>
extern "C" {
#include <vulkan4xenon.h>
#include <xsdk/log.h>
#include <xsdk/present.h>
#include <xsdk/texture.h>

}

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "Common/GPU/thin3d.h"
#include "Common/GPU/Vulkan4Xenon/V4XProfile.h"
#include "Common/TimeUtil.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "GPU/Common/DrawBindings.h"

// Implemented in GPU/Vulkan4Xenon/ShaderManagerVulkan4Xenon.cpp. Keep this declaration
// ODR-identical to the one in VulkanContext.h without pulling in the desktop Vulkan loader.
enum class GLSLVariant {
	VULKAN,
	GL140,
	GLES300,
};
class SPIRVCache;
bool GLSLtoSPV(VkShaderStageFlagBits stage, const char *sourceCode, GLSLVariant variant, std::vector<uint32_t> &spirv, std::string *errorMessage, SPIRVCache *cache);

namespace Draw {

// Set by the draw engine when the first depth-tested 3D scene draw happens, so
// the marker dumps capture the level whenever it actually starts, not a fixed
// frame range. -1 idle, >0 frames left to dump.
int g_v4xLevelDumpCountdown = -1;

static VkFormat ToVkDataFormat(DataFormat fmt) {
	switch (fmt) {
	case DataFormat::R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
	case DataFormat::R8G8B8A8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
	case DataFormat::B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
	case DataFormat::R16G16B16A16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
	case DataFormat::R16G16_UNORM: return VK_FORMAT_R16G16_UNORM;
	case DataFormat::R16G16B16A16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
	case DataFormat::R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
	case DataFormat::R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
	case DataFormat::R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
	case DataFormat::R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
	default: return VK_FORMAT_UNDEFINED;
	}
}

static uint32_t FindMemoryType(VkPhysicalDevice phys, uint32_t typeBits, VkMemoryPropertyFlags flags) {
	VkPhysicalDeviceMemoryProperties memProps{};
	vkGetPhysicalDeviceMemoryProperties(phys, &memProps);
	for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
		if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & flags) == flags)
			return i;
	}
	for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
		if (typeBits & (1u << i)) return i;
	}
	return 0;
}
// ---- Objects ----

class V4XBuffer : public Buffer {
public:
	V4XBuffer(VkDevice dev, VkPhysicalDevice phys, size_t size, uint32_t usageFlags)
		: Buffer(), device_(dev), phys_(phys), size_(size), usageFlags_(usageFlags) {
		VkBufferUsageFlags vkUsage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (usageFlags & VERTEXDATA) vkUsage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
		if (usageFlags & INDEXDATA) vkUsage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
		if (usageFlags & UNIFORM) vkUsage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
		VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
		bi.size = size; bi.usage = vkUsage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		if (vkCreateBuffer(device_, &bi, nullptr, &buffer_) != VK_SUCCESS) return;
		VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device_, buffer_, &req);
#if PPSSPP_TEMP_DIAG
		if (req.size > (16u << 20)) xsdk_log_write("V4X: large buffer alloc request=%u bytes", (unsigned)size);
#endif
		VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		ai.allocationSize = req.size;
		ai.memoryTypeIndex = FindMemoryType(phys_, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		if (vkAllocateMemory(device_, &ai, nullptr, &memory_) != VK_SUCCESS) return;
		vkBindBufferMemory(device_, buffer_, memory_, 0);
		// Map once and keep it (aurora-xenon does the same): Write() is then a plain
		// memcpy, with no per-call vkMapMemory/vkUnmapMemory into the layer.
		if (vkMapMemory(device_, memory_, 0, VK_WHOLE_SIZE, 0, (void **)&mapped_) != VK_SUCCESS) { mapped_ = nullptr; return; }
		valid_ = true;
	}
	~V4XBuffer() override {
		if (mapped_) vkUnmapMemory(device_, memory_);
		if (buffer_) vkDestroyBuffer(device_, buffer_, nullptr);
		if (memory_) vkFreeMemory(device_, memory_, nullptr);
	}
	void Write(const uint8_t *data, size_t offset, size_t size) {
		if (!valid_ || !mapped_ || offset + size > size_) {
			static bool loggedOverflow = false;
			if (!loggedOverflow) {
				loggedOverflow = true;
				xsdk_log_write("V4X: V4XBuffer::Write rejected offset=%u size=%u capacity=%u valid=%d", (unsigned)offset, (unsigned)size, (unsigned)size_, (int)valid_);
			}
			return;
		}
		memcpy(mapped_ + offset, data, size);
	}
	VkBuffer buffer_ = VK_NULL_HANDLE; VkDeviceMemory memory_ = VK_NULL_HANDLE;
	uint8_t *mapped_ = nullptr;
	VkDevice device_ = VK_NULL_HANDLE; VkPhysicalDevice phys_ = VK_NULL_HANDLE;
	size_t size_ = 0; uint32_t usageFlags_ = 0; bool valid_ = false;
};

class V4XTexture : public Texture {
public:
	V4XTexture() : Texture() {}
	~V4XTexture() override {
		if (view_) vkDestroyImageView(device_, view_, nullptr);
		if (image_) vkDestroyImage(device_, image_, nullptr);
		if (memory_) vkFreeMemory(device_, memory_, nullptr);
	}
	void InitDesc(const TextureDesc &desc) {
		width_ = desc.width; height_ = desc.height; depth_ = desc.depth; format_ = desc.format; mipLevels_ = 1;
	}
	VkDevice device_ = VK_NULL_HANDLE; VkImage image_ = VK_NULL_HANDLE;
	VkDeviceMemory memory_ = VK_NULL_HANDLE; VkImageView view_ = VK_NULL_HANDLE;
	VkFormat vkFormat_ = VK_FORMAT_UNDEFINED;
	int mipLevels_ = 1;
	std::string tag_; // TEMP-DIAG readback lookup
};

class V4XFramebuffer : public Framebuffer {
public:
	V4XFramebuffer() : Framebuffer() {}
	~V4XFramebuffer() override {
		if (framebuffer_) vkDestroyFramebuffer(device_, framebuffer_, nullptr);
		if (renderPass_) vkDestroyRenderPass(device_, renderPass_, nullptr);
		if (depthView_) vkDestroyImageView(device_, depthView_, nullptr);
		if (depthImage_) vkDestroyImage(device_, depthImage_, nullptr);
		if (depthMemory_) vkFreeMemory(device_, depthMemory_, nullptr);
		if (view_) vkDestroyImageView(device_, view_, nullptr);
		if (image_) vkDestroyImage(device_, image_, nullptr);
		if (memory_) vkFreeMemory(device_, memory_, nullptr);
	}
	void SetSize(int w, int h, int layers) { width_ = w; height_ = h; layers_ = layers; }
	VkDevice device_ = VK_NULL_HANDLE;
	VkImage image_ = VK_NULL_HANDLE; VkDeviceMemory memory_ = VK_NULL_HANDLE; VkImageView view_ = VK_NULL_HANDLE;
	VkImage depthImage_ = VK_NULL_HANDLE; VkDeviceMemory depthMemory_ = VK_NULL_HANDLE; VkImageView depthView_ = VK_NULL_HANDLE;
	bool hasDepth_ = false;
	VkRenderPass renderPass_ = VK_NULL_HANDLE; VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
	VkFormat vkFormat_ = VK_FORMAT_UNDEFINED;
};

class V4XInputLayout : public InputLayout {
public:
	V4XInputLayout() : InputLayout() {}
	std::vector<AttributeDesc> attrs_; int stride_ = 0;
};
class V4XBlendState : public BlendState {
public:
	BlendStateDesc desc_{};
};
class V4XDepthStencilState : public DepthStencilState {
public:
	DepthStencilStateDesc desc_{};
};
class V4XRasterState : public RasterState {
public:
	RasterStateDesc desc_{};
};
class V4XSamplerState : public SamplerState {
public:
	~V4XSamplerState() override { if (sampler_) vkDestroySampler(device_, sampler_, nullptr); }
	VkDevice device_ = VK_NULL_HANDLE; VkSampler sampler_ = VK_NULL_HANDLE;
};
class V4XShaderModule : public ShaderModule {
public:
	V4XShaderModule(VkDevice dev, ShaderStage stage) : ShaderModule(), device_(dev), stage_(stage) {}
	~V4XShaderModule() override { if (module_) vkDestroyShaderModule(device_, module_, nullptr); }
	ShaderStage GetStage() const override { return stage_; }
	VkDevice device_ = VK_NULL_HANDLE; VkShaderModule module_ = VK_NULL_HANDLE; ShaderStage stage_;
};
class V4XPipeline : public Pipeline {
public:
	~V4XPipeline() override {
		if (pipeline_) vkDestroyPipeline(device_, pipeline_, nullptr);
		if (layout_) vkDestroyPipelineLayout(device_, layout_, nullptr);
		if (descSetLayout_) vkDestroyDescriptorSetLayout(device_, descSetLayout_, nullptr);
		if (descPool_) vkDestroyDescriptorPool(device_, descPool_, nullptr);
	}
	VkDevice device_ = VK_NULL_HANDLE;
	VkPipeline pipeline_ = VK_NULL_HANDLE; VkPipelineLayout layout_ = VK_NULL_HANDLE;
	VkDescriptorSetLayout descSetLayout_ = VK_NULL_HANDLE; VkDescriptorPool descPool_ = VK_NULL_HANDLE;
	VkDescriptorSet descSet_ = VK_NULL_HANDLE;
	// Per-texture descriptor sets (non-game pipelines only). Updating one
	// shared set in place at bind time is wrong: the GPU reads the set at
	// execution time, so every draw in the frame would sample the last bound
	// texture. Cache one set per (view, sampler) instead; sets are allocated
	// from descPool_ (sized for this when the pipeline is created) and live
	// as long as the pipeline, so in-flight frames never see a recycled set.
	struct TextureSetKey {
		VkImageView view0;
		VkSampler sampler;
		VkImageView view1;
		bool operator==(const TextureSetKey &o) const { return view0 == o.view0 && sampler == o.sampler && view1 == o.view1; }
	};
	std::vector<TextureSetKey> textureSetKeys_;
	std::vector<VkDescriptorSet> textureSets_;
	VkDescriptorSet curSet_ = VK_NULL_HANDLE;
	// Copied out of the InputLayout at creation: callers may Release the layout right
	// after CreateGraphicsPipeline, so holding the pointer would leave it dangling.
	int vertexStride_ = 0;
	std::vector<VkVertexInputAttributeDescription> vkAttrs_;
	std::vector<VkDescriptorSetLayoutBinding> bindings_;
	bool hasTexture_ = false;
	bool hasUBO_ = false;
	bool useExternalDescriptors_ = false;
};

static constexpr uint32_t V4X_INVALID_BINDING = 0xFFFFFFFFu;

// Vulkan4Xenon object handles are pointers. A small integer is a stale or corrupted
// handle, not an object, and handing it to the layer dereferences it.
static bool V4XValidHandle(uint64_t handle) {
	return handle >= 0x10000;
}

static std::vector<VkDescriptorSetLayoutBinding> V4XPipelineBindings(bool game) {
	std::vector<VkDescriptorSetLayoutBinding> bindings;
	auto add = [&](uint32_t binding, VkDescriptorType type, VkShaderStageFlags stages) {
		VkDescriptorSetLayoutBinding b{};
		b.binding = binding;
		b.descriptorType = type;
		b.descriptorCount = 1;
		b.stageFlags = stages;
		bindings.push_back(b);
	};

	if (game) {
		// Must match DrawEngineVulkan4Xenon::InitDeviceObjects(), which owns the
		// descriptor set bound for these pipelines.
		add(DRAW_BINDING_TEXTURE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT);
		add(DRAW_BINDING_2ND_TEXTURE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT);
		add(DRAW_BINDING_DEPAL_TEXTURE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT);
		add(DRAW_BINDING_DYNUBO_BASE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
		add(DRAW_BINDING_DYNUBO_LIGHT, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT);
		add(DRAW_BINDING_DYNUBO_BONE, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT);
	} else {
		// ShaderWriter puts thin3d uniform blocks at 0 and textures at 1.
		// Two sampler slots: a depal shader samples both its indexed texture and the palette.
		add(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
		add(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT);
		add(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT);
	}
	return bindings;
}

static uint32_t V4XFindBinding(const std::vector<VkDescriptorSetLayoutBinding> &bindings, VkDescriptorType type) {
	for (const auto &b : bindings) {
		if (b.descriptorType == type)
			return b.binding;
	}
	return V4X_INVALID_BINDING;
}

static VkShaderStageFlagBits ToVkStage(ShaderStage s) { return s == ShaderStage::Vertex ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT; }
static VkPrimitiveTopology ToVkPrim(Primitive p) {
	switch (p) {
	case Primitive::TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
	case Primitive::TRIANGLE_FAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
	case Primitive::LINE_LIST: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
	case Primitive::LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
	case Primitive::POINT_LIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
	default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	}
}

static VkBlendFactor ToVkBlendFactor(BlendFactor f) {
	switch (f) {
	case BlendFactor::ZERO: return VK_BLEND_FACTOR_ZERO;
	case BlendFactor::ONE: return VK_BLEND_FACTOR_ONE;
	case BlendFactor::SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
	case BlendFactor::ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
	case BlendFactor::DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
	case BlendFactor::ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
	case BlendFactor::SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
	case BlendFactor::ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	case BlendFactor::DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
	case BlendFactor::ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
	case BlendFactor::CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
	case BlendFactor::ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
	case BlendFactor::CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
	case BlendFactor::ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
	case BlendFactor::SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR;
	case BlendFactor::ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
	case BlendFactor::SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA;
	case BlendFactor::ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
	}
	return VK_BLEND_FACTOR_ZERO;
}

static VkBlendOp ToVkBlendOp(BlendOp op) {
	switch (op) {
	case BlendOp::ADD: return VK_BLEND_OP_ADD;
	case BlendOp::SUBTRACT: return VK_BLEND_OP_SUBTRACT;
	case BlendOp::REV_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
	case BlendOp::MIN: return VK_BLEND_OP_MIN;
	case BlendOp::MAX: return VK_BLEND_OP_MAX;
	}
	return VK_BLEND_OP_ADD;
}

static VkLogicOp ToVkLogicOp(LogicOp op) {
	switch (op) {
	case LogicOp::LOGIC_CLEAR: return VK_LOGIC_OP_CLEAR;
	case LogicOp::LOGIC_SET: return VK_LOGIC_OP_SET;
	case LogicOp::LOGIC_COPY: return VK_LOGIC_OP_COPY;
	case LogicOp::LOGIC_COPY_INVERTED: return VK_LOGIC_OP_COPY_INVERTED;
	case LogicOp::LOGIC_NOOP: return VK_LOGIC_OP_NO_OP;
	case LogicOp::LOGIC_INVERT: return VK_LOGIC_OP_INVERT;
	case LogicOp::LOGIC_AND: return VK_LOGIC_OP_AND;
	case LogicOp::LOGIC_NAND: return VK_LOGIC_OP_NAND;
	case LogicOp::LOGIC_OR: return VK_LOGIC_OP_OR;
	case LogicOp::LOGIC_NOR: return VK_LOGIC_OP_NOR;
	case LogicOp::LOGIC_XOR: return VK_LOGIC_OP_XOR;
	case LogicOp::LOGIC_EQUIV: return VK_LOGIC_OP_EQUIVALENT;
	case LogicOp::LOGIC_AND_REVERSE: return VK_LOGIC_OP_AND_REVERSE;
	case LogicOp::LOGIC_AND_INVERTED: return VK_LOGIC_OP_AND_INVERTED;
	case LogicOp::LOGIC_OR_REVERSE: return VK_LOGIC_OP_OR_REVERSE;
	case LogicOp::LOGIC_OR_INVERTED: return VK_LOGIC_OP_OR_INVERTED;
	}
	return VK_LOGIC_OP_COPY;
}

// Draw's Comparison and StencilOp use Vulkan's values and order.
// thin3d Comparison order differs from VkCompareOp (GREATER/NOT_EQUAL swap),
// so map explicitly instead of casting.
static VkCompareOp ToVkCompareOp(Comparison c) {
	switch (c) {
	case Comparison::NEVER: return VK_COMPARE_OP_NEVER;
	case Comparison::LESS: return VK_COMPARE_OP_LESS;
	case Comparison::EQUAL: return VK_COMPARE_OP_EQUAL;
	case Comparison::LESS_EQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
	case Comparison::GREATER: return VK_COMPARE_OP_GREATER;
	case Comparison::NOT_EQUAL: return VK_COMPARE_OP_NOT_EQUAL;
	case Comparison::GREATER_EQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
	case Comparison::ALWAYS: return VK_COMPARE_OP_ALWAYS;
	}
	return VK_COMPARE_OP_ALWAYS;
}
static VkStencilOp ToVkStencilOp(StencilOp op) { return (VkStencilOp)op; }
static VkCullModeFlags ToVkCullMode(CullMode c) { return (VkCullModeFlags)c; }

static VkSamplerAddressMode ToVkAddressMode(TextureAddressMode mode) {
	switch (mode) {
	case TextureAddressMode::REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
	case TextureAddressMode::REPEAT_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
	case TextureAddressMode::CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	case TextureAddressMode::CLAMP_TO_EDGE:
	default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	}
}

static bool V4XUsesBlendConstant(const Vulkan4XenonPipelineState &state) {
	if (!state.blendEnable) {
		return false;
	}
	const uint32_t factors[4] = { state.srcColor, state.dstColor, state.srcAlpha, state.dstAlpha };
	for (uint32_t f : factors) {
		switch (f) {
		case VK_BLEND_FACTOR_CONSTANT_COLOR:
		case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR:
		case VK_BLEND_FACTOR_CONSTANT_ALPHA:
		case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA:
			return true;
		default:
			break;
		}
	}
	return false;
}

class Vulkan4XenonDrawContextImpl : public Vulkan4XenonDrawContext {
public:
	Vulkan4XenonDrawContextImpl() : Vulkan4XenonDrawContext() {
		caps_.vendor = GPUVendor::VENDOR_UNKNOWN;
		caps_.maxTextureSize = 4096;
		caps_.coordConvention = CoordConvention::Vulkan;
		caps_.preferredDepthBufferFormat = DataFormat::D24_S8;
		caps_.preferredShadowMapFormatLow = DataFormat::D16;
		caps_.preferredShadowMapFormatHigh = DataFormat::D24_S8;
		caps_.anisoSupported = false;
		caps_.fragmentShaderFullPrecisionFloat = true;
		caps_.blendMinMaxSupported = true;
		// The layer has vkCmdBlitImage/vkCmdCopyImage (its docs/SUPPORT.md, Commands),
		// so framebuffer copies can stay on the GPU instead of raster-draw fallbacks.
		caps_.framebufferBlitSupported = true;
		caps_.framebufferCopySupported = true;
		caps_.isTilingGPU = true;
		caps_.presentMaxInterval = 1;
		caps_.presentModesSupported = PresentMode::FIFO;
		caps_.multiSampleLevelsMask = 1;
		caps_.deviceName = "Xbox 360 Xenos (vulkan4xenon)";
		shaderLanguageDesc_.shaderLanguage = ShaderLanguage::GLSL_VULKAN;
		shaderLanguageDesc_.glslVersionNumber = 450;
		shaderLanguageDesc_.attribute = "in";
		shaderLanguageDesc_.varying_vs = "out";
		shaderLanguageDesc_.varying_fs = "in";
		shaderLanguageDesc_.fragColor0 = "fragColor0";
		shaderLanguageDesc_.fragColor1 = "fragColor1";
		shaderLanguageDesc_.texture = "texture";
		shaderLanguageDesc_.texture3D = "texture";
		// xost cannot translate OpImageFetch (texelFetch); the generator samples by UV instead.
		shaderLanguageDesc_.texelFetch = nullptr;
		// xost cannot translate OpBitcast scalars (floatBitsToUint snapping).
		shaderLanguageDesc_.bitwiseOps = false;
		shaderLanguageDesc_.glslES30 = true;
		shaderLanguageDesc_.vertexIndex = true;
	}

	~Vulkan4XenonDrawContextImpl() override { DestroyVulkan(); }

	void LogErr(const char *what) { xsdk_log_write("V4X: Vulkan4Xenon: %s failed", what); }

	bool InitVulkan() {
		if (initialized_) return true;
		VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
		app.pApplicationName = "PPSSPP X360 Bringup"; app.apiVersion = VK_API_VERSION_1_0;
		const char *instExts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME };
		VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
		ici.pApplicationInfo = &app; ici.enabledExtensionCount = 2; ici.ppEnabledExtensionNames = instExts;
		if (vkCreateInstance(&ici, nullptr, &instance_) != VK_SUCCESS) { LogErr("vkCreateInstance"); return false; }
		uint32_t gpuCount = 1; vkEnumeratePhysicalDevices(instance_, &gpuCount, &physicalDevice_);
		if (!physicalDevice_) { LogErr("no physical device"); return false; }
		float prio = 1.0f;
		VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
		qci.queueFamilyIndex = 0; qci.queueCount = 1; qci.pQueuePriorities = &prio;
		VkPhysicalDeviceFeatures features{};
		const char *devExts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
		VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
		dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
		dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = devExts; dci.pEnabledFeatures = &features;
		if (vkCreateDevice(physicalDevice_, &dci, nullptr, &device_) != VK_SUCCESS) { LogErr("vkCreateDevice"); return false; }
		vkGetDeviceQueue(device_, 0, 0, &queue_);
		VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
		cpci.queueFamilyIndex = 0; cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		if (vkCreateCommandPool(device_, &cpci, nullptr, &cmdPool_) != VK_SUCCESS) { LogErr("vkCreateCommandPool"); return false; }
		VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		cbai.commandPool = cmdPool_; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1;
		if (vkAllocateCommandBuffers(device_, &cbai, &cmd_) != VK_SUCCESS) { LogErr("vkAllocateCommandBuffers"); return false; }
		VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		if (vkCreateFence(device_, &fci, nullptr, &fence_) != VK_SUCCESS) { LogErr("vkCreateFence"); return false; }

		// The layer dereferences image views in vkUpdateDescriptorSets, so unused
		// sampler bindings need a real view instead of VK_NULL_HANDLE.
		VkImageCreateInfo nici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		nici.imageType = VK_IMAGE_TYPE_2D; nici.format = VK_FORMAT_R8G8B8A8_UNORM;
		nici.extent = {1, 1, 1}; nici.mipLevels = 1; nici.arrayLayers = 1;
		nici.samples = VK_SAMPLE_COUNT_1_BIT; nici.tiling = VK_IMAGE_TILING_OPTIMAL;
		nici.usage = VK_IMAGE_USAGE_SAMPLED_BIT; nici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if (vkCreateImage(device_, &nici, nullptr, &nullImage_) == VK_SUCCESS) {
			VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device_, nullImage_, &req);
			VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
			ai.allocationSize = req.size; ai.memoryTypeIndex = FindMemoryType(physicalDevice_, req.memoryTypeBits, 0);
			if (vkAllocateMemory(device_, &ai, nullptr, &nullImageMemory_) == VK_SUCCESS) {
				vkBindImageMemory(device_, nullImage_, nullImageMemory_, 0);
				VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
				vi.image = nullImage_; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = nici.format;
				vi.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
				vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
				vkCreateImageView(device_, &vi, nullptr, &nullImageView_);
			}
		}
		if (!CreateDisplaySwapchain()) return false;
		v4x_set_shader_cache("game:\\ppsspp\\v4xcache");
		initialized_ = true;
		xsdk_log_write("V4X: Vulkan4Xenon thin3d init ok %ux%u", swapW_, swapH_);
		return true;
	}

	bool CreateDisplaySwapchain() {
		uint32_t displayCount = 1; VkDisplayPropertiesKHR display{};
		if (vkGetPhysicalDeviceDisplayPropertiesKHR(physicalDevice_, &displayCount, &display) != VK_SUCCESS) { LogErr("getDisplayProps"); return false; }
		uint32_t modeCount = 1; VkDisplayModePropertiesKHR mode{};
		if (vkGetDisplayModePropertiesKHR(physicalDevice_, display.display, &modeCount, &mode) != VK_SUCCESS) { LogErr("getDisplayModeProps"); return false; }
		VkDisplaySurfaceCreateInfoKHR dsci{VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR};
		dsci.displayMode = mode.displayMode; dsci.planeIndex = 0;
		dsci.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR; dsci.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
		dsci.imageExtent = mode.parameters.visibleRegion;
		if (vkCreateDisplayPlaneSurfaceKHR(instance_, &dsci, nullptr, &surface_) != VK_SUCCESS) { LogErr("createDisplaySurface"); return false; }

		VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
		sci.surface = surface_; sci.minImageCount = 3;
		sci.imageFormat = VK_FORMAT_B8G8R8A8_UNORM; sci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
		sci.imageExtent = mode.parameters.visibleRegion; sci.imageArrayLayers = 1;
		sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		sci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
		sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
		sci.presentMode = VK_PRESENT_MODE_FIFO_KHR; sci.clipped = VK_TRUE;
		if (vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_) != VK_SUCCESS) { LogErr("vkCreateSwapchain"); return false; }
		swapW_ = mode.parameters.visibleRegion.width; swapH_ = mode.parameters.visibleRegion.height;
		vkGetSwapchainImagesKHR(device_, swapchain_, &swapImageCount_, nullptr);
		swapImages_.resize(swapImageCount_);
		vkGetSwapchainImagesKHR(device_, swapchain_, &swapImageCount_, swapImages_.data());

		VkAttachmentDescription att{};
		att.format = VK_FORMAT_B8G8R8A8_UNORM; att.samples = VK_SAMPLE_COUNT_1_BIT;
		att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
		VkSubpassDescription sub{}; sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sub.colorAttachmentCount = 1; sub.pColorAttachments = &ref;
		VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
		rpci.attachmentCount = 1; rpci.pAttachments = &att; rpci.subpassCount = 1; rpci.pSubpasses = &sub;
		if (vkCreateRenderPass(device_, &rpci, nullptr, &renderPass_) != VK_SUCCESS) { LogErr("vkCreateRenderPass"); return false; }

		// Same pass but loading instead of clearing, for every pass after the first in a frame.
		VkAttachmentDescription attLoad = att;
		attLoad.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		rpci.pAttachments = &attLoad;
		if (vkCreateRenderPass(device_, &rpci, nullptr, &renderPassLoad_) != VK_SUCCESS) { LogErr("vkCreateRenderPass load"); return false; }

		swapViews_.resize(swapImageCount_); swapFramebuffers_.resize(swapImageCount_);
		swapFramebuffersLoad_.resize(swapImageCount_);
		for (uint32_t i = 0; i < swapImageCount_; i++) {
			VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
			ivci.image = swapImages_[i]; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = VK_FORMAT_B8G8R8A8_UNORM;
			ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
			if (vkCreateImageView(device_, &ivci, nullptr, &swapViews_[i]) != VK_SUCCESS) { LogErr("swap imageview"); return false; }
			VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
			fbci.renderPass = renderPass_; fbci.attachmentCount = 1; fbci.pAttachments = &swapViews_[i];
			fbci.width = swapW_; fbci.height = swapH_; fbci.layers = 1;
			if (vkCreateFramebuffer(device_, &fbci, nullptr, &swapFramebuffers_[i]) != VK_SUCCESS) { LogErr("swap framebuffer"); return false; }
			fbci.renderPass = renderPassLoad_;
			if (vkCreateFramebuffer(device_, &fbci, nullptr, &swapFramebuffersLoad_[i]) != VK_SUCCESS) { LogErr("swap framebuffer load"); return false; }
		}
		return true;
	}

	void DestroyVulkan() {
		if (device_) vkDeviceWaitIdle(device_);
		RetirePendingUploads(true);
		for (V4XBuffer *b : upExtraBuffers_) delete b;
		upExtraBuffers_.clear();
		delete upBuffer_; upBuffer_ = nullptr;
		for (V4XBuffer *b : dynamicUBOExtraBuffers_) delete b;
		dynamicUBOExtraBuffers_.clear();
		delete dynamicUBO_; dynamicUBO_ = nullptr;
		for (auto *ubo : gameUBOs_) delete ubo;
		gameUBOs_.clear();
		if (defaultSampler_) { vkDestroySampler(device_, defaultSampler_, nullptr); defaultSampler_ = VK_NULL_HANDLE; }
		if (nullImageView_) { vkDestroyImageView(device_, nullImageView_, nullptr); nullImageView_ = VK_NULL_HANDLE; }
		if (nullImage_) { vkDestroyImage(device_, nullImage_, nullptr); nullImage_ = VK_NULL_HANDLE; }
		if (nullImageMemory_) { vkFreeMemory(device_, nullImageMemory_, nullptr); nullImageMemory_ = VK_NULL_HANDLE; }
		for (auto fb : swapFramebuffers_) if (fb) vkDestroyFramebuffer(device_, fb, nullptr);
		for (auto fb : swapFramebuffersLoad_) if (fb) vkDestroyFramebuffer(device_, fb, nullptr);
		for (auto v : swapViews_) if (v) vkDestroyImageView(device_, v, nullptr);
		if (renderPass_) vkDestroyRenderPass(device_, renderPass_, nullptr);
		if (renderPassLoad_) vkDestroyRenderPass(device_, renderPassLoad_, nullptr);
		if (gameRenderPass_) vkDestroyRenderPass(device_, gameRenderPass_, nullptr);
		if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
		if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
		if (fence_) vkDestroyFence(device_, fence_, nullptr);
		if (cmdPool_) vkDestroyCommandPool(device_, cmdPool_, nullptr);
		if (device_) vkDestroyDevice(device_, nullptr);
		if (instance_) vkDestroyInstance(instance_, nullptr);
		instance_ = VK_NULL_HANDLE; device_ = VK_NULL_HANDLE; initialized_ = false;
	}

	// ---- DrawContext API ----
	const DeviceCaps &GetDeviceCaps() const override { return caps_; }
	uint32_t GetDataFormatSupport(DataFormat fmt) const override { (void)fmt; return FMT_TEXTURE | FMT_RENDERTARGET | FMT_INPUTLAYOUT; }
	uint32_t GetSupportedShaderLanguages() const override { return (uint32_t)ShaderLanguage::GLSL_VULKAN; }

	DepthStencilState *CreateDepthStencilState(const DepthStencilStateDesc &desc) override { auto *s = new V4XDepthStencilState(); s->desc_ = desc; return s; }
	BlendState *CreateBlendState(const BlendStateDesc &desc) override { auto *s = new V4XBlendState(); s->desc_ = desc; return s; }
	SamplerState *CreateSamplerState(const SamplerStateDesc &desc) override {
		if (!initialized_) InitVulkan();
		auto *s = new V4XSamplerState(); s->device_ = device_;
		VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
		sci.magFilter = desc.magFilter == TextureFilter::LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		sci.minFilter = desc.minFilter == TextureFilter::LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		sci.mipmapMode = desc.mipFilter == TextureFilter::LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
		sci.addressModeU = ToVkAddressMode(desc.wrapU);
		sci.addressModeV = ToVkAddressMode(desc.wrapV);
		sci.addressModeW = ToVkAddressMode(desc.wrapW);
		// Not VK_LOD_CLAMP_NONE: vulkan4xenon/Xenia returns black for LODs
		// beyond a texture's mip count instead of clamping, which erases
		// minified single-level textures (UI text/icons). Thin3d textures
		// bound through here are single-level, so clamp to level 0. Game
		// pipelines use external descriptors and are unaffected.
		sci.maxLod = 0.0f;
		vkCreateSampler(device_, &sci, nullptr, &s->sampler_);
		return s;
	}
	uint64_t GetSamplerVk(SamplerState *state) override {
		return state ? (uint64_t)((V4XSamplerState *)state)->sampler_ : 0;
	}
	RasterState *CreateRasterState(const RasterStateDesc &desc) override { auto *s = new V4XRasterState(); s->desc_ = desc; return s; }
	InputLayout *CreateInputLayout(const InputLayoutDesc &desc) override { auto *l = new V4XInputLayout(); l->attrs_ = desc.attributes; l->stride_ = desc.stride; return l; }
	ShaderModule *CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag) override {
		(void)language;
		if (!initialized_) InitVulkan();
		std::string source((const char *)data, dataSize);
		std::vector<uint32_t> spirv;
		std::string error;
		if (!GLSLtoSPV(ToVkStage(stage), source.c_str(), GLSLVariant::VULKAN, spirv, &error, nullptr)) {
			xsdk_log_write("V4X: GLSLtoSPV failed tag=%s: %s", tag ? tag : "", error.c_str());
#if PPSSPP_TEMP_DIAG
			// TEMP-DIAG: dump the failing source once per stage to the log
			// (raw fopen of game:/ paths does not work on hardware).
			static int failDumped[3] = {0, 0, 0};
			int stageIdx = ToVkStage(stage) == VK_SHADER_STAGE_VERTEX_BIT ? 0 : (ToVkStage(stage) == VK_SHADER_STAGE_FRAGMENT_BIT ? 1 : 2);
			if (!failDumped[stageIdx]) {
				failDumped[stageIdx] = 1;
				xsdk_log_write("FAILSHADER-BEGIN stage=%d tag=%s", stageIdx, tag ? tag : "");
				const char *p = source.c_str();
				while (*p) {
					const char *nl = strchr(p, '\n');
					size_t len = nl ? (size_t)(nl - p) : strlen(p);
					char line[256];
					if (len >= sizeof(line)) len = sizeof(line) - 1;
					memcpy(line, p, len);
					line[len] = '\0';
					xsdk_log_write("FAILSHADER|%s", line);
					if (!nl) break;
					p = nl + 1;
				}
				xsdk_log_write("FAILSHADER-END");
			}
#endif
			return nullptr;
		}
		auto *m = new V4XShaderModule(device_, stage);
		VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
		smci.codeSize = spirv.size() * sizeof(uint32_t); smci.pCode = spirv.data();
		VkResult r = vkCreateShaderModule(device_, &smci, nullptr, &m->module_);
		if (r != VK_SUCCESS) {
			xsdk_log_write("V4X: vkCreateShaderModule failed %d tag=%s", (int)r, tag ? tag : "");
			m->Release();
			return nullptr;
		}
#if PPSSPP_TEMP_DIAG
		xsdk_log_write("V4X: shader module ok stage=%d words=%u tag=%s", (int)stage, (unsigned)spirv.size(), tag ? tag : "");
#endif
		return m;
	}

	Pipeline *CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) override {
		Vulkan4XenonPipelineState state{};
		if (desc.blend) {
			const BlendStateDesc &b = ((const V4XBlendState *)desc.blend)->desc_;
			state.blendEnable = b.enabled;
			state.srcColor = ToVkBlendFactor(b.srcCol);
			state.dstColor = ToVkBlendFactor(b.dstCol);
			state.srcAlpha = ToVkBlendFactor(b.srcAlpha);
			state.dstAlpha = ToVkBlendFactor(b.dstAlpha);
			state.blendOpColor = ToVkBlendOp(b.eqCol);
			state.blendOpAlpha = ToVkBlendOp(b.eqAlpha);
			state.colorWriteMask = (uint32_t)b.colorMask;
			state.logicOpEnable = b.logicEnabled;
			state.logicOp = ToVkLogicOp(b.logicOp);
		}
		if (desc.depthStencil) {
			const DepthStencilStateDesc &d = ((const V4XDepthStencilState *)desc.depthStencil)->desc_;
			state.depthTestEnable = d.depthTestEnabled;
			state.depthWriteEnable = d.depthWriteEnabled;
			state.depthCompareOp = ToVkCompareOp(d.depthCompare);
			state.stencilTestEnable = d.stencilEnabled;
			state.stencilCompareOp = ToVkCompareOp(d.stencil.compareOp);
			state.stencilPassOp = ToVkStencilOp(d.stencil.passOp);
			state.stencilFailOp = ToVkStencilOp(d.stencil.failOp);
			state.stencilDepthFailOp = ToVkStencilOp(d.stencil.depthFailOp);
		}
		if (desc.raster) {
			state.cullMode = ToVkCullMode(((const V4XRasterState *)desc.raster)->desc_.cull);
		}
		return CreatePipelineImpl(desc, state, tag);
	}

	Pipeline *CreateGameGraphicsPipeline(const PipelineDesc &desc, const Vulkan4XenonPipelineState &state, const char *tag) override {
		return CreatePipelineImpl(desc, state, tag);
	}

	Pipeline *CreatePipelineImpl(const PipelineDesc &desc, const Vulkan4XenonPipelineState &state, const char *tag) {
		if (!initialized_) InitVulkan();
#if PPSSPP_TEMP_DIAG
		xsdk_log_write("V4X: pipeline begin tag=%s shaders=%u", tag ? tag : "", (unsigned)desc.shaders.size());
#endif
		auto *p = new V4XPipeline(); p->device_ = device_;
		const V4XInputLayout *inputLayout = (const V4XInputLayout *)desc.inputLayout;
		p->vertexStride_ = inputLayout ? inputLayout->stride_ : 0;
		p->useExternalDescriptors_ = tag && strcmp(tag, V4X_GAME_PIPELINE_TAG) == 0;
		// PresentationCommon's PipelineDesc leaves samplers empty because the usual
		// Vulkan thin3d layout always reserves texture binding 1.
		p->hasTexture_ = !p->useExternalDescriptors_;
		p->hasUBO_ = desc.uniformDesc != nullptr;
		p->bindings_ = V4XPipelineBindings(p->useExternalDescriptors_);

		VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		dslci.bindingCount = (uint32_t)p->bindings_.size(); dslci.pBindings = p->bindings_.data();
		vkCreateDescriptorSetLayout(device_, &dslci, nullptr, &p->descSetLayout_);
		VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		plci.setLayoutCount = 1; plci.pSetLayouts = &p->descSetLayout_;
		vkCreatePipelineLayout(device_, &plci, nullptr, &p->layout_);

		// Non-game pipelines cache one descriptor set per texture (see V4XPipeline),
		// so their pool needs room for many sets. Game pipelines bind external sets.
		const uint32_t setMultiplier = p->useExternalDescriptors_ ? 1 : 256;
		std::vector<VkDescriptorPoolSize> sizes;
		for (const auto &b : p->bindings_) {
			auto it = std::find_if(sizes.begin(), sizes.end(), [&](const VkDescriptorPoolSize &s) { return s.type == b.descriptorType; });
			if (it == sizes.end())
				sizes.push_back({b.descriptorType, setMultiplier});
			else
				it->descriptorCount += setMultiplier;
		}
		VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
		dpci.maxSets = setMultiplier; dpci.poolSizeCount = (uint32_t)sizes.size(); dpci.pPoolSizes = sizes.data();
		vkCreateDescriptorPool(device_, &dpci, nullptr, &p->descPool_);
		VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		dsai.descriptorPool = p->descPool_; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &p->descSetLayout_;
		vkAllocateDescriptorSets(device_, &dsai, &p->descSet_);
		std::vector<VkPipelineShaderStageCreateInfo> stages;
		for (auto *sm : desc.shaders) {
			auto *vsm = (V4XShaderModule *)sm;
			VkPipelineShaderStageCreateInfo ss{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
			ss.stage = ToVkStage(vsm->stage_); ss.module = vsm->module_; ss.pName = "main";
			stages.push_back(ss);
		}
		VkVertexInputBindingDescription bind{}; bind.binding = 0; bind.stride = (uint32_t)p->vertexStride_; bind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		VkVertexInputBindingDescription litBind{}; litBind.binding = 1; litBind.stride = 8; litBind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		bool hasLitBinding = false;
		for (auto &a : inputLayout ? inputLayout->attrs_ : std::vector<AttributeDesc>{}) {
			VkVertexInputAttributeDescription va{}; va.location = a.location; va.binding = a.binding; va.offset = a.offset;
			va.format = ToVkDataFormat(a.format); if (va.format == VK_FORMAT_UNDEFINED) va.format = VK_FORMAT_R32G32B32A32_SFLOAT;
			if (a.binding == 1)
				hasLitBinding = true;
			p->vkAttrs_.push_back(va);
		}
		VkVertexInputBindingDescription binds[2] = { bind, litBind };
		VkPipelineVertexInputStateCreateInfo vis{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vis.vertexBindingDescriptionCount = p->vertexStride_ > 0 ? (hasLitBinding ? 2 : 1) : 0; vis.pVertexBindingDescriptions = binds;
		vis.vertexAttributeDescriptionCount = (uint32_t)p->vkAttrs_.size(); vis.pVertexAttributeDescriptions = p->vkAttrs_.data();
		VkPipelineInputAssemblyStateCreateInfo ias{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ias.topology = ToVkPrim(desc.prim);
		VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vps.viewportCount = 1; vps.scissorCount = 1;
		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = (VkCullModeFlags)state.cullMode;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
		rs.depthClampEnable = state.depthClampEnable;
		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		dss.depthTestEnable = state.depthTestEnable;
		dss.depthWriteEnable = state.depthWriteEnable;
		dss.depthCompareOp = (VkCompareOp)state.depthCompareOp;
		dss.stencilTestEnable = state.stencilTestEnable;
		dss.front.failOp = (VkStencilOp)state.stencilFailOp;
		dss.front.passOp = (VkStencilOp)state.stencilPassOp;
		dss.front.depthFailOp = (VkStencilOp)state.stencilDepthFailOp;
		dss.front.compareOp = (VkCompareOp)state.stencilCompareOp;
		dss.front.compareMask = 0xFF;
		dss.front.writeMask = 0xFF;
		dss.front.reference = 0;
		dss.back = dss.front;

		VkPipelineColorBlendAttachmentState cba{};
		cba.colorWriteMask = state.colorWriteMask;
		// The v4x/Xenia path has shown symptoms consistent with blendEnable=false
		// being ignored (additive accumulation where pass1 should replace). Force
		// "disabled" blending to enabled ONE/ZERO/ADD, which is equivalent.
		const bool blendOn = state.blendEnable != 0;
		cba.blendEnable = VK_TRUE;
		cba.srcColorBlendFactor = blendOn ? (VkBlendFactor)state.srcColor : VK_BLEND_FACTOR_ONE;
		cba.dstColorBlendFactor = blendOn ? (VkBlendFactor)state.dstColor : VK_BLEND_FACTOR_ZERO;
		cba.srcAlphaBlendFactor = blendOn ? (VkBlendFactor)state.srcAlpha : VK_BLEND_FACTOR_ONE;
		cba.dstAlphaBlendFactor = blendOn ? (VkBlendFactor)state.dstAlpha : VK_BLEND_FACTOR_ZERO;
		cba.colorBlendOp = blendOn ? (VkBlendOp)state.blendOpColor : VK_BLEND_OP_ADD;
		cba.alphaBlendOp = blendOn ? (VkBlendOp)state.blendOpAlpha : VK_BLEND_OP_ADD;
		VkPipelineColorBlendStateCreateInfo cbs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		cbs.attachmentCount = 1; cbs.pAttachments = &cba;
		// The v4x layer refuses logic ops; never request them.
		cbs.logicOpEnable = VK_FALSE;
		cbs.logicOp = VK_LOGIC_OP_COPY;

		VkDynamicState dyn[7];
		uint32_t numDyn = 0;
		dyn[numDyn++] = VK_DYNAMIC_STATE_VIEWPORT;
		dyn[numDyn++] = VK_DYNAMIC_STATE_SCISSOR;
		if (state.stencilTestEnable) {
			dyn[numDyn++] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;
			dyn[numDyn++] = VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK;
			dyn[numDyn++] = VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
		}
		if (V4XUsesBlendConstant(state)) {
			dyn[numDyn++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
		}
		VkPipelineDynamicStateCreateInfo dsci{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
		dsci.dynamicStateCount = numDyn; dsci.pDynamicStates = dyn;

		// Game pipelines must be created against a depth-capable render pass:
		// the layer discards the depth state of pipelines created against a
		// pass without depth, which left every game pipeline depth-testing
		// with ALWAYS. The pass itself is never begun; the framebuffer passes
		// the draws actually render into carry their own depth attachments.
		if (p->useExternalDescriptors_ && !gameRenderPass_) {
			VkAttachmentDescription gatt{};
			gatt.format = VK_FORMAT_B8G8R8A8_UNORM; gatt.samples = VK_SAMPLE_COUNT_1_BIT;
			gatt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; gatt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			gatt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD; gatt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
			gatt.initialLayout = VK_IMAGE_LAYOUT_GENERAL; gatt.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
			VkAttachmentDescription gdepth{};
			gdepth.format = VK_FORMAT_D24_UNORM_S8_UINT; gdepth.samples = VK_SAMPLE_COUNT_1_BIT;
			gdepth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; gdepth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			gdepth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD; gdepth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
			gdepth.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			gdepth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			VkAttachmentDescription gatts[2] = { gatt, gdepth };
			VkAttachmentReference gref{0, VK_IMAGE_LAYOUT_GENERAL};
			VkAttachmentReference gdepthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
			VkSubpassDescription gsub{};
			gsub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
			gsub.colorAttachmentCount = 1; gsub.pColorAttachments = &gref;
			gsub.pDepthStencilAttachment = &gdepthRef;
			VkRenderPassCreateInfo grpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
			grpci.attachmentCount = 2; grpci.pAttachments = gatts; grpci.subpassCount = 1; grpci.pSubpasses = &gsub;
			if (vkCreateRenderPass(device_, &grpci, nullptr, &gameRenderPass_) != VK_SUCCESS) {
				LogErr("gameRenderPass create");
				gameRenderPass_ = VK_NULL_HANDLE;
			}
		}

		VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gpci.stageCount = (uint32_t)stages.size(); gpci.pStages = stages.data();
		gpci.pVertexInputState = &vis; gpci.pInputAssemblyState = &ias; gpci.pViewportState = &vps; gpci.pRasterizationState = &rs;
		gpci.pMultisampleState = &ms; gpci.pDepthStencilState = &dss; gpci.pColorBlendState = &cbs; gpci.pDynamicState = &dsci;
		gpci.layout = p->layout_;
		gpci.renderPass = (p->useExternalDescriptors_ && gameRenderPass_) ? gameRenderPass_ : renderPass_;
		gpci.subpass = 0;
		VkResult r = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &p->pipeline_);
#if PPSSPP_TEMP_DIAG
		xsdk_log_write("V4X: pipeline end tag=%s result=%d game=%d", tag ? tag : "", (int)r, (int)p->useExternalDescriptors_);
#endif
		if (r != VK_SUCCESS) {
			xsdk_log_write("V4X: CreateGraphicsPipeline failed tag=%s result=%d", tag ? tag : "", (int)r);
		}
		return p;
	}

	Buffer *CreateBuffer(size_t size, uint32_t usageFlags) override {
#if PPSSPP_TEMP_DIAG
		if (size > (16u << 20))
			xsdk_log_write("V4X: CreateBuffer %u bytes usage=%u", (unsigned)size, usageFlags);
#endif
		if (!initialized_)
			InitVulkan();
		return new V4XBuffer(device_, physicalDevice_, size, usageFlags);
	}
	Texture *CreateTexture(const TextureDesc &desc) override {
		if (!initialized_) InitVulkan();
		auto *t = new V4XTexture(); t->device_ = device_;
		t->InitDesc(desc);
		t->tag_ = desc.tag ? desc.tag : "";
#if PPSSPP_TEMP_DIAG
		allTextures_.push_back(t); // TEMP-DIAG readback tracking
#endif
		VkFormat fmt = ToVkDataFormat(desc.format); if (fmt == VK_FORMAT_UNDEFINED) fmt = VK_FORMAT_R8G8B8A8_UNORM; t->vkFormat_ = fmt;
		VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		ici.imageType = VK_IMAGE_TYPE_2D; ici.format = fmt; ici.extent = {(uint32_t)desc.width, (uint32_t)desc.height, 1};
		ici.mipLevels = 1; ici.arrayLayers = 1; ici.samples = VK_SAMPLE_COUNT_1_BIT; ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if (vkCreateImage(device_, &ici, nullptr, &t->image_) != VK_SUCCESS) { xsdk_log_write("V4X: CreateTexture vkCreateImage failed %dx%d fmt=%d", desc.width, desc.height, (int)fmt); t->image_ = VK_NULL_HANDLE; return t; }
		VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device_, t->image_, &req);
#if PPSSPP_TEMP_DIAG
		if (req.size > (16u << 20)) xsdk_log_write("V4X: large texture %dx%d format=%d req=%u bytes", desc.width, desc.height, (int)fmt, (unsigned)req.size);
#endif
		VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = req.size;
		ai.memoryTypeIndex = FindMemoryType(physicalDevice_, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (vkAllocateMemory(device_, &ai, nullptr, &t->memory_) != VK_SUCCESS) { xsdk_log_write("V4X: CreateTexture vkAllocateMemory failed %dx%d fmt=%d req=%u", desc.width, desc.height, (int)fmt, (unsigned)req.size); t->memory_ = VK_NULL_HANDLE; t->view_ = VK_NULL_HANDLE; return t; }
		vkBindImageMemory(device_, t->image_, t->memory_, 0);
		VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		ivci.image = t->image_; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = fmt; ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		if (vkCreateImageView(device_, &ivci, nullptr, &t->view_) != VK_SUCCESS) { xsdk_log_write("V4X: CreateTexture vkCreateImageView failed %dx%d fmt=%d", desc.width, desc.height, (int)fmt); t->view_ = VK_NULL_HANDLE; }
		if (!desc.initData.empty() && desc.initData[0])
			UploadTextureWithCallback(t, desc.initData[0], desc.initDataCallback, desc.width, desc.height, V4XTexelBytes(fmt));
		return t;
	}

	static int V4XTexelBytes(VkFormat fmt) {
		if (fmt == VK_FORMAT_B5G6R5_UNORM_PACK16 || fmt == VK_FORMAT_R5G6B5_UNORM_PACK16 || fmt == VK_FORMAT_R16_UNORM) return 2;
		if (fmt == VK_FORMAT_R8_UNORM) return 1;
		return 4;
	}
	// The source pointer may have a different row pitch from the texture (e.g. the
	// 480-wide FMV inside a 512-pixel-strided buffer). Honour the callback that
	// repacks/converts it into tightly packed rows before uploading.
	void UploadTextureWithCallback(V4XTexture *t, const uint8_t *src, const TextureCallback &cb, int w, int h, int tb) {
		if (!src) return;
		if (!cb) { UploadTexture(t, src, w * tb); return; }
		const size_t size = (size_t)w * (size_t)h * (size_t)tb;
		std::vector<uint8_t> packed(size, 0);
		if (!cb(packed.data(), src, (uint32_t)w, (uint32_t)h, 1, (uint32_t)(w * tb), (uint32_t)(w * tb))) {
			// Callback says the source is already tightly packed.
			UploadTexture(t, src, w * tb);
			return;
		}
		UploadTexture(t, packed.data(), w * tb);
	}

	void UploadTexture(V4XTexture *t, const uint8_t *data, int byteStride) {
		const int tb = V4XTexelBytes(t->vkFormat_);
		const int w = t->Width(), h = t->Height();
		const int srcStride = byteStride > 0 ? byteStride : w * tb;
		// Tightly packed copy: exactly w*tb bytes per row. Caller data is packed.
		size_t size = (size_t)w * (size_t)tb * (size_t)h;
#if PPSSPP_TEMP_DIAG
		if (size >= (size_t)4 * 1024 * 1024) { xsdk_log_write("V4X: UploadTexture %dx%d size=%zu", w, h, size); }
#endif
		VkBuffer staging = VK_NULL_HANDLE; VkDeviceMemory stagingMem = VK_NULL_HANDLE;
		const double _stageStart = time_now_d();
		VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
		if (vkCreateBuffer(device_, &bi, nullptr, &staging) != VK_SUCCESS) { xsdk_log_write("V4X: UploadTexture vkCreateBuffer failed %dx%d size=%zu", w, h, size); return; }
		VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device_, staging, &req);
		VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = req.size;
		// Cached memory when the driver has it: the CPU reads the staging data back at replay, and
		// the GPU's write-combined memory is slow to read (~80 MB/s for a 480x272 upload).
		ai.memoryTypeIndex = FindMemoryType(physicalDevice_, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
		if (vkAllocateMemory(device_, &ai, nullptr, &stagingMem) != VK_SUCCESS) { xsdk_log_write("V4X: UploadTexture vkAllocateMemory failed %dx%d size=%zu req=%llu typeBits=%x", w, h, size, (unsigned long long)req.size, req.memoryTypeBits); vkDestroyBuffer(device_, staging, nullptr); return; }
		vkBindBufferMemory(device_, staging, stagingMem, 0);
		void *mapped = nullptr; vkMapMemory(device_, stagingMem, 0, size, 0, &mapped);
		if (!mapped) { xsdk_log_write("V4X: UploadTexture vkMapMemory failed %dx%d size=%zu", w, h, size); }
		if (srcStride == w * tb) { memcpy(mapped, data, size); }
		else { for (int y = 0; y < h; y++) memcpy((uint8_t *)mapped + (size_t)w * tb * y, data + (size_t)srcStride * y, (size_t)w * tb); }
		vkUnmapMemory(device_, stagingMem);
		V4XProfile::g_frame.btStageMs += (time_now_d() - _stageStart) * 1000.0;
		const double _submitStart = time_now_d();
		VkCommandBuffer cmd = BeginImmediate();
		TransitionImage(cmd, t->image_, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		VkBufferImageCopy region{}; region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
		vkCmdCopyBufferToImage(cmd, staging, t->image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		TransitionImage(cmd, t->image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		SubmitUpload(cmd, staging, stagingMem);
		V4XProfile::g_frame.btSubmitMs += (time_now_d() - _submitStart) * 1000.0;
	}
	void TransitionImage(VkCommandBuffer cmd, VkImage image, VkImageLayout oldL, VkImageLayout newL) {
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.oldLayout = oldL; b.newLayout = newL; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		b.srcAccessMask = 0; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
	}
	VkCommandBuffer BeginImmediate() {
		VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		ai.commandPool = cmdPool_; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
		VkCommandBuffer cmd; vkAllocateCommandBuffers(device_, &ai, &cmd);
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(cmd, &bi); return cmd;
	}
	// Queue the copy on the shared (ordered) queue and retire the staging resources
	// later, instead of vkQueueWaitIdle per upload. Staging buffer/memory and the
	// command buffer stay alive in pendingUploads_ until their fence signals;
	// RetirePendingUploads() runs at BeginFrame, and immediately (waiting) if too
	// many uploads are pending, which bounds staging memory.
	void SubmitUpload(VkCommandBuffer cmd, VkBuffer staging, VkDeviceMemory stagingMem) {
		vkEndCommandBuffer(cmd);
		VkFence fence = VK_NULL_HANDLE;
		VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
		if (vkCreateFence(device_, &fci, nullptr, &fence) == VK_SUCCESS) {
			vkQueueSubmit(queue_, 1, &si, fence);
			pendingUploads_.push_back(PendingUpload{ cmd, staging, stagingMem, fence });
			if (pendingUploads_.size() >= 32)
				RetirePendingUploads(true);
			return;
		}
		// No fence available: fall back to a full drain (should not happen).
		vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE); vkQueueWaitIdle(queue_);
		vkFreeCommandBuffers(device_, cmdPool_, 1, &cmd);
		vkDestroyBuffer(device_, staging, nullptr); vkFreeMemory(device_, stagingMem, nullptr);
	}
	void RetirePendingUploads(bool waitAll) {
		for (size_t i = 0; i < pendingUploads_.size(); ) {
			PendingUpload &p = pendingUploads_[i];
			VkResult r = vkGetFenceStatus(device_, p.fence);
			if (r != VK_SUCCESS && !waitAll) {
				++i;
				continue;
			}
			if (r != VK_SUCCESS)
				vkWaitForFences(device_, 1, &p.fence, VK_TRUE, UINT64_MAX);
			vkFreeCommandBuffers(device_, cmdPool_, 1, &p.cmd);
			vkDestroyBuffer(device_, p.staging, nullptr);
			vkFreeMemory(device_, p.stagingMem, nullptr);
			vkDestroyFence(device_, p.fence, nullptr);
			pendingUploads_[i] = pendingUploads_.back();
			pendingUploads_.pop_back();
		}
	}

	Framebuffer *CreateFramebuffer(const FramebufferDesc &desc) override {
		if (!initialized_) InitVulkan();
		auto *f = new V4XFramebuffer(); f->device_ = device_;
		int w = desc.width > 0 ? desc.width : 1;
		int h = desc.height > 0 ? desc.height : 1;
		int layers = desc.numLayers > 0 ? desc.numLayers : 1;
		VkFormat fmt = VK_FORMAT_B8G8R8A8_UNORM; f->vkFormat_ = fmt;
		VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		ici.imageType = VK_IMAGE_TYPE_2D; ici.format = fmt; ici.extent = {(uint32_t)w, (uint32_t)h, 1};
		ici.mipLevels = 1; ici.arrayLayers = (uint32_t)layers; ici.samples = VK_SAMPLE_COUNT_1_BIT; ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if (vkCreateImage(device_, &ici, nullptr, &f->image_) != VK_SUCCESS) { LogErr("fbo createImage"); f->SetSize(w, h, layers); return f; }
		VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device_, f->image_, &req);
#if PPSSPP_TEMP_DIAG
		if (req.size > (16u << 20)) xsdk_log_write("V4X: large fbo alloc %dx%d layers=%d req=%u bytes", w, h, layers, (unsigned)req.size);
#endif
		VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = req.size;
		ai.memoryTypeIndex = FindMemoryType(physicalDevice_, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (vkAllocateMemory(device_, &ai, nullptr, &f->memory_) != VK_SUCCESS) { LogErr("fbo allocMemory"); f->SetSize(w, h, layers); return f; }
		vkBindImageMemory(device_, f->image_, f->memory_, 0);
		VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		ivci.image = f->image_; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = fmt; ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, (uint32_t)layers};
		if (vkCreateImageView(device_, &ivci, nullptr, &f->view_) != VK_SUCCESS) { LogErr("fbo createView"); f->SetSize(w, h, layers); return f; }
		// Keep the pointer <-> view mapping in the log: draw logs and dumps name one or the other.
#if PPSSPP_TEMP_DIAG
		xsdk_log_write("V4X: newfbo fbo=%p view=%llx %dx%d", (void *)f, (unsigned long long)f->view_, w, h);
#endif
		// Aurora-xenon structure: colour stays in GENERAL with LOAD/STORE (the layer
		// replays in order and its barriers record nothing, so layouts change nothing,
		// and contents persist across passes the way the game expects). Clears are
		// explicit (see BindFramebufferAsRenderTarget), as in aurora's explicit clears.
		VkAttachmentDescription att{};
		att.format = fmt; att.samples = VK_SAMPLE_COUNT_1_BIT;
		att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		att.initialLayout = VK_IMAGE_LAYOUT_GENERAL; att.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
		VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_GENERAL};
		VkAttachmentDescription depthAtt{};
		VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
		VkAttachmentDescription atts[2] = { att, att };

		if (desc.z_stencil) {
			VkImageCreateInfo dici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
			dici.imageType = VK_IMAGE_TYPE_2D; dici.format = VK_FORMAT_D24_UNORM_S8_UINT; dici.extent = {(uint32_t)w, (uint32_t)h, 1};
			dici.mipLevels = 1; dici.arrayLayers = 1; dici.samples = VK_SAMPLE_COUNT_1_BIT; dici.tiling = VK_IMAGE_TILING_OPTIMAL;
			dici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; dici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			if (vkCreateImage(device_, &dici, nullptr, &f->depthImage_) == VK_SUCCESS) {
				VkMemoryRequirements dreq{}; vkGetImageMemoryRequirements(device_, f->depthImage_, &dreq);
				VkMemoryAllocateInfo dai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; dai.allocationSize = dreq.size;
				dai.memoryTypeIndex = FindMemoryType(physicalDevice_, dreq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
				if (vkAllocateMemory(device_, &dai, nullptr, &f->depthMemory_) == VK_SUCCESS) {
					vkBindImageMemory(device_, f->depthImage_, f->depthMemory_, 0);
					VkImageViewCreateInfo divci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
					divci.image = f->depthImage_; divci.viewType = VK_IMAGE_VIEW_TYPE_2D; divci.format = VK_FORMAT_D24_UNORM_S8_UINT;
					divci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
					if (vkCreateImageView(device_, &divci, nullptr, &f->depthView_) == VK_SUCCESS) {
						f->hasDepth_ = true;
					}
				}
			}
			if (!f->hasDepth_) {
				xsdk_log_write("V4X: framebuffer %dx%d depth attachment failed; color-only", w, h);
				if (f->depthView_) { vkDestroyImageView(device_, f->depthView_, nullptr); f->depthView_ = VK_NULL_HANDLE; }
				if (f->depthImage_) { vkDestroyImage(device_, f->depthImage_, nullptr); f->depthImage_ = VK_NULL_HANDLE; }
				if (f->depthMemory_) { vkFreeMemory(device_, f->depthMemory_, nullptr); f->depthMemory_ = VK_NULL_HANDLE; }
			} else {
				depthAtt.format = VK_FORMAT_D24_UNORM_S8_UINT; depthAtt.samples = VK_SAMPLE_COUNT_1_BIT;
				depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				depthAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD; depthAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
				depthAtt.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
				depthAtt.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
				atts[1] = depthAtt;
			}
		}
		VkSubpassDescription sub{}; sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sub.colorAttachmentCount = 1; sub.pColorAttachments = &ref;
		if (f->hasDepth_) sub.pDepthStencilAttachment = &depthRef;
		VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
		rpci.attachmentCount = f->hasDepth_ ? 2 : 1; rpci.pAttachments = atts; rpci.subpassCount = 1; rpci.pSubpasses = &sub;
		if (vkCreateRenderPass(device_, &rpci, nullptr, &f->renderPass_) != VK_SUCCESS) { LogErr("fbo createRenderPass"); f->SetSize(w, h, layers); return f; }
		VkImageView fbViews[2] = { f->view_, f->depthView_ };
		VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		fbci.renderPass = f->renderPass_; fbci.attachmentCount = f->hasDepth_ ? 2 : 1; fbci.pAttachments = fbViews;
		fbci.width = (uint32_t)w; fbci.height = (uint32_t)h; fbci.layers = 1;
		if (vkCreateFramebuffer(device_, &fbci, nullptr, &f->framebuffer_) != VK_SUCCESS) { LogErr("fbo createFramebuffer"); f->SetSize(w, h, layers); return f; }
		f->SetSize(w, h, layers);
		return f;
	}
	void UpdateBuffer(Buffer *buffer, const uint8_t *data, size_t offset, size_t size, UpdateBufferFlags flags) override { (void)flags; ((V4XBuffer *)buffer)->Write(data, offset, size); }
	void UpdateTextureLevels(Texture *texture, const uint8_t **data, TextureCallback initDataCallback, int numLevels) override {
		(void)numLevels;
		V4XTexture *t = (V4XTexture *)texture;
		if (data && data[0])
			UploadTextureWithCallback(t, data[0], initDataCallback, t->Width(), t->Height(), V4XTexelBytes(t->vkFormat_));
	}
	void UpdateTextureRegions(Texture *texture, int level, const TextureRegionUpdate *regions, int numRegions) override { (void)texture; (void)level; (void)regions; (void)numRegions; }

	// Begins the offscreen pass for vf with the clear values last stored by
	// BindFramebufferAsRenderTarget (loadOp is LOAD, so they are ignored on re-begin;
	// explicit clears go through Clear()). Also used to restore the pass after a
	// framebuffer blit/copy, which must be recorded outside a render pass.
	void BeginOffscreenPass(V4XFramebuffer *vf) {
		VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
		rpbi.renderPass = vf->renderPass_; rpbi.framebuffer = vf->framebuffer_;
		rpbi.renderArea.extent = {(uint32_t)vf->Width(), (uint32_t)vf->Height()};
		rpbi.clearValueCount = lastClearCount_; rpbi.pClearValues = lastClears_;
		vkCmdBeginRenderPass(cmd_, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
		renderPassActive_ = true; targetFramebuffer_ = vf;
#if PPSSPP_TEMP_DIAG || V4X_DIAG_DUMPS
		lastOffscreenFbo_ = vf;
#endif
		VkViewport vp{0, 0, (float)vf->Width(), (float)vf->Height(), 0, 1};
		VkRect2D sc{{0, 0}, {(uint32_t)vf->Width(), (uint32_t)vf->Height()}};
		vkCmdSetViewport(cmd_, 0, 1, &vp); vkCmdSetScissor(cmd_, 0, 1, &sc);
		viewport_ = vp; scissor_ = sc;
	}

	// Ends the active pass (if any), records fn(), then re-begins the same pass.
	// Blits/copies must be recorded outside a render pass; callers in
	// FramebufferManagerCommon do not rebind afterwards, so restore here.
	template <typename Fn>
	void RecordOutsidePass(Fn fn) {
		V4XFramebuffer *prevTarget = targetFramebuffer_;
		bool hadPass = renderPassActive_;
		if (hadPass) { vkCmdEndRenderPass(cmd_); renderPassActive_ = false; }
		fn();
		if (hadPass) {
			if (prevTarget) BeginOffscreenPass(prevTarget);
			else BeginSwapchainRenderPass();
		}
	}

	void CopyFramebufferImage(Framebuffer *srcfb, int level, int x, int y, int z, Framebuffer *dstfb, int dstLevel, int dstX, int dstY, int dstZ, int width, int height, int depth, Aspect aspects, const char *tag) override {
		(void)level; (void)dstLevel; (void)z; (void)dstZ; (void)depth;
		if (!inFrame_ || !srcfb || !dstfb) return;
		auto *src = (V4XFramebuffer *)srcfb;
		auto *dst = (V4XFramebuffer *)dstfb;
		if (!src->image_ || !dst->image_) return;
		if (aspects != Aspect::COLOR_BIT) return;  // Raster fallback handles depth.
#if PPSSPP_TEMP_DIAG
		xsdk_log_write("V4X: copyfb tag=%s src=%p dst=%p @%d,%d %dx%d", tag ? tag : "", (void *)src, (void *)dst, dstX, dstY, width, height);
#endif
		VkImageCopy region{};
		region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.srcOffset = { x, y, 0 };
		region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.dstOffset = { dstX, dstY, 0 };
		region.extent = { (uint32_t)width, (uint32_t)height, 1 };
		RecordOutsidePass([&]() { vkCmdCopyImage(cmd_, src->image_, VK_IMAGE_LAYOUT_GENERAL, dst->image_, VK_IMAGE_LAYOUT_GENERAL, 1, &region); });
	}
	bool BlitFramebuffer(Framebuffer *srcfb, int srcX1, int srcY1, int srcX2, int srcY2, Framebuffer *dstfb, int dstX1, int dstY1, int dstX2, int dstY2, Aspect aspects, FBBlitFilter filter, const char *tag) override {
		if (!inFrame_ || !srcfb || !dstfb) return false;
		auto *src = (V4XFramebuffer *)srcfb;
		auto *dst = (V4XFramebuffer *)dstfb;
#if PPSSPP_TEMP_DIAG
		if (aspects == Aspect::COLOR_BIT)
			xsdk_log_write("V4X: blitfb tag=%s src=%p dst=%p %d,%d-%d,%d -> %d,%d-%d,%d fmtok=%d", tag ? tag : "", (void *)src, (void *)dst, srcX1, srcY1, srcX2, srcY2, dstX1, dstY1, dstX2, dstY2, (int)(src->vkFormat_ == dst->vkFormat_));
#endif
		if (!src->image_ || !dst->image_ || src->vkFormat_ != dst->vkFormat_) return false;
		if (aspects != Aspect::COLOR_BIT) return false;
		VkImageBlit region{};
		region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.srcOffsets[0] = { srcX1, srcY1, 0 };
		region.srcOffsets[1] = { srcX2, srcY2, 1 };
		region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.dstOffsets[0] = { dstX1, dstY1, 0 };
		region.dstOffsets[1] = { dstX2, dstY2, 1 };
		VkFilter vkFilter = filter == FB_BLIT_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		RecordOutsidePass([&]() { vkCmdBlitImage(cmd_, src->image_, VK_IMAGE_LAYOUT_GENERAL, dst->image_, VK_IMAGE_LAYOUT_GENERAL, 1, &region, vkFilter); });
		return true;
	}

	void BindFramebufferAsRenderTarget(Framebuffer *fbo, const RenderPassInfo &rp, const char *tag) override {
		if (!inFrame_) { targetFramebuffer_ = (V4XFramebuffer *)fbo; return; }
#if PPSSPP_TEMP_DIAG
		diagFrameBinds_++;
#endif
		// A null framebuffer (or the primary swapchain) means "keep rendering to the swapchain".
		if (!fbo || fbo == primarySwapchain_) {
			if (targetFramebuffer_ == nullptr && renderPassActive_) return;  // already on the swapchain
			if (renderPassActive_) { vkCmdEndRenderPass(cmd_); renderPassActive_ = false; }
			targetFramebuffer_ = nullptr;
			BeginSwapchainRenderPass();
			return;
		}
		auto *vf = (V4XFramebuffer *)fbo;
		if (!vf->framebuffer_ || !vf->renderPass_ || !vf->view_) {
			xsdk_log_write("V4X: BindFramebufferAsRenderTarget: offscreen fbo %dx%d has no Vulkan resources", fbo->Width(), fbo->Height());
			targetFramebuffer_ = vf;
			return;
		}
		if (renderPassActive_) { vkCmdEndRenderPass(cmd_); renderPassActive_ = false; }
#if PPSSPP_TEMP_DIAG
		if (vf != targetFramebuffer_ && vf->Width() == 480 && vf->Height() == 272) {
			static int rtLogCount = 0;
			// TEMP-DIAG (Sonic Rivals composite): log every target switch of the dumped frames,
			// with the load/clear actions, so we can see what each pass keeps or clears.
			const bool dumpFrame = (frameCount_ % 60) == 0;
			if (dumpFrame || rtLogCount < 200000) {
				if (!dumpFrame) rtLogCount++;
				xsdk_log_write("V4X: bindrt frame=%d fbo=%p tag=%s act=%d/%d/%d col=%08x", (int)frameCount_, (void *)vf, tag ? tag : "",
					(int)rp.color, (int)rp.depth, (int)rp.stencil, rp.clearColor);
			}
		}
#endif
#if V4X_DIAG_DUMPS
		// Remember each target used this frame, for the marker dumps in EndFrame.
		if (std::find(frameTargets_.begin(), frameTargets_.end(), vf) == frameTargets_.end() && frameTargets_.size() < 4) {
			frameTargets_.push_back(vf);
		}
		// TEMP-DIAG (Sonic Rivals composite): keep the display buffers around for the
		// dumps of frames that don't bind them.
		if (vf->Width() == 480 && vf->Height() == 272) {
			auto it = std::find(recentTargets_.begin(), recentTargets_.end(), vf);
			if (it != recentTargets_.end())
				recentTargets_.erase(it);
			recentTargets_.insert(recentTargets_.begin(), vf);
			if (recentTargets_.size() > 6)
				recentTargets_.pop_back();
		}
#endif
		// PPSSPP clear color is 0xAABBGGRR (R low byte); see Uint8x4ToFloat4.
		lastClears_[0].color.float32[0] = (rp.clearColor & 0xFF) / 255.0f;
		lastClears_[0].color.float32[1] = ((rp.clearColor >> 8) & 0xFF) / 255.0f;
		lastClears_[0].color.float32[2] = ((rp.clearColor >> 16) & 0xFF) / 255.0f;
		lastClears_[0].color.float32[3] = ((rp.clearColor >> 24) & 0xFF) / 255.0f;
		lastClears_[1].depthStencil.depth = rp.clearDepth;
		lastClears_[1].depthStencil.stencil = rp.clearStencil;
		lastClearCount_ = vf->hasDepth_ ? 2 : 1;
		BeginOffscreenPass(vf);
		// The pass loads, so honour explicit clear requests here (aurora does the same).
		Aspect clearMask = Aspect::NO_BIT;
		if (rp.color == RPAction::CLEAR) clearMask |= Aspect::COLOR_BIT;
		if (vf->hasDepth_ && rp.depth == RPAction::CLEAR) clearMask |= Aspect::DEPTH_BIT;
		if (vf->hasDepth_ && rp.stencil == RPAction::CLEAR) clearMask |= Aspect::STENCIL_BIT;
		// TEMP-DIAG (flicker A/B): clearing depth every bind did not change the
		// flicker, so depth persistence is not the cause and this stays off.
		if (false && vf->hasDepth_) clearMask |= Aspect::DEPTH_BIT;
		if (clearMask != Aspect::NO_BIT) Clear(clearMask, rp.clearColor, rp.clearDepth, rp.clearStencil);
	}
	void BindFramebufferAsTexture(Framebuffer *fbo, int binding, Aspect aspect, int layer) override {
		(void)binding;
		(void)aspect;
		(void)layer;
		// PresentationCommon binds the framebuffer it just rendered into. This backend
		// has one combined-image-sampler slot, so two binds of the same source are fine.
		const VkImageView view = fbo ? ((V4XFramebuffer *)fbo)->view_ : VK_NULL_HANDLE;
#if PPSSPP_TEMP_DIAG
		xsdk_log_write("V4X: bindfbtex frame=%d fbo=%p view=%llx", (int)frameCount_, (void *)fbo, (unsigned long long)view);
#endif
		// Dump what composites read: the first few sampled framebuffers of each dumped frame.
#if V4X_DIAG_DUMPS
		if (fbo && (frameCount_ % 60) == 0) {
			if (File::Exists(Path("game:/ppsspp/dump.marker"))) {
				static int lastFrame = -1, dumpCount = 0;
				if (lastFrame != (int)frameCount_) { lastFrame = (int)frameCount_; dumpCount = 0; }
				if (dumpCount < 4) {
					char prefix[32];
					snprintf(prefix, sizeof(prefix), "smpl%d", dumpCount++);
					vkQueueWaitIdle(queue_);
					DumpSourceBmp((int)frameCount_, (V4XFramebuffer *)fbo, prefix);
				}
			}
		}
#endif
		nativeView_ = V4XValidHandle((uint64_t)view) ? view : VK_NULL_HANDLE;
#if PPSSPP_TEMP_DIAG || V4X_DIAG_DUMPS
		sourceFbo_ = fbo ? (V4XFramebuffer *)fbo : nullptr;
#endif
		boundTexture_ = nullptr;
		ApplyDescriptors();
	}
	void GetFramebufferDimensions(Framebuffer *fbo, int *w, int *h) override { if (fbo) { *w = fbo->Width(); *h = fbo->Height(); } else { *w = (int)swapW_; *h = (int)swapH_; } }

	// Backs debugger, savestate-icon and screenshot readbacks. V4X framebuffer
	// images are RGBA8 in GENERAL layout: copy to a host-visible buffer, then hand
	// the rows out with the caller's stride. Synchronous, they are debug-only paths.
	bool CopyFramebufferToMemory(Framebuffer *src, Aspect aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, ReadbackMode mode, const char *tag) override {
		if (!src || !pixels || aspect != Aspect::COLOR_BIT || format != DataFormat::R8G8B8A8_UNORM || mode != ReadbackMode::BLOCK)
			return false;
		V4XFramebuffer *fbo = (V4XFramebuffer *)src;
		// A barrier on the image while a render pass records into it would be invalid.
		if (!fbo->image_ || renderPassActive_)
			return false;
		const int fw = (int)fbo->Width(), fh = (int)fbo->Height();
		x = std::max(0, std::min(x, fw));
		y = std::max(0, std::min(y, fh));
		w = std::min(w, fw - x);
		h = std::min(h, fh - y);
		if (w <= 0 || h <= 0 || pixelStride < w)
			return false;

		const VkDeviceSize size = (VkDeviceSize)w * (VkDeviceSize)h * 4;
		VkBuffer buf = VK_NULL_HANDLE;
		VkDeviceMemory mem = VK_NULL_HANDLE;
		VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		bci.size = size;
		bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (vkCreateBuffer(device_, &bci, nullptr, &buf) != VK_SUCCESS)
			return false;
		VkMemoryRequirements mr{};
		vkGetBufferMemoryRequirements(device_, buf, &mr);
		VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
		mai.allocationSize = mr.size;
		mai.memoryTypeIndex = FindMemoryType(physicalDevice_, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		if (vkAllocateMemory(device_, &mai, nullptr, &mem) != VK_SUCCESS) {
			vkDestroyBuffer(device_, buf, nullptr);
			return false;
		}
		vkBindBufferMemory(device_, buf, mem, 0);

		VkCommandPool pool = VK_NULL_HANDLE;
		VkCommandPoolCreateInfo pci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
		pci.queueFamilyIndex = 0;
		vkCreateCommandPool(device_, &pci, nullptr, &pool);
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		VkCommandBufferAllocateInfo cbai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
		cbai.commandPool = pool;
		cbai.commandBufferCount = 1;
		vkAllocateCommandBuffers(device_, &cbai, &cmd);
		VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(cmd, &bi);
		VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = fbo->image_;
		b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy region{};
		region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.imageOffset = { x, y, 0 };
		region.imageExtent = { (uint32_t)w, (uint32_t)h, 1 };
		vkCmdCopyImageToBuffer(cmd, fbo->image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
		// The render passes expect GENERAL; leave the image as it was found.
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		vkEndCommandBuffer(cmd);
		VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
		si.commandBufferCount = 1;
		si.pCommandBuffers = &cmd;
		vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
		vkQueueWaitIdle(queue_);

		bool ok = false;
		void *data = nullptr;
		if (vkMapMemory(device_, mem, 0, size, 0, &data) == VK_SUCCESS && data) {
			// The V4X framebuffer images are BGRA; the caller asked for RGBA.
			const bool swapRB = fbo->vkFormat_ == VK_FORMAT_B8G8R8A8_UNORM;
			for (int row = 0; row < h; row++) {
				const u8 *srcRow = (const u8 *)data + (size_t)row * (size_t)w * 4;
				u8 *dstRow = (u8 *)pixels + (size_t)row * (size_t)pixelStride * 4;
				if (swapRB) {
					for (int px = 0; px < w; px++) {
						dstRow[px * 4 + 0] = srcRow[px * 4 + 2];
						dstRow[px * 4 + 1] = srcRow[px * 4 + 1];
						dstRow[px * 4 + 2] = srcRow[px * 4 + 0];
						dstRow[px * 4 + 3] = srcRow[px * 4 + 3];
					}
				} else {
					std::memcpy(dstRow, srcRow, (size_t)w * 4);
				}
			}
			vkUnmapMemory(device_, mem);
			ok = true;
		}
		vkFreeCommandBuffers(device_, pool, 1, &cmd);
		vkDestroyCommandPool(device_, pool, nullptr);
		vkFreeMemory(device_, mem, nullptr);
		vkDestroyBuffer(device_, buf, nullptr);
		xsdk_log_write("V4X: readback %s %dx%d at %d,%d -> %s", tag ? tag : "?", w, h, x, y, ok ? "ok" : "failed");
		return ok;
	}

	void SetScissorRect(int left, int top, int width, int height) override { scissor_.offset = {left, top}; scissor_.extent = {(uint32_t)width, (uint32_t)height}; if (inFrame_) vkCmdSetScissor(cmd_, 0, 1, &scissor_); }
	void SetViewport(const Viewport &viewport) override { viewport_.x = viewport.TopLeftX; viewport_.y = viewport.TopLeftY; viewport_.width = viewport.Width; viewport_.height = viewport.Height; viewport_.minDepth = viewport.MinDepth; viewport_.maxDepth = viewport.MaxDepth; if (inFrame_) vkCmdSetViewport(cmd_, 0, 1, &viewport_); }
	void SetBlendFactor(float color[4]) override {
		memcpy(blendFactor_, color, sizeof(blendFactor_));
		if (inFrame_) vkCmdSetBlendConstants(cmd_, blendFactor_);
	}
	void SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask) override {
		stencilRef_ = refValue;
		stencilWriteMask_ = writeMask;
		stencilCompareMask_ = compareMask;
		if (inFrame_) {
			vkCmdSetStencilReference(cmd_, VK_STENCIL_FACE_FRONT_AND_BACK, stencilRef_);
			vkCmdSetStencilWriteMask(cmd_, VK_STENCIL_FACE_FRONT_AND_BACK, stencilWriteMask_);
			vkCmdSetStencilCompareMask(cmd_, VK_STENCIL_FACE_FRONT_AND_BACK, stencilCompareMask_);
		}
	}
	void BindSamplerStates(int start, int count, SamplerState **state) override {
		if (start == 0 && count > 0) {
			boundSampler_ = (V4XSamplerState *)state[0];
			ApplyDescriptors();
		}
	}
	void BindTextures(int start, int count, Texture **textures, TextureBindFlags flags) override {
		(void)flags;
		if (count <= 0) return;
		if (start == 1) {
			boundTexture1_ = (V4XTexture *)textures[0];
			ApplyDescriptors();
			return;
		}
		if (start != 0) return;
		boundTexture_ = (V4XTexture *)textures[0];
		nativeView_ = VK_NULL_HANDLE;
		// TEMP-DIAG (input bring-up): raw view handle of each bound texture.
#if PPSSPP_TEMP_DIAG
		if (boundTexture_) {
			static std::vector<unsigned long long> diagBound;
			const unsigned long long diagRaw = (unsigned long long)boundTexture_->view_;
			if (std::find(diagBound.begin(), diagBound.end(), diagRaw) == diagBound.end() && diagBound.size() < 24) {
				diagBound.push_back(diagRaw);
				xsdk_log_write("V4XUI: bound tag=%s view=%llx valid=%d %dx%d", boundTexture_->tag_.c_str(), diagRaw,
					(int)V4XValidHandle(diagRaw), boundTexture_->Width(), boundTexture_->Height());
			}
		}
#endif
		ApplyDescriptors();
	}
	void BindVertexBuffer(Buffer *vertexBuffer, int offset) override { boundVB_ = (V4XBuffer *)vertexBuffer; boundVBOffset_ = (VkDeviceSize)offset; }
	void BindLitBuffer(Buffer *buffer, int offset) override { boundLitVB_ = (V4XBuffer *)buffer; boundLitOffset_ = (VkDeviceSize)offset; }
	void BindIndexBuffer(Buffer *indexBuffer, int offset) override { boundIB_ = (V4XBuffer *)indexBuffer; boundIBOffset_ = (VkDeviceSize)offset; }
	void BindNativeTexture(int sampler, void *nativeTexture) override {
		(void)sampler;
		// Vulkan: nativeTexture is a VkImageView. Bind it at binding 0 of the current pipeline.
		nativeView_ = (nativeTexture != nullptr && V4XValidHandle((uint64_t)nativeTexture)) ? (VkImageView)nativeTexture : VK_NULL_HANDLE;
		boundTexture_ = nullptr;
		ApplyDescriptors();
	}
	void UpdateDynamicUniformBuffer(const void *ub, size_t size) override {
		if (!ub || size == 0) return;
#if PPSSPP_TEMP_DIAG
		if (size > (16u << 20)) xsdk_log_write("V4X: dynamicUBO %u bytes", (unsigned)size);
#endif
		size_t offset = 0;
		V4XBuffer *arena = nullptr;
		if (!AllocDynamicUniforms(size, &offset, &arena)) return;
		arena->Write((const uint8_t *)ub, offset, size);
		dynamicUBOCurrentOffset_ = offset;
		if (size > dynamicUBORange_) dynamicUBORange_ = size;
		if (curPipeline_ && curPipeline_->hasUBO_ && curPipeline_->descSet_) {
			UpdateUBODescriptor(curPipeline_);
			if (inFrame_) {
				VkDescriptorSet s = curPipeline_->curSet_ ? curPipeline_->curSet_ : curPipeline_->descSet_;
				const uint32_t dynamicOffset = (uint32_t)dynamicUBOCurrentOffset_;
				vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, curPipeline_->layout_, 0, 1, &s, 1, &dynamicOffset);
			}
		}
	}
	void Invalidate(InvalidationFlags flags) override {
		(void)flags;
		// PresentationCommon invalidates after every copy; the game's previous texture
		// must not be sampled by the next presentation draw. nativeView_ stays: the
		// texture cache binds it right before the draw that needs it and invalidates
		// at the end of its setup (ApplyTextureFramebuffer), so clearing it here made
		// those draws sample the null image. It is cleared at frame start instead,
		// and every real bind replaces it.
		boundTexture_ = nullptr;
		boundTexture1_ = nullptr;
		boundSampler_ = nullptr;
	}

	VkSampler GetDefaultSampler() {
		if (!defaultSampler_) {
			VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
			sci.magFilter = VK_FILTER_NEAREST; sci.minFilter = VK_FILTER_NEAREST; sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
			sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			vkCreateSampler(device_, &sci, nullptr, &defaultSampler_);
		}
		return defaultSampler_;
	}
	// Uniform blocks are read when the frame executes, like vertex data in UpAlloc:
	// every update gets its own slice, so a later UI/game draw cannot overwrite the
	// uniforms an earlier draw still needs at replay.
	bool AllocDynamicUniforms(size_t size, size_t *offset, V4XBuffer **buf) {
		const size_t kAlign = 256;
		if (size > (16u << 20)) {
			xsdk_log_write("V4X: dynamic UBO rejected %u bytes", (unsigned)size);
			return false;
		}
		const size_t off = (dynamicUBOCursor_ + (kAlign - 1)) & ~(kAlign - 1);
		if (dynamicUBO_ && dynamicUBO_->valid_ && off + size <= dynamicUBO_->size_) {
			*buf = dynamicUBO_;
			*offset = off;
			dynamicUBOCursor_ = off + size;
			return true;
		}
		const size_t used = dynamicUBOCursor_;
		size_t cap = std::max(off + size, dynamicUBO_ ? dynamicUBO_->size_ * 2 : (size_t)(64u << 10));
		if (cap < (size_t)(64u << 10)) cap = 64u << 10;
		V4XBuffer *next = new V4XBuffer(device_, physicalDevice_, cap, UNIFORM);
		if (!next->valid_) {
			delete next;
			xsdk_log_write("V4X: dynamic UBO arena alloc failed %u bytes", (unsigned)cap);
			return false;
		}
		if (dynamicUBO_ && dynamicUBO_->mapped_ && used > 0) {
			memcpy(next->mapped_, dynamicUBO_->mapped_, used);
			dynamicUBOExtraBuffers_.push_back(dynamicUBO_);
		} else {
			delete dynamicUBO_;
		}
		dynamicUBO_ = next;
		*buf = next;
		*offset = off;
		dynamicUBOCursor_ = off + size;
		return true;
	}
	void UpdateUBODescriptor(V4XPipeline *p) {
		if (!p || !p->hasUBO_ || !p->descSet_ || !dynamicUBO_ || !dynamicUBO_->buffer_) return;
		uint32_t binding = V4XFindBinding(p->bindings_, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
		if (binding == V4X_INVALID_BINDING) return;
		VkDescriptorBufferInfo dbi{}; dbi.buffer = dynamicUBO_->buffer_; dbi.offset = 0; dbi.range = dynamicUBORange_ > 0 ? dynamicUBORange_ : dynamicUBO_->size_;
		VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		w.dstSet = p->curSet_ ? p->curSet_ : p->descSet_; w.dstBinding = binding; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w.pBufferInfo = &dbi;
		vkUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
	}

	// One descriptor set per (view, sampler) for this pipeline; falls back to
	// the pipeline's shared set when the per-texture pool is exhausted.
	VkDescriptorSet ResolveTextureSet(V4XPipeline *p, const V4XPipeline::TextureSetKey &key) {
		for (size_t i = 0; i < p->textureSetKeys_.size(); i++) {
			if (p->textureSetKeys_[i] == key) {
				return p->textureSets_[i];
			}
		}
		if (p->textureSets_.size() >= 256) {
			return p->descSet_;
		}
		VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		dsai.descriptorPool = p->descPool_; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &p->descSetLayout_;
		VkDescriptorSet set = VK_NULL_HANDLE;
		if (vkAllocateDescriptorSets(device_, &dsai, &set) != VK_SUCCESS || !set) {
			return p->descSet_;
		}
		p->textureSetKeys_.push_back(key);
		p->textureSets_.push_back(set);
		return set;
	}
	void BindGameDescriptorSet(uint64_t descriptorSet, const uint32_t *dynamicOffsets, uint32_t dynamicOffsetCount) override {
		if (!inFrame_ || !curPipeline_ || !curPipeline_->useExternalDescriptors_ || !descriptorSet) {
#if PPSSPP_TEMP_DIAG
			// TEMP-DIAG (Sonic Rivals composite): a game draw whose descriptor set is
			// refused because another pipeline is bound. First few per dump frame.
			static int skipFrame = -1, skipCount = 0;
			if ((frameCount_ % 60) == 0) {
				if (skipFrame != (int)frameCount_) { skipFrame = (int)frameCount_; skipCount = 0; }
				if (skipCount < 6) {
					skipCount++;
					xsdk_log_write("V4X: bindgame skipped frame=%d pipe=%p ext=%d ds=%llx", (int)frameCount_,
						(void *)curPipeline_, curPipeline_ ? (int)curPipeline_->useExternalDescriptors_ : -1,
						(unsigned long long)descriptorSet);
				}
			}
#endif
			return;
		}
		VkDescriptorSet ds = (VkDescriptorSet)descriptorSet;
		vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, curPipeline_->layout_, 0, 1, &ds, dynamicOffsetCount, dynamicOffsets);
	}
	void *CreateGameUBO(uint32_t size) override {
#if PPSSPP_TEMP_DIAG
		if (size > (16u << 20)) xsdk_log_write("V4X: CreateGameUBO %u bytes", (unsigned)size);
#endif
		if (!initialized_) InitVulkan();
		auto *ubo = new V4XBuffer(device_, physicalDevice_, size, UNIFORM);
		gameUBOs_.push_back(ubo);
		return ubo;
	}
	uint64_t GetGameUBOBuffer(void *ubo) override {
		return ubo ? (uint64_t)((V4XBuffer *)ubo)->buffer_ : 0;
	}
	void WriteGameUBO(void *ubo, uint32_t offset, const void *data, size_t size) override {
		if (ubo) ((V4XBuffer *)ubo)->Write((const uint8_t *)data, offset, size);
	}
	void ApplyDescriptors() {
		if (!inFrame_ || !curPipeline_ || !curPipeline_->descSet_ || curPipeline_->useExternalDescriptors_) return;
		int wrote = 0;
		VkWriteDescriptorSet writes[3]{};
		VkDescriptorImageInfo diis[2]{};
		VkDescriptorBufferInfo dbi{};
		VkSampler samp = VK_NULL_HANDLE;
		VkBuffer ubo = VK_NULL_HANDLE;
		VkDeviceSize uboRange = 0;
		VkDescriptorSet set = curPipeline_->descSet_;
		if (curPipeline_->hasTexture_) {
			// Sampler bindings in ascending order: the first is the main texture, the second
			// the palette of a depal shader.
			VkImageView views[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
			// Native (framebuffer) binds win because BindTextures clears them. Only
			// accept pointer-looking handles: a deleted texture's view field can be a
			// small integer, which the layer would dereference.
			if (V4XValidHandle((uint64_t)nativeView_)) views[0] = nativeView_;
			else if (boundTexture_ && V4XValidHandle((uint64_t)boundTexture_->view_)) views[0] = boundTexture_->view_;
			if (boundTexture1_ && V4XValidHandle((uint64_t)boundTexture1_->view_)) views[1] = boundTexture1_->view_;
			samp = (boundSampler_ && V4XValidHandle((uint64_t)boundSampler_->sampler_)) ? boundSampler_->sampler_ : GetDefaultSampler();
			if (!V4XValidHandle((uint64_t)samp)) samp = GetDefaultSampler();
			if (V4XValidHandle((uint64_t)nullImageView_)) {
				set = ResolveTextureSet(curPipeline_, V4XPipeline::TextureSetKey{ views[0], samp, views[1] });
				int slot = 0;
				for (const auto &b : curPipeline_->bindings_) {
					if (b.descriptorType != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) continue;
					// A pipeline that needs a sampler must always get a real view; fall back to the 1x1 null image.
					VkImageView view = V4XValidHandle((uint64_t)views[slot]) ? views[slot] : nullImageView_;
					// Offscreen framebuffers stay in GENERAL (their render pass never transitions), so a
					// framebuffer sampled as a texture must say so; regular textures are SHADER_READ_ONLY.
					diis[slot].imageLayout = (view == nativeView_ && view != VK_NULL_HANDLE) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					diis[slot].imageView = view; diis[slot].sampler = samp;
					writes[wrote] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
					writes[wrote].dstSet = set; writes[wrote].dstBinding = b.binding; writes[wrote].descriptorCount = 1;
					writes[wrote].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[wrote].pImageInfo = &diis[slot];
					wrote++;
					if (++slot >= 2) break;
				}
			}
		}
		if (curPipeline_->hasUBO_ && dynamicUBO_ && dynamicUBO_->buffer_) {
			uint32_t binding = V4XFindBinding(curPipeline_->bindings_, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
			if (binding != V4X_INVALID_BINDING) {
				ubo = dynamicUBO_->buffer_;
				uboRange = dynamicUBORange_ > 0 ? dynamicUBORange_ : dynamicUBO_->size_;
				dbi.buffer = ubo; dbi.offset = 0; dbi.range = uboRange;
				writes[wrote] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
				writes[wrote].dstSet = set; writes[wrote].dstBinding = binding; writes[wrote].descriptorCount = 1;
				writes[wrote].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; writes[wrote].pBufferInfo = &dbi;
				wrote++;
			}
		}
		if (wrote > 0) vkUpdateDescriptorSets(device_, (uint32_t)wrote, writes, 0, nullptr);
		curPipeline_->curSet_ = set;
		const uint32_t dynamicOffset = (uint32_t)dynamicUBOCurrentOffset_;
		vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, curPipeline_->layout_, 0, 1, &set, 1, &dynamicOffset);
	}
	void BindPipeline(Pipeline *pipeline) override {
		curPipeline_ = (V4XPipeline *)pipeline;
		if (inFrame_ && curPipeline_ && curPipeline_->pipeline_) { vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, curPipeline_->pipeline_); ApplyDescriptors(); }
	}
	Pipeline *GetCurrentPipeline() const override { return curPipeline_; }

	void BindVertexBuffersForDraw() {
		if (!boundVB_ || !boundVB_->buffer_) return;
		if (boundLitVB_ && boundLitVB_->buffer_) {
			VkBuffer bufs[2] = { boundVB_->buffer_, boundLitVB_->buffer_ };
			VkDeviceSize offs[2] = { boundVBOffset_, boundLitOffset_ };
			vkCmdBindVertexBuffers(cmd_, 0, 2, bufs, offs);
		} else {
			vkCmdBindVertexBuffers(cmd_, 0, 1, &boundVB_->buffer_, &boundVBOffset_);
		}
	}
	void Draw(int vertexCount, int offset) override {
		if (!inFrame_ || !curPipeline_ || !renderPassActive_) return;
#if PPSSPP_TEMP_DIAG
		DiagCountDraw(false);
		diagFrameDraws_++; diagDrawsSinceClear_++;
#endif
		BindVertexBuffersForDraw();
		vkCmdDraw(cmd_, vertexCount, 1, offset, 0);
	}
	void DrawIndexed(int vertexCount, int offset) override {
		if (!inFrame_ || !curPipeline_ || !renderPassActive_) return;
#if PPSSPP_TEMP_DIAG
		DiagCountDraw(false);
		diagFrameDraws_++; diagDrawsSinceClear_++;
#endif
		BindVertexBuffersForDraw();
		if (boundIB_ && boundIB_->buffer_) vkCmdBindIndexBuffer(cmd_, boundIB_->buffer_, boundIBOffset_, VK_INDEX_TYPE_UINT16);
		vkCmdDrawIndexed(cmd_, vertexCount, 1, offset, 0, 0);
	}
	// UP draws are replayed by address: the layer records the guest address of the
	// vertex buffer and the GPU reads it when the frame executes, so a draw's data
	// must stay put for the rest of the frame. Give each draw its own slice, and
	// keep a buffer that got replaced by a bigger one alive until the frame is done.
	// Normal UP draws use at most a few MB. A bogus vertex/index count must not be
	// turned into a gigabyte-sized allocation (the console only has 512 MB total).
	bool UpAlloc(size_t sz, V4XBuffer **buf, VkDeviceSize *offset) {
		if (sz > (64u << 20)) {
			xsdk_log_write("V4X: UpAlloc rejected %u bytes", (unsigned)sz);
			return false;
		}
		const size_t kAlign = 256;
		size_t off = (upBufferOffset_ + (kAlign - 1)) & ~(kAlign - 1);
		if (upBuffer_ && off + sz <= upBuffer_->size_) {
			*buf = upBuffer_;
			*offset = (VkDeviceSize)off;
			upBufferOffset_ = off + sz;
			return true;
		}
		size_t cap = std::max(sz, upBuffer_ ? upBuffer_->size_ * 2 : (size_t)(1u << 20));
		V4XBuffer *next = new V4XBuffer(device_, physicalDevice_, cap, VERTEXDATA | INDEXDATA);
		if (!next->valid_) {
			delete next;
			return false;
		}
		if (upBuffer_)
			upExtraBuffers_.push_back(upBuffer_);
		upBuffer_ = next;
		*buf = next;
		*offset = 0;
		upBufferOffset_ = sz;
		return true;
	}
	void UpReset() {
		// Called once the previous frame's submission has finished.
		for (V4XBuffer *b : upExtraBuffers_)
			delete b;
		upExtraBuffers_.clear();
		upBufferOffset_ = 0;
		for (V4XBuffer *b : dynamicUBOExtraBuffers_)
			delete b;
		dynamicUBOExtraBuffers_.clear();
		dynamicUBOCursor_ = 0;
		dynamicUBOCurrentOffset_ = 0;
	}
	// TEMP-DIAG (UI menu rendering): dump the draw list of the frame before the swap dump,
	// to correlate the presented image with the vertices the UI actually submits.
#if PPSSPP_TEMP_DIAG
	int diagDrawLogCount_ = 0;
	void DiagDrawLog(const void *vdata, int vertexCount) {
		if (frameCount_ != 599 && frameCount_ != 600) return;
		if (diagDrawLogCount_ >= 300 || vertexCount <= 0) return;
		const int stride = curPipeline_->vertexStride_;
		const uint8_t *p = (const uint8_t *)vdata;
		float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f, minu = 1e9f, maxu = -1e9f, minv = 1e9f, maxv = -1e9f;
		for (int i = 0; i < vertexCount; i++) {
			float x, y, u, v;
			memcpy(&x, p + (size_t)i * stride + 0, 4);
			memcpy(&y, p + (size_t)i * stride + 4, 4);
			memcpy(&u, p + (size_t)i * stride + 12, 4);
			memcpy(&v, p + (size_t)i * stride + 16, 4);
			if (x < minx) minx = x; if (x > maxx) maxx = x;
			if (y < miny) miny = y; if (y > maxy) maxy = y;
			if (u < minu) minu = u; if (u > maxu) maxu = u;
			if (v < minv) minv = v; if (v > maxv) maxv = v;
		}
		uint32_t c0 = 0; memcpy(&c0, p + 20, 4);
		diagDrawLogCount_++;
		xsdk_log_write("V4XUI: draw f=%d pipe=%s tex=%s n=%d xy=(%.1f,%.1f)-(%.1f,%.1f) uv=(%.4f,%.4f)-(%.4f,%.4f) c0=%08x sc=%d,%d %dx%d",
			(int)frameCount_, curPipeline_->hasTexture_ ? "tex" : "color", boundTexture_ ? boundTexture_->tag_.c_str() : "-",
			vertexCount, minx, miny, maxx, maxy, minu, minv, maxu, maxv, c0,
			(int)scissor_.offset.x, (int)scissor_.offset.y, (int)scissor_.extent.width, (int)scissor_.extent.height);
	}
#endif
	void DrawUP(const void *vdata, int vertexCount) override {
		if (!inFrame_ || !curPipeline_ || curPipeline_->vertexStride_ <= 0 || !renderPassActive_) return;
#if PPSSPP_TEMP_DIAG
		DiagCountDraw(true);
#endif
		size_t sz = (size_t)vertexCount * (size_t)curPipeline_->vertexStride_;
#if PPSSPP_TEMP_DIAG
		if (sz > (16u << 20)) xsdk_log_write("V4X: DrawUP count=%d stride=%d sz=%u", vertexCount, curPipeline_->vertexStride_, (unsigned)sz);
#endif
		V4XBuffer *buf = nullptr;
		VkDeviceSize off = 0;
		if (!UpAlloc(sz, &buf, &off)) return;
#if PPSSPP_TEMP_DIAG
		DiagDrawLog(vdata, vertexCount);
#endif
		buf->Write((const uint8_t *)vdata, (size_t)off, sz);
		vkCmdBindVertexBuffers(cmd_, 0, 1, &buf->buffer_, &off);
#if PPSSPP_TEMP_DIAG
		diagFrameDraws_++; diagDrawsSinceClear_++;
#endif
		vkCmdDraw(cmd_, vertexCount, 1, 0, 0);
	}
	void DrawIndexedUP(const void *vdata, int vertexCount, const void *idata, int indexCount) override {
		if (!inFrame_ || !curPipeline_ || curPipeline_->vertexStride_ <= 0 || indexCount <= 0 || !renderPassActive_) return;
#if PPSSPP_TEMP_DIAG
		DiagCountDraw(true);
#endif
		size_t vsz = (size_t)vertexCount * (size_t)curPipeline_->vertexStride_;
		size_t isz = (size_t)indexCount * sizeof(uint16_t);
#if PPSSPP_TEMP_DIAG
		if (vsz + isz > (16u << 20)) xsdk_log_write("V4X: DrawIndexedUP count=%d index=%d stride=%d vsz=%u", vertexCount, indexCount, curPipeline_->vertexStride_, (unsigned)vsz);
#endif
		V4XBuffer *buf = nullptr;
		VkDeviceSize off = 0;
		if (!UpAlloc(vsz + isz, &buf, &off)) return;
		buf->Write((const uint8_t *)vdata, (size_t)off, vsz);
		if (isz) buf->Write((const uint8_t *)idata, (size_t)off + vsz, isz);
		VkDeviceSize voff = off;
		vkCmdBindVertexBuffers(cmd_, 0, 1, &buf->buffer_, &voff);
		if (isz) {
			VkDeviceSize ioff = off + (VkDeviceSize)vsz;
			vkCmdBindIndexBuffer(cmd_, buf->buffer_, ioff, VK_INDEX_TYPE_UINT16);
		}
#if PPSSPP_TEMP_DIAG
		diagFrameDraws_++; diagDrawsSinceClear_++;
#endif
		vkCmdDrawIndexed(cmd_, indexCount, 1, 0, 0, 0);
	}
	void DrawIndexedClippedBatchUP(const void *vdata, int vertexCount, const void *idata, int indexCount, Slice<ClippedDraw> draws, const void *dynUniforms, size_t size) override {
		if (!inFrame_ || draws.is_empty() || !renderPassActive_) return;
#if PPSSPP_TEMP_DIAG
		DiagCountDraw(true);
#endif
		V4XPipeline *firstPipe = (V4XPipeline *)draws[0].pipeline;
		int stride = (firstPipe && firstPipe->vertexStride_ > 0) ? firstPipe->vertexStride_
			: ((curPipeline_ && curPipeline_->vertexStride_ > 0) ? curPipeline_->vertexStride_ : 0);
		if (stride <= 0) { xsdk_log_write("V4X: DrawIndexedClippedBatchUP: no input layout stride"); return; }
		size_t vsz = (size_t)vertexCount * (size_t)stride;
		size_t isz = (size_t)indexCount * sizeof(uint16_t);
#if PPSSPP_TEMP_DIAG
		if (vsz + isz > (16u << 20)) xsdk_log_write("V4X: DrawIndexedClippedBatchUP count=%d index=%d stride=%d vsz=%u isz=%u", vertexCount, indexCount, stride, (unsigned)vsz, (unsigned)isz);
#endif
		V4XBuffer *buf = nullptr;
		VkDeviceSize off = 0;
		if (!UpAlloc(vsz + isz, &buf, &off)) return;
		buf->Write((const uint8_t *)vdata, (size_t)off, vsz);
		if (isz) buf->Write((const uint8_t *)idata, (size_t)off + vsz, isz);
		VkDeviceSize voff = off;
		vkCmdBindVertexBuffers(cmd_, 0, 1, &buf->buffer_, &voff);
		if (isz) {
			VkDeviceSize ioff = off + (VkDeviceSize)vsz;
			vkCmdBindIndexBuffer(cmd_, buf->buffer_, ioff, VK_INDEX_TYPE_UINT16);
		}
		if (dynUniforms && size) {
#if PPSSPP_TEMP_DIAG
			if (size > (16u << 20)) xsdk_log_write("V4X: DrawUP dynUniforms %u bytes", (unsigned)size);
#endif
			size_t uboOffset = 0;
			V4XBuffer *arena = nullptr;
			if (AllocDynamicUniforms(size, &uboOffset, &arena)) {
				arena->Write((const uint8_t *)dynUniforms, uboOffset, size);
				dynamicUBOCurrentOffset_ = uboOffset;
				if (size > dynamicUBORange_) dynamicUBORange_ = size;
			}
		}
		for (const ClippedDraw &d : draws) {
			if (!d.pipeline) continue;
			// Resolve this draw's texture/sampler before binding the pipeline (BindPipeline applies descriptors).
			nativeView_ = VK_NULL_HANDLE; boundTexture_ = nullptr; boundTexture1_ = nullptr; boundSampler_ = nullptr;
			if (d.bindTexture) boundTexture_ = (V4XTexture *)d.bindTexture;
			if (d.bindNativeTexture && V4XValidHandle((uint64_t)d.bindNativeTexture)) nativeView_ = (VkImageView)d.bindNativeTexture;
			if (d.samplerState) boundSampler_ = (V4XSamplerState *)d.samplerState;
			BindPipeline(d.pipeline);
			if (curPipeline_ && curPipeline_->hasUBO_ && dynamicUBO_ && dynamicUBO_->buffer_) {
				UpdateUBODescriptor(curPipeline_);
				VkDescriptorSet s = curPipeline_->curSet_ ? curPipeline_->curSet_ : curPipeline_->descSet_;
				const uint32_t dynamicOffset = (uint32_t)dynamicUBOCurrentOffset_;
				vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, curPipeline_->layout_, 0, 1, &s, 1, &dynamicOffset);
			}
			VkRect2D sc{{d.clipx, d.clipy}, {(uint32_t)d.clipw, (uint32_t)d.cliph}};
			vkCmdSetScissor(cmd_, 0, 1, &sc);
#if PPSSPP_TEMP_DIAG
			diagFrameDraws_++; diagDrawsSinceClear_++;
#endif
			vkCmdDrawIndexed(cmd_, d.indexCount, 1, d.indexOffset, 0, 0);
		}
	}

	void BeginSwapchainRenderPass() {
		// Clear the display buffer only on the first pass of the frame; later passes
		// (HUD after a scene composite, etc.) load what was already drawn.
		const bool clear = !swapCleared_;
		swapCleared_ = true;
		VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
		rpbi.renderPass = clear ? renderPass_ : renderPassLoad_;
		rpbi.framebuffer = clear ? swapFramebuffers_[curImageIndex_] : swapFramebuffersLoad_[curImageIndex_];
		rpbi.renderArea.extent = {swapW_, swapH_};
		if (clear) { rpbi.clearValueCount = 1; rpbi.pClearValues = &swapClear_; }
		vkCmdBeginRenderPass(cmd_, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
		renderPassActive_ = true;
		VkViewport vp{0, 0, (float)swapW_, (float)swapH_, 0, 1}; VkRect2D sc{{0,0},{swapW_,swapH_}};
		vkCmdSetViewport(cmd_, 0, 1, &vp); vkCmdSetScissor(cmd_, 0, 1, &sc);
		viewport_ = vp; scissor_ = sc;
	}
	// Called at the start of a frame to begin recording, and again just before the game's
	// output is copied, to switch from its offscreen passes to the swapchain. The command
	// buffer and the acquired image carry over between the two calls.
	void BeginFrame(DebugFlags debugFlags) override {
		(void)debugFlags;
		if (!initialized_ && !InitVulkan()) return;
		if (!recording_) {
			// Begin a new frame. No render pass is opened here; the game renders into its own
			// framebuffers first. BeginFrame is called again just before the output copy to
			// open the swapchain pass that gets presented. Acquiring/beginning recording
			// happens once per frame here.
			// NOTE: two frames in flight were tried and reverted: the layer's
			// replay tracks eDRAM tile contents in software and assumes the
			// previous submission finished, so overlapping submissions tear
			// at tile boundaries. The fence wait below stays per-frame.
			// Acquire first: it blocks until a buffer leaves the screen, during
			// which the previous frame's GPU work finishes, so the fence wait
			// after it is usually short. (Was fence-then-acquire, serialising both.)
			double _tw = time_now_d();
			VkResult r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, VK_NULL_HANDLE, VK_NULL_HANDLE, &curImageIndex_);
			double _ta = time_now_d();
			if (r != VK_SUCCESS) { xsdk_log_write("V4X: vkAcquireNextImageKHR %d", (int)r); return; }
			vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
			RetirePendingUploads(false);
			UpReset();
			vkResetFences(device_, 1, &fence_);
			double _tr = time_now_d();
			haveImage_ = true;
			vkResetCommandBuffer(cmd_, 0);
			double _te = time_now_d();
			diagBeginAcquire_ += _ta - _tw;
			diagBeginWait_ += _tr - _ta;
			diagBeginReset_ += _te - _tr;
			diagFrameStart_ = _te;
			VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(cmd_, &bi);
			recording_ = true;
			swapCleared_ = false;
#if V4X_DIAG_DUMPS
			frameTargets_.clear();
#endif
			// A framebuffer view bound last frame must not leak into this one.
			nativeView_ = VK_NULL_HANDLE;
			inFrame_ = true;
#if PPSSPP_TEMP_DIAG
			diagDrawLogCount_ = 0;
#endif
			targetFramebuffer_ = nullptr;
			swapClear_.color.float32[0] = 0.0f;
			swapClear_.color.float32[1] = 0.0f;
			swapClear_.color.float32[2] = 0.0f;
			swapClear_.color.float32[3] = 1.0f;
			return;
		}
		// Second call in the same frame: finish any offscreen passes and open the swapchain
		// pass, so the output copy below lands in the image that is presented.
		if (renderPassActive_) { vkCmdEndRenderPass(cmd_); renderPassActive_ = false; }
		targetFramebuffer_ = nullptr;
		BeginSwapchainRenderPass();
		inFrame_ = true;
	}
	void EndFrame() override {
		if (!inFrame_ || !recording_) return;
		if (renderPassActive_) { vkCmdEndRenderPass(cmd_); renderPassActive_ = false; }
		vkEndCommandBuffer(cmd_);
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd_;
		const double _ts = time_now_d();
		vkQueueSubmit(queue_, 1, &si, fence_);
		// Lightweight frame-time summary: recording and submit time against
		// the waits, so growth shows up as CPU or GPU side.
		const double _now = time_now_d();
		diagSubmit_ += _now - _ts;
		diagRecord_ += _ts - diagFrameStart_;
		if (diagTimingFrames_ == 0) {
			diagTimingStart_ = _now;
		}
		diagTimingFrames_++;
		if (diagTimingFrames_ >= 60) {
			const double elapsed = _now - diagTimingStart_;
			const double fps = elapsed > 0.0 ? (diagTimingFrames_ - 1) / elapsed : 0.0;
			xsdk_log_write("PERF frame=%d fps=%.2f acq=%.2f wait=%.2f reset=%.2f rec=%.2f sub=%.2f ms",
				(int)frameCount_, fps, diagBeginAcquire_ * 1000.0 / diagTimingFrames_, diagBeginWait_ * 1000.0 / diagTimingFrames_,
				diagBeginReset_ * 1000.0 / diagTimingFrames_, diagRecord_ * 1000.0 / diagTimingFrames_, diagSubmit_ * 1000.0 / diagTimingFrames_);
			// Where rec went: emulation (CPU + GE processing + Flush), present/copy,
			// UI, and the rest (input, screen update, submit).
			{
				const double frames = (double)diagTimingFrames_;
				const V4XProfile::FrameCounters &pc = V4XProfile::g_frame;
				const double timedMs = pc.emuMs + pc.presentMs + pc.copyMs + pc.uiMs;
				xsdk_log_write("PERF recsplit emu=%.2f present=%.2f copy=%.2f ui=%.2f rest=%.2f ms",
					pc.emuMs / frames, pc.presentMs / frames, pc.copyMs / frames, pc.uiMs / frames,
					(diagRecord_ * 1000.0 - timedMs) / frames);
				// Inside emu: the CPU core (JIT/interpreter/HLE, minus GE) against GE processing.
				// ProcessDLQueue is timed itself, since sceGe HLE calls it from inside the CPU run.
				xsdk_log_write("PERF loopsplit cpu=%.2f ge=%.2f rest=%.2f ms",
					(pc.cpuMs - pc.geMs) / frames, pc.geMs / frames, (pc.emuMs - pc.cpuMs) / frames);
				// What the GE ran, by command: the fast run loop times each executed command.
				{
					constexpr int NUM_TOP = 5;
					int topCmd[NUM_TOP] = {};
					double topMs[NUM_TOP] = {};
					double timedMs = 0.0;
					for (int i = 0; i < 256; i++) {
						const double ms = V4XProfile::g_geCmdMs[i];
						timedMs += ms;
						if (ms <= 0.0)
							continue;
						for (int slot = 0; slot < NUM_TOP; slot++) {
							if (ms > topMs[slot]) {
								for (int k = NUM_TOP - 1; k > slot; k--) {
									topMs[k] = topMs[k - 1];
									topCmd[k] = topCmd[k - 1];
								}
								topMs[slot] = ms;
								topCmd[slot] = i;
								break;
							}
						}
					}
					xsdk_log_write("PERF gecmd timed=%.2f of ge=%.2f ms", timedMs / frames, pc.geMs / frames);
					for (int slot = 0; slot < NUM_TOP && topMs[slot] > 0.0; slot++) {
						xsdk_log_write("PERF gecmd %02X: %.2f ms, %u cmds", topCmd[slot], topMs[slot] / frames, V4XProfile::g_geCmdCount[topCmd[slot]]);
					}
				}
				// The block transfer's phases, when one ran (it's the bulk of the GE time here).
				// after is nested in copy's block, so copy is shown without it.
				if (pc.btPreMs + pc.btBeforeMs + pc.btCopyMs + pc.btAfterMs > 0.0) {
					const double copyOnly = pc.btCopyMs > pc.btAfterMs ? pc.btCopyMs - pc.btAfterMs : 0.0;
					xsdk_log_write("PERF btsplit pre=%.2f before=%.2f copy=%.2f after=%.2f ms",
						pc.btPreMs / frames, pc.btBeforeMs / frames, copyOnly / frames, pc.btAfterMs / frames);
					xsdk_log_write("PERF btupload tex=%.2f draw=%.2f rebind=%.2f stage=%.2f submit=%.2f ms",
						pc.btDpTexMs / frames, pc.btDpDrawMs / frames, pc.btDpRebindMs / frames, pc.btStageMs / frames, pc.btSubmitMs / frames);
				}
				V4XProfile::ResetFrame();
			}
			diagBeginAcquire_ = diagBeginWait_ = diagBeginReset_ = 0;
			diagRecord_ = diagSubmit_ = 0;
			diagTimingFrames_ = 0;
		}
		// TEMP-DIAG (v4x menu investigation): periodic RT dumps. Disabled 2026-12-11:
		// the vkQueueWaitIdle + BMP writes every 300 frames pollute frame-time
		// measurements. Re-enable by removing the #if 0.
#if PPSSPP_TEMP_DIAG
		if (frameCount_ == 600) {
			vkQueueWaitIdle(queue_);
			DumpSwapBmp(600);
			DumpTextureByTag(600, "UIAtlas");
			DumpTextureByTag(600, "font_atlas.zim");
		}
		// TEMP-DIAG (flicker): consecutive frames, so alternating content shows up
		// as large frame-to-frame differences in the same region.
		if ((frameCount_ >= 600 && frameCount_ < 608) || (frameCount_ >= 3000 && frameCount_ < 3016)) {
			vkQueueWaitIdle(queue_);
			if (sourceFbo_) DumpSourceBmp((int)frameCount_, sourceFbo_, "src");
			if (lastOffscreenFbo_ && lastOffscreenFbo_ != sourceFbo_) DumpSourceBmp((int)frameCount_, lastOffscreenFbo_, "dst");
			if (lastOffscreenFbo_ && lastOffscreenFbo_->hasDepth_) DumpDepthBmp((int)frameCount_, lastOffscreenFbo_);
		}
#endif
		// Runtime-gated frame dumps: create game:/ppsspp/dump.marker to capture frames.
		// Every 60th frame, bounded so a marker left in place can't fill the disk.
#if V4X_DIAG_DUMPS
		{
			static int dumpBatches = 0;
			const bool marker = File::Exists(Path("game:/ppsspp/dump.marker"));
			if (marker && dumpBatches < 120) {
				if ((frameCount_ % 60) == 0) {
					dumpBatches++;
					vkQueueWaitIdle(queue_);
					DumpSwapBmp((int)frameCount_);
					if (sourceFbo_) DumpSourceBmp((int)frameCount_, sourceFbo_, "mksrc");
					if (lastOffscreenFbo_ && lastOffscreenFbo_ != sourceFbo_) DumpSourceBmp((int)frameCount_, lastOffscreenFbo_, "mkdst");
					if (lastOffscreenFbo_ && lastOffscreenFbo_->hasDepth_) DumpDepthBmp((int)frameCount_, lastOffscreenFbo_);
					for (size_t i = 0; i < frameTargets_.size(); i++) {
						char prefix[16];
						snprintf(prefix, sizeof(prefix), "tgt%u", (unsigned)i);
						DumpSourceBmp((int)frameCount_, frameTargets_[i], prefix);
					}
					for (size_t i = 0; i < recentTargets_.size(); i++) {
						char prefix[16];
						snprintf(prefix, sizeof(prefix), "rec%u", (unsigned)i);
						DumpSourceBmp((int)frameCount_, recentTargets_[i], prefix);
					}
					// TEMP-DIAG (Sonic Rivals composite): where the frame's draws went,
					// and what the layer's eDRAM tracking did with them.
					for (const DiagTargetCounts &t : diagTargets_)
						xsdk_log_write("TEMP-DIAG tgtcount frame=%d fbo=%p ge=%u up=%u", (int)frameCount_, (void *)t.fbo, t.ge, t.up);
					diagTargets_.clear();
					const V4xEdramCounts ed = v4x_edram_counts();
					xsdk_log_write("TEMP-DIAG edram frame=%d drawnBack=%u clearResolves=%u putOff=%u lateResolve=%u", (int)frameCount_,
						ed.drawn_back - lastEdram_.drawn_back, ed.clear_resolves - lastEdram_.clear_resolves,
						ed.resolves_put_off - lastEdram_.resolves_put_off, ed.late_resolves - lastEdram_.late_resolves);
					lastEdram_ = ed;
				}
			}
			if (g_v4xLevelDumpCountdown > 0)
				g_v4xLevelDumpCountdown--;
		}
#endif
#if PPSSPP_TEMP_DIAG
		if ((frameCount_ % 60) == 0) {
			xsdk_log_write("TEMP-DIAG v4xframe %d draws=%u clears=%u depthclears=%u rtbinds=%u sinceClear=%u lastClear=%08x src=%08x dst=%08x",
				(int)frameCount_, (unsigned)diagFrameDraws_, (unsigned)diagFrameClears_, (unsigned)diagFrameDepthClears_, (unsigned)diagFrameBinds_,
				(unsigned)diagDrawsSinceClear_, (unsigned)diagLastClearColor_,
				(unsigned)(uintptr_t)sourceFbo_, (unsigned)(uintptr_t)lastOffscreenFbo_);
			diagFrameDraws_ = diagFrameClears_ = diagFrameDepthClears_ = diagFrameBinds_ = 0;
			diagDrawsSinceClear_ = 0;
		}
#endif
#if PPSSPP_TEMP_DIAG
		if ((frameCount_ % 300) == 0 && frameCount_ > 0) {
			// TEMP-DIAG (speed): BeginFrame split, ms/frame over the last 300.
			xsdk_log_write("TEMP-DIAG beginframe f=%d wait=%.2f acquire=%.2f reset=%.2f ms/frame",
				(int)frameCount_, diagBeginWait_ * 1000.0 / 300, diagBeginAcquire_ * 1000.0 / 300, diagBeginReset_ * 1000.0 / 300);
			diagBeginWait_ = diagBeginAcquire_ = diagBeginReset_ = 0;
		}
#endif
		VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR}; pi.swapchainCount = 1; pi.pSwapchains = &swapchain_; pi.pImageIndices = &curImageIndex_;
		vkQueuePresentKHR(queue_, &pi);
		inFrame_ = false; recording_ = false; haveImage_ = false;
		frameCount_++;
	}
	void Present(PresentMode presentMode) override { (void)presentMode; }
	PresentMode GetCurrentPresentMode() const override { return PresentMode::FIFO; }


#if PPSSPP_TEMP_DIAG || V4X_DIAG_DUMPS
	[[maybe_unused]] void DumpSourceBmp(int frame, V4XFramebuffer *fbo, const char *prefix) {
		if (!fbo || !fbo->image_) return;
		xsdk_log_write("V4X: dumpfbo frame=%d fbo=%p view=%llx prefix=%s", frame, (void *)fbo, (unsigned long long)fbo->view_, prefix);
		const uint32_t w = (uint32_t)fbo->Width(), h = (uint32_t)fbo->Height();
		const VkDeviceSize size = (VkDeviceSize)w * h * 4;
		VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
		VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = size; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (vkCreateBuffer(device_, &bci, nullptr, &buf) != VK_SUCCESS) return;
		VkMemoryRequirements mr{}; vkGetBufferMemoryRequirements(device_, buf, &mr);
		VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &mp);
		VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size; mai.memoryTypeIndex = 0;
		for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
			if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))) { mai.memoryTypeIndex = i; break; }
		if (vkAllocateMemory(device_, &mai, nullptr, &mem) != VK_SUCCESS) { vkDestroyBuffer(device_, buf, nullptr); return; }
		vkBindBufferMemory(device_, buf, mem, 0);
		VkCommandPool pool = VK_NULL_HANDLE; VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = 0;
		vkCreateCommandPool(device_, &pci, nullptr, &pool);
		VkCommandBuffer cmd = VK_NULL_HANDLE; VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cbai.commandPool = pool; cbai.commandBufferCount = 1;
		vkAllocateCommandBuffers(device_, &cbai, &cmd);
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cmd, &bi);
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.oldLayout = VK_IMAGE_LAYOUT_GENERAL; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = fbo->image_;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy region{}; region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {w, h, 1};
		vkCmdCopyImageToBuffer(cmd, fbo->image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
		// The render pass expects GENERAL; leave the image as it was found.
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		vkEndCommandBuffer(cmd);
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
		vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE); vkQueueWaitIdle(queue_);
		void *data = nullptr; vkMapMemory(device_, mem, 0, size, 0, &data);
		if (data) {
			const uint8_t *p = (const uint8_t *)data;
			const uint32_t rowPad = (4 - ((w * 3) & 3)) & 3;
			const uint32_t imgSize = (w * 3 + rowPad) * h;
			std::vector<uint8_t> image(54 + imgSize, 0);
			image[0] = 'B'; image[1] = 'M';
			uint32_t fsize = 54 + imgSize;
			image[2] = fsize & 0xFF; image[3] = (fsize >> 8) & 0xFF; image[4] = (fsize >> 16) & 0xFF; image[5] = (fsize >> 24) & 0xFF;
			image[10] = 54; image[14] = 40;
			image[18] = w & 0xFF; image[19] = (w >> 8) & 0xFF; image[20] = (w >> 16) & 0xFF; image[21] = (w >> 24) & 0xFF;
			uint32_t hneg = (uint32_t)(-(int32_t)h);
			image[22] = hneg & 0xFF; image[23] = (hneg >> 8) & 0xFF; image[24] = (hneg >> 16) & 0xFF; image[25] = (hneg >> 24) & 0xFF;
			image[26] = 1; image[28] = 24;
			image[34] = imgSize & 0xFF; image[35] = (imgSize >> 8) & 0xFF; image[36] = (imgSize >> 16) & 0xFF; image[37] = (imgSize >> 24) & 0xFF;
			uint64_t pixSum = 0;
			uint32_t pixMax = 0;
			for (uint32_t y = 0; y < h; y++)
				for (uint32_t x = 0; x < w; x++) {
					const uint8_t *px = p + (y * w + x) * 4;
					uint8_t *dst = &image[54 + y * (w * 3 + rowPad) + x * 3];
					dst[0] = px[0]; dst[1] = px[1]; dst[2] = px[2];
					pixSum += px[0] + px[1] + px[2];
					if (px[0] > pixMax) pixMax = px[0];
					if (px[1] > pixMax) pixMax = px[1];
					if (px[2] > pixMax) pixMax = px[2];
				}
			xsdk_log_write("TEMP-DIAG dump %s_%04d %ux%u mean=%u max=%u", prefix, frame, (unsigned)w, (unsigned)h,
				(unsigned)(pixSum / ((uint64_t)w * h * 3)), pixMax);
			char path[64]; snprintf(path, sizeof(path), "game:/v4x_%s_%04d.bmp", prefix, frame);
			FILE *f = fopen(path, "wb");
			if (f) { fwrite(image.data(), 1, image.size(), f); fclose(f); }
			vkUnmapMemory(device_, mem);
		}
		vkFreeCommandBuffers(device_, pool, 1, &cmd); vkDestroyCommandPool(device_, pool, nullptr);
		vkFreeMemory(device_, mem, nullptr); vkDestroyBuffer(device_, buf, nullptr);
	}

	// TEMP-DIAG: dump the acquired swapchain image (before present) to check
	// what the UI actually rendered, independent of host presentation.
	void DumpSwapBmp(int frame) {
		VkImage image = swapImages_[curImageIndex_];
		const uint32_t w = swapW_, h = swapH_;
		const VkDeviceSize size = (VkDeviceSize)w * h * 4;
		VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
		VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = size; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (vkCreateBuffer(device_, &bci, nullptr, &buf) != VK_SUCCESS) return;
		VkMemoryRequirements mr{}; vkGetBufferMemoryRequirements(device_, buf, &mr);
		VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &mp);
		VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size; mai.memoryTypeIndex = 0;
		for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
			if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))) { mai.memoryTypeIndex = i; break; }
		if (vkAllocateMemory(device_, &mai, nullptr, &mem) != VK_SUCCESS) { vkDestroyBuffer(device_, buf, nullptr); return; }
		vkBindBufferMemory(device_, buf, mem, 0);
		VkCommandPool pool = VK_NULL_HANDLE; VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = 0;
		vkCreateCommandPool(device_, &pci, nullptr, &pool);
		VkCommandBuffer cmd = VK_NULL_HANDLE; VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cbai.commandPool = pool; cbai.commandBufferCount = 1;
		vkAllocateCommandBuffers(device_, &cbai, &cmd);
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cmd, &bi);
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = image;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy region{}; region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {w, h, 1};
		vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		vkEndCommandBuffer(cmd);
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
		vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE); vkQueueWaitIdle(queue_);
		void *data = nullptr; vkMapMemory(device_, mem, 0, size, 0, &data);
		if (data) {
			const uint8_t *p = (const uint8_t *)data;
			const uint32_t rowPad = (4 - ((w * 3) & 3)) & 3;
			const uint32_t imgSize = (w * 3 + rowPad) * h;
			std::vector<uint8_t> imageData(54 + imgSize, 0);
			imageData[0] = 'B'; imageData[1] = 'M';
			uint32_t fsize = 54 + imgSize;
			imageData[2] = fsize & 0xFF; imageData[3] = (fsize >> 8) & 0xFF; imageData[4] = (fsize >> 16) & 0xFF; imageData[5] = (fsize >> 24) & 0xFF;
			imageData[10] = 54; imageData[14] = 40;
			imageData[18] = w & 0xFF; imageData[19] = (w >> 8) & 0xFF; imageData[20] = (w >> 16) & 0xFF; imageData[21] = (w >> 24) & 0xFF;
			uint32_t hneg = (uint32_t)(-(int32_t)h);
			imageData[22] = hneg & 0xFF; imageData[23] = (hneg >> 8) & 0xFF; imageData[24] = (hneg >> 16) & 0xFF; imageData[25] = (hneg >> 24) & 0xFF;
			imageData[26] = 1; imageData[28] = 24;
			imageData[34] = imgSize & 0xFF; imageData[35] = (imgSize >> 8) & 0xFF; imageData[36] = (imgSize >> 16) & 0xFF; imageData[37] = (imgSize >> 24) & 0xFF;
			for (uint32_t y = 0; y < h; y++)
				for (uint32_t x = 0; x < w; x++) {
					const uint8_t *px = p + (y * w + x) * 4;
					uint8_t *dst = &imageData[54 + y * (w * 3 + rowPad) + x * 3];
					dst[0] = px[0]; dst[1] = px[1]; dst[2] = px[2];
				}
			char path[64]; snprintf(path, sizeof(path), "game:/v4x_swap_%04d.bmp", frame);
			FILE *f = fopen(path, "wb");
			if (f) { fwrite(imageData.data(), 1, imageData.size(), f); fclose(f); }
			xsdk_log_write("TEMP-DIAG dump swap_%04d done", frame);
			vkUnmapMemory(device_, mem);
		}
		vkFreeCommandBuffers(device_, pool, 1, &cmd); vkDestroyCommandPool(device_, pool, nullptr);
		vkFreeMemory(device_, mem, nullptr); vkDestroyBuffer(device_, buf, nullptr);
	}

	// TEMP-DIAG: read back a created texture by tag and dump it as BMP, to
	// tell upload faults from sampling faults.
	void DumpTextureByTag(int frame, const char *wantTag) {
		V4XTexture *tex = nullptr;
		for (V4XTexture *t : allTextures_) {
			if (t->tag_ == wantTag && t->image_) { tex = t; break; }
		}
		if (!tex) { xsdk_log_write("TEMP-DIAG dumptex %s not found", wantTag); return; }
		const uint32_t w = (uint32_t)tex->Width(), h = (uint32_t)tex->Height();
		const VkDeviceSize size = (VkDeviceSize)w * h * 4;
		VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
		VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = size; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (vkCreateBuffer(device_, &bci, nullptr, &buf) != VK_SUCCESS) return;
		VkMemoryRequirements mr{}; vkGetBufferMemoryRequirements(device_, buf, &mr);
		VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &mp);
		VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size; mai.memoryTypeIndex = 0;
		for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
			if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))) { mai.memoryTypeIndex = i; break; }
		if (vkAllocateMemory(device_, &mai, nullptr, &mem) != VK_SUCCESS) { vkDestroyBuffer(device_, buf, nullptr); return; }
		vkBindBufferMemory(device_, buf, mem, 0);
		VkCommandPool pool = VK_NULL_HANDLE; VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = 0;
		vkCreateCommandPool(device_, &pci, nullptr, &pool);
		VkCommandBuffer cmd = VK_NULL_HANDLE; VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cbai.commandPool = pool; cbai.commandBufferCount = 1;
		vkAllocateCommandBuffers(device_, &cbai, &cmd);
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cmd, &bi);
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = tex->image_;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy region{}; region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {w, h, 1};
		vkCmdCopyImageToBuffer(cmd, tex->image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		vkEndCommandBuffer(cmd);
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
		vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE); vkQueueWaitIdle(queue_);
		void *data = nullptr; vkMapMemory(device_, mem, 0, size, 0, &data);
		if (data) {
			const uint8_t *p = (const uint8_t *)data;
			uint32_t nonzeroA = 0;
			for (uint32_t i = 3; i < (uint32_t)size; i += 4) {
				if (p[i]) nonzeroA++;
			}
			xsdk_log_write("TEMP-DIAG dumptex %s %ux%u fmt=%d nonzeroA=%u", wantTag, (unsigned)w, (unsigned)h, (int)tex->vkFormat_, nonzeroA);
			const uint32_t rowPad = (4 - ((w * 3) & 3)) & 3;
			const uint32_t imgSize = (w * 3 + rowPad) * h;
			std::vector<uint8_t> imageData(54 + imgSize, 0);
			imageData[0] = 'B'; imageData[1] = 'M';
			uint32_t fsize = 54 + imgSize;
			imageData[2] = fsize & 0xFF; imageData[3] = (fsize >> 8) & 0xFF; imageData[4] = (fsize >> 16) & 0xFF; imageData[5] = (fsize >> 24) & 0xFF;
			imageData[10] = 54; imageData[14] = 40;
			imageData[18] = w & 0xFF; imageData[19] = (w >> 8) & 0xFF; imageData[20] = (w >> 16) & 0xFF; imageData[21] = (w >> 24) & 0xFF;
			uint32_t hneg = (uint32_t)(-(int32_t)h);
			imageData[22] = hneg & 0xFF; imageData[23] = (hneg >> 8) & 0xFF; imageData[24] = (hneg >> 16) & 0xFF; imageData[25] = (hneg >> 24) & 0xFF;
			imageData[26] = 1; imageData[28] = 24;
			imageData[34] = imgSize & 0xFF; imageData[35] = (imgSize >> 8) & 0xFF; imageData[36] = (imgSize >> 16) & 0xFF; imageData[37] = (imgSize >> 24) & 0xFF;
			for (uint32_t y = 0; y < h; y++)
				for (uint32_t x = 0; x < w; x++) {
					const uint8_t *px = p + (y * w + x) * 4;
					uint8_t *dst = &imageData[54 + y * (w * 3 + rowPad) + x * 3];
					dst[0] = px[0]; dst[1] = px[1]; dst[2] = px[2];
				}
			char path[128]; snprintf(path, sizeof(path), "game:/v4x_tex_%s_%04d.bmp", wantTag, frame);
			FILE *f = fopen(path, "wb");
			if (f) { fwrite(imageData.data(), 1, imageData.size(), f); fclose(f); }
			vkUnmapMemory(device_, mem);
		}
		vkFreeCommandBuffers(device_, pool, 1, &cmd); vkDestroyCommandPool(device_, pool, nullptr);
		vkFreeMemory(device_, mem, nullptr); vkDestroyBuffer(device_, buf, nullptr);
	}

	// TEMP-DIAG (flicker): the depth buffer as a grayscale BMP, so a stale or
	// alternately-written z buffer is visible. 0 = near (the PSP clear value).
	[[maybe_unused]] void DumpDepthBmp(int frame, V4XFramebuffer *fbo) {
		if (!fbo || !fbo->depthImage_) return;
		const uint32_t w = (uint32_t)fbo->Width(), h = (uint32_t)fbo->Height();
		const VkDeviceSize size = (VkDeviceSize)w * h * 4;
		VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
		VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = size; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		if (vkCreateBuffer(device_, &bci, nullptr, &buf) != VK_SUCCESS) return;
		VkMemoryRequirements mr{}; vkGetBufferMemoryRequirements(device_, buf, &mr);
		VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &mp);
		VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size; mai.memoryTypeIndex = 0;
		for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
			if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))) { mai.memoryTypeIndex = i; break; }
		if (vkAllocateMemory(device_, &mai, nullptr, &mem) != VK_SUCCESS) { vkDestroyBuffer(device_, buf, nullptr); return; }
		vkBindBufferMemory(device_, buf, mem, 0);
		VkCommandPool pool = VK_NULL_HANDLE; VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = 0;
		vkCreateCommandPool(device_, &pci, nullptr, &pool);
		VkCommandBuffer cmd = VK_NULL_HANDLE; VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cbai.commandPool = pool; cbai.commandBufferCount = 1;
		vkAllocateCommandBuffers(device_, &cbai, &cmd);
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cmd, &bi);
		VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = fbo->depthImage_;
		b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
		b.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		VkBufferImageCopy region{}; region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}; region.imageExtent = {w, h, 1};
		vkCmdCopyImageToBuffer(cmd, fbo->depthImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
		vkEndCommandBuffer(cmd);
		VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
		vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE); vkQueueWaitIdle(queue_);
		void *data = nullptr; vkMapMemory(device_, mem, 0, size, 0, &data);
		if (data) {
			const uint32_t *p = (const uint32_t *)data;
			const uint32_t rowPad = (4 - ((w * 3) & 3)) & 3;
			const uint32_t imgSize = (w * 3 + rowPad) * h;
			std::vector<uint8_t> image(54 + imgSize, 0);
			image[0] = 'B'; image[1] = 'M';
			uint32_t fsize = 54 + imgSize;
			image[2] = fsize & 0xFF; image[3] = (fsize >> 8) & 0xFF; image[4] = (fsize >> 16) & 0xFF; image[5] = (fsize >> 24) & 0xFF;
			image[10] = 54; image[14] = 40;
			image[18] = w & 0xFF; image[19] = (w >> 8) & 0xFF; image[20] = (w >> 16) & 0xFF; image[21] = (w >> 24) & 0xFF;
			uint32_t hneg = (uint32_t)(-(int32_t)h);
			image[22] = hneg & 0xFF; image[23] = (hneg >> 8) & 0xFF; image[24] = (hneg >> 16) & 0xFF; image[25] = (hneg >> 24) & 0xFF;
			image[26] = 1; image[28] = 24;
			image[34] = imgSize & 0xFF; image[35] = (imgSize >> 8) & 0xFF; image[36] = (imgSize >> 16) & 0xFF; image[37] = (imgSize >> 24) & 0xFF;
			uint64_t depthSum = 0;
			for (uint32_t y = 0; y < h; y++)
				for (uint32_t x = 0; x < w; x++) {
					const uint32_t v = p[y * w + x] & 0xFFFFFF;
					const uint8_t g = (uint8_t)(v >> 16);
					uint8_t *dst = &image[54 + y * (w * 3 + rowPad) + x * 3];
					dst[0] = g; dst[1] = g; dst[2] = g;
					depthSum += g;
				}
			xsdk_log_write("TEMP-DIAG depth %04d %ux%u mean=%u", frame, (unsigned)w, (unsigned)h, (unsigned)(depthSum / ((uint64_t)w * h)));
			char path[64]; snprintf(path, sizeof(path), "game:/v4x_depth_%04d.bmp", frame);
			FILE *f = fopen(path, "wb");
			if (f) { fwrite(image.data(), 1, image.size(), f); fclose(f); }
			vkUnmapMemory(device_, mem);
		}
		vkFreeCommandBuffers(device_, pool, 1, &cmd); vkDestroyCommandPool(device_, pool, nullptr);
		vkFreeMemory(device_, mem, nullptr); vkDestroyBuffer(device_, buf, nullptr);
	}
#endif

	void Clear(Aspect aspects, uint32_t colorval, float depthVal, int stencilVal) override {
		if (!inFrame_ || !renderPassActive_) return;
#if PPSSPP_TEMP_DIAG
		diagFrameClears_++;
		diagDrawsSinceClear_ = 0;
		if (aspects & Aspect::DEPTH_BIT) diagFrameDepthClears_++;
		if (aspects & Aspect::COLOR_BIT) diagLastClearColor_ = colorval;
		// TEMP-DIAG (Sonic Rivals composite): which target gets color-cleared, with what.
		{
			static int clearLogs = 0;
			if ((aspects & Aspect::COLOR_BIT) && clearLogs < 20000) {
				clearLogs++;
				xsdk_log_write("V4X: clear f=%d fbo=%p col=%08x sc=%d,%d %dx%d", (int)frameCount_, (void *)targetFramebuffer_, colorval,
					(int)scissor_.offset.x, (int)scissor_.offset.y, (int)scissor_.extent.width, (int)scissor_.extent.height);
			}
		}
#endif
		std::vector<VkClearAttachment> attachments;
		if (aspects & Aspect::COLOR_BIT) {
			VkClearAttachment ca{}; ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ca.colorAttachment = 0;
			// PPSSPP clear color is 0xAABBGGRR (R low byte); see Uint8x4ToFloat4.
			ca.clearValue.color.float32[0] = (colorval & 0xFF) / 255.0f;
			ca.clearValue.color.float32[1] = ((colorval >> 8) & 0xFF) / 255.0f;
			ca.clearValue.color.float32[2] = ((colorval >> 16) & 0xFF) / 255.0f;
			ca.clearValue.color.float32[3] = ((colorval >> 24) & 0xFF) / 255.0f;
			attachments.push_back(ca);
		}
		if (aspects & Aspect::DEPTH_BIT) {
			VkClearAttachment ca{}; ca.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; ca.colorAttachment = 0;
			ca.clearValue.depthStencil.depth = depthVal; ca.clearValue.depthStencil.stencil = (uint32_t)stencilVal;
			attachments.push_back(ca);
		} else if (aspects & Aspect::STENCIL_BIT) {
			VkClearAttachment ca{}; ca.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; ca.colorAttachment = 0;
			ca.clearValue.depthStencil.stencil = (uint32_t)stencilVal;
			attachments.push_back(ca);
		}
		if (attachments.empty()) return;
		VkClearRect rect{}; rect.rect = scissor_; rect.baseArrayLayer = 0; rect.layerCount = 1;
		vkCmdClearAttachments(cmd_, (uint32_t)attachments.size(), attachments.data(), 1, &rect);
	}
	std::string GetInfoString(InfoField info) const override {
		switch (info) { case InfoField::APINAME: return "Vulkan4Xenon"; case InfoField::VENDORSTRING: return "Xbox 360"; case InfoField::VENDOR: return "Microsoft/Xenon"; case InfoField::DRIVER: return "xsdk+vulkan4xenon"; case InfoField::SHADELANGVERSION: return "xost/spirv-subset"; case InfoField::APIVERSION: return "Vulkan subset"; default: return "?"; }
	}
	uint64_t GetNativeObject(NativeObject obj, void *srcObject) override {
		VkImageView swapView = curImageIndex_ < swapViews_.size() ? swapViews_[curImageIndex_] : VK_NULL_HANDLE;
		switch (obj) {
		case NativeObject::CONTEXT:
		case NativeObject::CONTEXT_EX:
		case NativeObject::DEVICE:
		case NativeObject::DEVICE_EX:
			return (uint64_t)device_;
		case NativeObject::QUEUE:
			return (uint64_t)queue_;
		case NativeObject::INIT_COMMANDBUFFER:
			return (uint64_t)cmd_;
		case NativeObject::BACKBUFFER_COLOR_VIEW:
			return (uint64_t)swapView;
		case NativeObject::TEXTURE_VIEW: {
			const VkImageView view = srcObject ? ((V4XTexture *)srcObject)->view_ : VK_NULL_HANDLE;
			return V4XValidHandle((uint64_t)view) ? (uint64_t)view : (uint64_t)nullImageView_;
		}
		case NativeObject::BOUND_TEXTURE0_IMAGEVIEW: {
			const VkImageView view = V4XValidHandle((uint64_t)nativeView_) ? nativeView_ : (boundTexture_ ? boundTexture_->view_ : VK_NULL_HANDLE);
			return V4XValidHandle((uint64_t)view) ? (uint64_t)view : (uint64_t)nullImageView_;
		}
		case NativeObject::BOUND_TEXTURE1_IMAGEVIEW: {
			const VkImageView view = boundTexture1_ ? boundTexture1_->view_ : VK_NULL_HANDLE;
			return V4XValidHandle((uint64_t)view) ? (uint64_t)view : (uint64_t)nullImageView_;
		}
		case NativeObject::BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_ALL_LAYERS:
		case NativeObject::BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_RT:
			if (targetFramebuffer_ && V4XValidHandle((uint64_t)targetFramebuffer_->view_)) return (uint64_t)targetFramebuffer_->view_;
			return (uint64_t)swapView;
		case NativeObject::THIN3D_PIPELINE_LAYOUT:
			return (uint64_t)(curPipeline_ ? curPipeline_->layout_ : VK_NULL_HANDLE);
		case NativeObject::NULL_IMAGEVIEW:
		case NativeObject::NULL_IMAGEVIEW_ARRAY:
			return (uint64_t)nullImageView_;
		case NativeObject::BACKBUFFER_DEPTH_VIEW:
		case NativeObject::BACKBUFFER_COLOR_TEX:
		case NativeObject::BACKBUFFER_DEPTH_TEX:
		case NativeObject::FEATURE_LEVEL:
		case NativeObject::RENDER_MANAGER:
		case NativeObject::PUSH_POOL:
		default:
			return 0;
		}
	}
	void HandleEvent(Event ev, int width, int height, void *param1, void *param2) override { (void)ev; (void)width; (void)height; (void)param1; (void)param2; }
	void SetInvalidationCallback(InvalidationCallback callback) override { invalidationCallback_ = callback; }
	int GetFrameCount() override { return frameCount_; }
	void SetTargetSize(int w, int h) override { DrawContext::SetTargetSize(w, h); }

private:
	DeviceCaps caps_{};
	VkInstance instance_ = VK_NULL_HANDLE;
	VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
	VkDevice device_ = VK_NULL_HANDLE;
	VkQueue queue_ = VK_NULL_HANDLE;
	VkCommandPool cmdPool_ = VK_NULL_HANDLE;
	VkCommandBuffer cmd_ = VK_NULL_HANDLE;
	VkFence fence_ = VK_NULL_HANDLE;
	VkSurfaceKHR surface_ = VK_NULL_HANDLE;
	VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
	VkRenderPass renderPass_ = VK_NULL_HANDLE;
	// LOAD variant of the swapchain pass: the display buffer is cleared once per
	// frame, and later passes must keep what earlier passes drew into it.
	VkRenderPass renderPassLoad_ = VK_NULL_HANDLE;
	VkRenderPass gameRenderPass_ = VK_NULL_HANDLE;
	std::vector<VkImage> swapImages_;
	std::vector<VkImageView> swapViews_;
	std::vector<VkFramebuffer> swapFramebuffers_;
	std::vector<VkFramebuffer> swapFramebuffersLoad_;
	bool swapCleared_ = false;
	// Offscreen targets bound this frame, for the marker dumps.
	std::vector<V4XFramebuffer *> frameTargets_;
	// TEMP-DIAG (Sonic Rivals composite): the last few 480x272 targets bound, across
	// frames, so the display buffers are dumped even in frames that don't bind them.
	std::vector<V4XFramebuffer *> recentTargets_;
	uint32_t swapImageCount_ = 0, curImageIndex_ = 0, swapW_ = 1280, swapH_ = 720;
	bool initialized_ = false, inFrame_ = false, renderPassActive_ = false;
	bool recording_ = false, haveImage_ = false;
	int frameCount_ = 0;
	uint32_t diagFrameDraws_ = 0, diagFrameClears_ = 0, diagFrameDepthClears_ = 0, diagFrameBinds_ = 0, diagDrawsSinceClear_ = 0;
	double diagBeginWait_ = 0, diagBeginAcquire_ = 0, diagBeginReset_ = 0;
	// Frame-time summary: where a frame's time goes, averaged over 60.
	double diagFrameStart_ = 0, diagRecord_ = 0, diagSubmit_ = 0;
	double diagTimingStart_ = 0;
	int diagTimingFrames_ = 0;
	uint32_t diagLastClearColor_ = 0;
	// TEMP-DIAG (Sonic Rivals composite): draws per target this frame, split GE / UI,
	// and the layer's eDRAM counters as of the last dump.
	struct DiagTargetCounts { V4XFramebuffer *fbo; uint32_t ge; uint32_t up; };
	std::vector<DiagTargetCounts> diagTargets_;
	V4xEdramCounts lastEdram_{};
#if PPSSPP_TEMP_DIAG
	// TEMP-DIAG (Sonic Rivals composite): count a draw into the current target. Only
	// on dumped frames, so the list is one frame's.
	void DiagCountDraw(bool ui) {
		if ((frameCount_ % 60) != 0) return;
		for (auto &t : diagTargets_) {
			if (t.fbo == targetFramebuffer_) { if (ui) t.up++; else t.ge++; return; }
		}
		if (diagTargets_.size() < 8)
			diagTargets_.push_back(DiagTargetCounts{ targetFramebuffer_, ui ? 0u : 1u, ui ? 1u : 0u });
	}
#endif
	VkViewport viewport_{};
	VkRect2D scissor_{};
	VkClearValue swapClear_{};
	float blendFactor_[4]{};
	uint8_t stencilRef_ = 0;
	uint8_t stencilWriteMask_ = 0xFF;
	uint8_t stencilCompareMask_ = 0xFF;
	V4XPipeline *curPipeline_ = nullptr;
	V4XBuffer *boundVB_ = nullptr, *boundIB_ = nullptr, *boundLitVB_ = nullptr, *upBuffer_ = nullptr, *dynamicUBO_ = nullptr;
	std::vector<V4XBuffer *> upExtraBuffers_;
	std::vector<V4XBuffer *> dynamicUBOExtraBuffers_;
	size_t upBufferOffset_ = 0;
	size_t dynamicUBOCursor_ = 0;
	size_t dynamicUBOCurrentOffset_ = 0;
	size_t dynamicUBORange_ = 0;
	std::vector<V4XBuffer *> gameUBOs_;
	std::vector<V4XTexture *> allTextures_; // TEMP-DIAG readback tracking
	struct PendingUpload {
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		VkBuffer staging = VK_NULL_HANDLE;
		VkDeviceMemory stagingMem = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
	};
	std::vector<PendingUpload> pendingUploads_;
	VkDeviceSize boundVBOffset_ = 0, boundIBOffset_ = 0, boundLitOffset_ = 0;
	V4XTexture *boundTexture_ = nullptr;
	// Second sampler slot: the palette of a depal shader (bound at slot 1).
	V4XTexture *boundTexture1_ = nullptr;
	V4XFramebuffer *sourceFbo_ = nullptr;
	VkImageView nativeView_ = VK_NULL_HANDLE;
	V4XSamplerState *boundSampler_ = nullptr;
	VkSampler defaultSampler_ = VK_NULL_HANDLE;
	VkImage nullImage_ = VK_NULL_HANDLE;
	VkDeviceMemory nullImageMemory_ = VK_NULL_HANDLE;
	VkImageView nullImageView_ = VK_NULL_HANDLE;
	V4XFramebuffer *targetFramebuffer_ = nullptr;
	VkClearValue lastClears_[2]{};
	uint32_t lastClearCount_ = 1;
	V4XFramebuffer *lastOffscreenFbo_ = nullptr;
	InvalidationCallback invalidationCallback_ = nullptr;
};

Vulkan4XenonDrawContext *T3DCreateVulkan4XenonContext() {
	return new Vulkan4XenonDrawContextImpl();
}

}  // namespace Draw

#endif
