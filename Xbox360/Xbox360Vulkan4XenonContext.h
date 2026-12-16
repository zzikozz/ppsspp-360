#pragma once

#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

#include <cstdint>

#include "Common/GPU/GraphicsContext.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/Vulkan4Xenon/thin3d_v4x.h"

class Xbox360Vulkan4XenonContext : public GraphicsContext {
public:
	Xbox360Vulkan4XenonContext() = default;
	~Xbox360Vulkan4XenonContext() override { Shutdown(); }

	bool InitFromRenderThread(std::string *errorMessage);
	void Shutdown();
	void Resize() override {}
	void Poll() override;
	Draw::DrawContext *GetDrawContext() override { return draw_; }
	void ThreadStart() override;
	void ThreadEnd() override {}
	bool ThreadFrame() override;
	void BeginFrame();
	void EndFrame();

private:
	Draw::DrawContext *draw_ = nullptr;
	uint32_t width_ = 1280;
	uint32_t height_ = 720;
	uint32_t frameCount_ = 0;
	bool initialized_ = false;
};

#endif
