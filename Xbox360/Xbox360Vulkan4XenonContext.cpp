#include "Xbox360/Xbox360Vulkan4XenonContext.h"

#if PPSSPP_PLATFORM(XBOX360)

#include "Common/Log.h"

bool Xbox360Vulkan4XenonContext::InitFromRenderThread(std::string *errorMessage) {
	draw_ = Draw::T3DCreateVulkan4XenonContext();
	if (!draw_) {
		if (errorMessage) *errorMessage = "T3DCreateVulkan4XenonContext failed";
		return false;
	}
	draw_->SetTargetSize((int)width_, (int)height_);
	INFO_LOG(Log::G3D, "Xbox360Vulkan4XenonContext: thin3d draw=%p", draw_);
	if (!draw_->CreatePresets()) {
		if (errorMessage) *errorMessage = "Failed to compile preset shaders";
		delete draw_;
		draw_ = nullptr;
		return false;
	}
	initialized_ = true;
	return true;
}

void Xbox360Vulkan4XenonContext::Shutdown() {
	if (!initialized_) return;
	delete draw_;
	draw_ = nullptr;
	initialized_ = false;
}

void Xbox360Vulkan4XenonContext::ThreadStart() {
	std::string err;
	if (!InitFromRenderThread(&err)) {
		ERROR_LOG(Log::G3D, "Xbox360Vulkan4XenonContext init failed: %s", err.c_str());
	}
}

bool Xbox360Vulkan4XenonContext::ThreadFrame() {
	if (!initialized_ || !draw_) return false;
	draw_->BeginFrame(Draw::DebugFlags::NONE);
	draw_->BindFramebufferAsRenderTarget(draw_->GetPrimarySwapchain(), {Draw::RPAction::CLEAR, Draw::RPAction::CLEAR, Draw::RPAction::CLEAR, 0x00000000}, "boot");
	draw_->EndFrame();
	draw_->Present(Draw::PresentMode::FIFO);
	++frameCount_;
	return true;
}

void Xbox360Vulkan4XenonContext::Poll() {}

void Xbox360Vulkan4XenonContext::BeginFrame() {
	if (draw_) draw_->BeginFrame(Draw::DebugFlags::NONE);
}

void Xbox360Vulkan4XenonContext::EndFrame() {
	if (draw_) {
		static bool loggedFirst = false;
		if (!loggedFirst) {
			loggedFirst = true;
			INFO_LOG(Log::G3D, "V4X: first frame submitted for present");
		}
		// Per-frame EndFrame/Present logging disabled (adds slowdown on Xenia).
		draw_->EndFrame();
		draw_->Present(Draw::PresentMode::FIFO);
		++frameCount_;
	}
}

#endif
