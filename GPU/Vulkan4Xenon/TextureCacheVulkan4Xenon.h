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

#pragma once

// Vulkan4Xenon port of GPU/Vulkan/TextureCacheVulkan.h.
//
// Uses the v4x Draw::DrawContext (Common/GPU/Vulkan4Xenon) exclusively:
//   - textures are Draw::Texture, created via DrawContext::CreateTexture /
//     filled via DrawContext::UpdateTextureLevels.
//   - samplers are Draw::SamplerState, created via DrawContext::CreateSamplerState.
// It does NOT use VulkanContext / VulkanRenderManager / PPSSPP_VK / VulkanTexture.

#include "Common/GPU/thin3d.h"
#include "Common/Data/Collections/Hashmaps.h"

#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/Common/TextureShaderCommon.h"

// Vk types (VkImageView / VkSampler) + VulkanPipelineRasterStateKey, without pulling
// in VulkanContext / VulkanUtil / VulkanMemory. This is the sanctioned way to get the
// raw Vulkan handles the v4x DrawContext exposes through GetNativeObject().
#include "GPU/Vulkan/StateMappingVulkan.h"

class Draw2D;
class StringWriter;
class DrawEngineVulkan4Xenon;
class FramebufferManagerVulkan4Xenon;

class TextureCacheVulkan4Xenon : public TextureCacheCommon {
public:
	TextureCacheVulkan4Xenon(Draw::DrawContext *draw, Draw2D *draw2D, void *vulkan);
	~TextureCacheVulkan4Xenon();

	void SetFramebufferManager(FramebufferManagerVulkan4Xenon *fbManager);
	void SetDrawEngine(DrawEngineVulkan4Xenon *td) {
		drawEngine_ = td;
	}

	// The bound image view is resolved through the v4x DrawContext; the sampler is the
	// native VkSampler chosen for the bound texture (curSampler_).
	void GetVulkanHandles(VkImageView &imageView, VkSampler &sampler);

	void GetStats(StringWriter &w);
	std::vector<std::string> DebugGetSamplerIDs() const;
	std::string DebugGetSamplerString(const std::string &id, DebugShaderStringType stringType);

	void StartFrame() override;
	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;
	void ForgetLastTexture() override {}
	void NotifyConfigChanged() override;

	void *GetNativeTextureView(const TexCacheEntry *entry, bool flat) const override;

protected:
	void BindTexture(TexCacheEntry *entry) override;
	void Unbind() override;
	void ReleaseTexture(TexCacheEntry *entry, bool delete_them) override;
	void BindAsClutTexture(Draw::Texture *tex, bool smooth) override;
	void ApplySamplerByKey(const SamplerCacheKey &key) override;
	void BoundFramebufferTexture() override;
	void BuildTexture(TexCacheEntry *const entry) override;

private:
	void ClearSamplerCache();

	DrawEngineVulkan4Xenon *drawEngine_ = nullptr;

	// Bound state, mirroring the original's imageView_ / curSampler_ but with thin3d types.
	Draw::Texture *boundTexture_ = nullptr;
	Draw::SamplerState *curSampler_ = nullptr;

	DenseHashMap<SamplerCacheKey, Draw::SamplerState *> samplerCache_;
};