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
#include <cstring>
#include <vector>

extern "C" {
#include <xsdk/log.h>
}

#include "Common/GPU/thin3d.h"
#include "Common/GPU/Vulkan4Xenon/thin3d_v4x.h"
#include "Common/StringUtils.h"
#include "Common/Data/Text/StringWriter.h"

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/Common/TextureDecoder.h"

#include "GPU/Vulkan4Xenon/FramebufferManagerVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/TextureCacheVulkan4Xenon.h"
#include "GPU/Vulkan4Xenon/DrawEngineVulkan4Xenon.h"

// The v4x DrawContext only uploads tightly packed 8888 (width * 4 stride), see
// Vulkan4XenonDrawContextImpl::UploadTexture / UpdateTextureLevels. So we always
// decode to R8G8B8A8_UNORM and hand the buffer to CreateTexture as initData[0].

TextureCacheVulkan4Xenon::TextureCacheVulkan4Xenon(Draw::DrawContext *draw, Draw2D *draw2D, void *vulkan)
	: TextureCacheCommon(draw, draw2D), samplerCache_(16) {
	(void)vulkan;  // No VulkanContext in the v4x backend.
}

TextureCacheVulkan4Xenon::~TextureCacheVulkan4Xenon() {
	DeviceLost();
}

void TextureCacheVulkan4Xenon::SetFramebufferManager(FramebufferManagerVulkan4Xenon *fbManager) {
	framebufferManager_ = fbManager;
}

void TextureCacheVulkan4Xenon::ClearSamplerCache() {
	samplerCache_.Iterate([&](const SamplerCacheKey &key, Draw::SamplerState *sampler) {
		if (sampler)
			sampler->Release();
	});
	samplerCache_.Clear();
	curSampler_ = nullptr;
}

void TextureCacheVulkan4Xenon::DeviceLost() {
	TextureCacheCommon::DeviceLost();

	ClearSamplerCache();
	boundTexture_ = nullptr;
	draw_ = nullptr;
	Unbind();
}

void TextureCacheVulkan4Xenon::DeviceRestore(Draw::DrawContext *draw) {
	TextureCacheCommon::DeviceRestore(draw);
	// Nothing heavyweight to recreate: samplers and textures are made on demand.
}

void TextureCacheVulkan4Xenon::NotifyConfigChanged() {
	TextureCacheCommon::NotifyConfigChanged();
}

void TextureCacheVulkan4Xenon::StartFrame() {
	TextureCacheCommon::StartFrame();
}

void TextureCacheVulkan4Xenon::BindTexture(TexCacheEntry *entry) {
	if (!entry || !entry->texturePtr) {
		Unbind();
		return;
	}
	drawEngine_->SetDepalTexture(VK_NULL_HANDLE, false);
	boundTexture_ = (Draw::Texture *)entry->texturePtr;
}

void TextureCacheVulkan4Xenon::Unbind() {
	boundTexture_ = nullptr;
	curSampler_ = nullptr;
}

void TextureCacheVulkan4Xenon::ApplySamplerByKey(const SamplerCacheKey &key) {
	Draw::SamplerState *sampler = nullptr;
	if (samplerCache_.Get(key, &sampler) && sampler) {
		curSampler_ = sampler;
		return;
	}

	Draw::SamplerStateDesc desc{};
	desc.magFilter = key.magFilt ? Draw::TextureFilter::LINEAR : Draw::TextureFilter::NEAREST;
	desc.minFilter = key.minFilt ? Draw::TextureFilter::LINEAR : Draw::TextureFilter::NEAREST;
	desc.mipFilter = key.mipFilt ? Draw::TextureFilter::LINEAR : Draw::TextureFilter::NEAREST;
	desc.wrapU = key.sClamp ? Draw::TextureAddressMode::CLAMP_TO_EDGE : Draw::TextureAddressMode::REPEAT;
	desc.wrapV = key.tClamp ? Draw::TextureAddressMode::CLAMP_TO_EDGE : Draw::TextureAddressMode::REPEAT;
	desc.wrapW = key.texture3d ? Draw::TextureAddressMode::CLAMP_TO_EDGE : desc.wrapU;
	desc.maxAniso = key.aniso ? (float)(1 << key.anisoLevel) : 1.0f;

	sampler = draw_->CreateSamplerState(desc);
	if (!sampler) {
		xsdk_log_write("V4X: TextureCache: CreateSamplerState failed");
		curSampler_ = nullptr;
		return;
	}
	samplerCache_.Insert(key, sampler);
	curSampler_ = sampler;
}

void TextureCacheVulkan4Xenon::ReleaseTexture(TexCacheEntry *entry, bool delete_them) {
	// entry->texturePtr aliases the vkTex union member; we store a Draw::Texture* there.
	if (entry->texturePtr) {
		delete (Draw::Texture *)entry->texturePtr;
		entry->texturePtr = nullptr;
	}
	(void)delete_them;
}

void TextureCacheVulkan4Xenon::BindAsClutTexture(Draw::Texture *tex, bool smooth) {
	VkImageView clutTexture = (VkImageView)draw_->GetNativeObject(Draw::NativeObject::TEXTURE_VIEW, tex);
	VkImageView nullView = (VkImageView)draw_->GetNativeObject(Draw::NativeObject::NULL_IMAGEVIEW);
	xsdk_log_write("V4X: clutbind flips=%d tex=%p view=%p fallback=%d smooth=%d",
		(int)gpuStats.totals.numFlips, (void *)tex, (void *)clutTexture, (int)(clutTexture == nullView), (int)smooth);
	drawEngine_->SetDepalTexture(clutTexture, smooth);
}

