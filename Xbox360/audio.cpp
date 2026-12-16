// Copyright (c) 2012- PPSSPP Project.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.
//
// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include "Common/Audio/AudioBackend.h"
#include "Common/Log.h"

extern "C" {
#include <xsdk/audio.h>
#include <xsdk/kernel.h>
#include <xsdk/log.h>
}

// The xsdk audio backend, modelled on UWP's XAudioSoundStream.cpp: a feeder
// thread pulls float stereo frames from the RenderCallback (which in the UI
// frontend is NativeMixWrapper -> NativeMix -> UI/AudioCommon's resampler plus
// UI sound effects) at 48 kHz and writes them into the 6-channel xsdk frames.
// System_AudioPushSamples etc. are provided by UI/AudioCommon.cpp; this file
// must not define them again.
class Xbox360AudioBackend : public AudioBackend {
public:
	Xbox360AudioBackend() = default;
	~Xbox360AudioBackend() override { Stop(); }

	void EnumerateDevices(std::vector<AudioDeviceDesc> *outputDevices, bool captureDevices = false) override {
		// Do nothing! Auto is the only option.
	}
	void SetRenderCallback(RenderCallback callback, void *userdata) override {
		callback_ = callback;
		userdata_ = userdata;
	}

	bool InitOutputDevice(std::string_view uniqueId, LatencyMode latencyMode, bool *reverted) override;
	int SampleRate() const override { return (int)XSDK_AUDIO_RATE_HZ; }
	int PeriodFrames() const override { return (int)XSDK_AUDIO_FRAME_SAMPLES; }
	int BufferSize() const override { return (int)XSDK_AUDIO_FRAME_SAMPLES * 4; }
private:
	void Stop();
	void ThreadMain();

	RenderCallback callback_ = nullptr;
	void *userdata_ = nullptr;

	std::thread thread_;
	std::atomic<bool> running_{};
};

bool Xbox360AudioBackend::InitOutputDevice(std::string_view uniqueId, LatencyMode latencyMode, bool *reverted) {
	(void)uniqueId;
	(void)latencyMode;
	Stop();

	*reverted = false;
	NTSTATUS st = xsdk_audio_open(0);
	if (!NT_SUCCESS(st)) {
		WARN_LOG(Log::Audio, "xsdk_audio_open failed %08x", (unsigned)st);
		return false;
	}

	running_ = true;
	thread_ = std::thread([this]() { ThreadMain(); });
	INFO_LOG(Log::Audio, "Xbox360 audio feeder started");
	return true;
}

void Xbox360AudioBackend::Stop() {
	running_ = false;
	xsdk_audio_close();
	if (thread_.joinable()) {
		thread_.join();
	}
}

void Xbox360AudioBackend::ThreadMain() {
	float mix[XSDK_AUDIO_FRAME_SAMPLES * 2];
	for (;;) {
		if (!running_) {
			return;
		}
		float *frame = nullptr;
		NTSTATUS st = xsdk_audio_next_frame(100, &frame);
		if (st == STATUS_INVALID_HANDLE || !running_) {
			return;
		}
		if (st != STATUS_SUCCESS || !frame) {
			continue;
		}

		if (callback_) {
			callback_(mix, (int)XSDK_AUDIO_FRAME_SAMPLES, (int)XSDK_AUDIO_RATE_HZ, userdata_);
		} else {
			memset(mix, 0, sizeof(mix));
		}

		for (uint32_t s = 0; s < XSDK_AUDIO_FRAME_SAMPLES; s++) {
			frame[XSDK_AUDIO_FRONT_LEFT * XSDK_AUDIO_FRAME_SAMPLES + s] = mix[s * 2];
			frame[XSDK_AUDIO_FRONT_RIGHT * XSDK_AUDIO_FRAME_SAMPLES + s] = mix[s * 2 + 1];
			frame[XSDK_AUDIO_CENTER * XSDK_AUDIO_FRAME_SAMPLES + s] = 0.0f;
			frame[XSDK_AUDIO_LOW_FREQUENCY * XSDK_AUDIO_FRAME_SAMPLES + s] = 0.0f;
			frame[XSDK_AUDIO_BACK_LEFT * XSDK_AUDIO_FRAME_SAMPLES + s] = 0.0f;
			frame[XSDK_AUDIO_BACK_RIGHT * XSDK_AUDIO_FRAME_SAMPLES + s] = 0.0f;
		}
		xsdk_audio_queue_frame();
	}
}

AudioBackend *System_CreateAudioBackend() {
	// Only one type available on Xbox 360.
	return new Xbox360AudioBackend();
}

#endif
