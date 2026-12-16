#pragma once

// Descriptor set binding slots used by the draw backends' shader generators.
// Extracted from GPU/Vulkan/DrawEngineVulkan.h so the (backend-independent)
// shader generators can reference them without pulling in the Vulkan headers,
// which are unavailable on Xbox 360 (vulkan4xenon is a separate thin3d backend).
enum {
	DRAW_BINDING_TEXTURE = 0,
	DRAW_BINDING_2ND_TEXTURE = 1,
	DRAW_BINDING_DEPAL_TEXTURE = 2,
	DRAW_BINDING_DYNUBO_BASE = 3,
	DRAW_BINDING_DYNUBO_LIGHT = 4,
	DRAW_BINDING_DYNUBO_BONE = 5,
	DRAW_BINDING_COUNT = 6,
};