void TextureCacheVulkan4Xenon::BoundFramebufferTexture() {
	// Framebuffer-read textures are not wired up in the v4x bring-up.
	boundTexture_ = nullptr;
}

void TextureCacheVulkan4Xenon::BuildTexture(TexCacheEntry *const entry) {
	BuildTexturePlan plan;
	plan.hardwareScaling = false;  // No compute scaling shaders in the v4x bring-up.
	plan.slowScaler = true;
	if (!PrepareBuildTexture(plan, entry)) {
		// TEMP-DIAG (v4x menu investigation): remove after.
		NOTICE_LOG(Log::TexCache, "V4XBUILDFAIL flips=%d fmt=%d texAddr=%08x texW=%d texH=%d status=%x",
			(int)gpuStats.totals.numFlips, (int)entry->format, gstate.getTextureAddress(0),
			gstate.getTextureWidth(0), gstate.getTextureHeight(0), (unsigned)entry->status);
		// Invalid size / corrupt display list. Drop anything we had.
		ReleaseTexture(entry, true);
		return;
	}

	int w = plan.createW > 0 ? plan.createW : 1;
	int h = plan.createH > 0 ? plan.createH : 1;

	GETextureFormat tfmt = (GETextureFormat)entry->format;
	GEPaletteFormat clutFormat = gstate.getClutPaletteFormat();
	u32 texaddr = gstate.getTextureAddress(0);
	int bufw = GetTextureBufw(0, texaddr, tfmt);

	TexDecodeFlags texDecFlags{};
	texDecFlags |= TexDecodeFlags::EXPAND32;
	if (entry->status & TexStatus::CLUT8_INDEXED) {
		texDecFlags |= TexDecodeFlags::TO_CLUT8;
	}

	std::vector<uint8_t> data((size_t)w * (size_t)h * 4);
	xsdk_log_write("V4X: buildtex flips=%d %dx%d fmt=%d texAddr=%08x bufw=%d status=%x clutFmt=%d",
		(int)gpuStats.totals.numFlips, w, h, (int)tfmt, texaddr, bufw, (unsigned)entry->status, (int)clutFormat);
	TextureAlpha alphaResult = DecodeTextureLevel(data.data(), w * 4, tfmt, clutFormat, texaddr, 0, bufw, texDecFlags);
	entry->SetAlphaStatus(alphaResult, 0);


	Draw::TextureDesc desc{};
	desc.type = Draw::TextureType::LINEAR2D;
	desc.format = Draw::DataFormat::R8G8B8A8_UNORM;
	desc.width = w;
	desc.height = h;
	desc.depth = 1;
	desc.mipLevels = 1;
	desc.generateMips = false;
	desc.swizzle = Draw::TextureSwizzle::DEFAULT;
	desc.tag = "v4x_tex";
	desc.initData.push_back(data.data());

	Draw::Texture *tex = draw_->CreateTexture(desc);
	if (!tex) {
		xsdk_log_write("V4X: TextureCache: CreateTexture failed (%dx%d fmt=%d)", w, h, (int)entry->format);
		ReleaseTexture(entry, true);
		return;
	}

	// Drop any previous texture for this entry, then take ownership of the new one.
	ReleaseTexture(entry, true);
	entry->texturePtr = tex;

	if (plan.depth > 1) {
		entry->status |= TexStatus::IS_3D;
	}
}

void TextureCacheVulkan4Xenon::GetVulkanHandles(VkImageView &imageView, VkSampler &sampler) {
	if (gstate_c.textureIsFramebuffer) {
		// ApplyTextureFramebuffer() binds the framebuffer through
		// BindFramebufferAsTexture(), which the v4x DrawContext keeps as
		// nativeView_. boundTexture_ is null in that path, so without this the
		// game draws the FMV quad with the null image view (black screen).
		imageView = (VkImageView)draw_->GetNativeObject(Draw::NativeObject::BOUND_TEXTURE0_IMAGEVIEW);
	} else if (boundTexture_) {
		imageView = (VkImageView)draw_->GetNativeObject(Draw::NativeObject::TEXTURE_VIEW, boundTexture_);
	} else {
		imageView = VK_NULL_HANDLE;
	}
	// The v4x DrawContext holds a native VkSampler for a Draw::SamplerState; use the
	// sampler chosen for the bound texture so filtering and wrapping match the GE state.
	sampler = curSampler_
		? (VkSampler)static_cast<Draw::Vulkan4XenonDrawContext *>(draw_)->GetSamplerVk(curSampler_)
		: VK_NULL_HANDLE;
}

void *TextureCacheVulkan4Xenon::GetNativeTextureView(const TexCacheEntry *entry, bool flat) const {
	(void)flat;
	return entry ? entry->texturePtr : nullptr;
}

void TextureCacheVulkan4Xenon::GetStats(StringWriter &w) {
	(void)w;
}

std::vector<std::string> TextureCacheVulkan4Xenon::DebugGetSamplerIDs() const {
	std::vector<std::string> ids;
	samplerCache_.Iterate([&](const SamplerCacheKey &key, Draw::SamplerState *sampler) {
		std::string idstr;
		key.ToString(&idstr);
		ids.push_back(idstr);
	});
	return ids;
}

std::string TextureCacheVulkan4Xenon::DebugGetSamplerString(const std::string &id, DebugShaderStringType stringType) {
	(void)stringType;
	SamplerCacheKey key;
	key.FromString(id);
	return StringFromFormat("%s/%s mag:%s min:%s mip:%s",
		key.sClamp ? "Clamp" : "Wrap",
		key.tClamp ? "Clamp" : "Wrap",
		key.magFilt ? "Linear" : "Nearest",
		key.minFilt ? "Linear" : "Nearest",
		key.mipFilt ? "Linear" : "Nearest");
}