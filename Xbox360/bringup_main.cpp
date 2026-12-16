// Minimal Xbox 360 bring-up: vulkan4xenon thin3d triangle draw.
// Build target: PPSSPPXbox360Bringup
#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

#include <cstdint>
#include <cstring>

extern "C" {
#include <xsdk/log.h>
}

#include "Common/GPU/thin3d.h"
#include "Common/GPU/Vulkan4Xenon/thin3d_v4x.h"

extern "C" {
extern const uint32_t ppsspp_bringup_triangle_vert_spirv[];
extern const uint32_t ppsspp_bringup_triangle_frag_spirv[];
extern const uint32_t ppsspp_bringup_triangle_vert_spirv_bytes;
extern const uint32_t ppsspp_bringup_triangle_frag_spirv_bytes;
}

struct Vertex {
	float x, y, z, w;
	float r, g, b, a;
};

int main(void) {
	xsdk_log_write("PPSSPP Xbox360 bringup: thin3d_v4x triangle");

	Draw::Vulkan4XenonDrawContext *draw = Draw::T3DCreateVulkan4XenonContext();
	if (!draw) { xsdk_log_write("T3DCreateVulkan4XenonContext failed"); return 1; }
	draw->SetTargetSize(1280, 720);

	using namespace Draw;
	ShaderModule *vs = draw->CreateShaderModule(ShaderStage::Vertex, ShaderLanguage::GLSL_VULKAN,
		(const uint8_t *)ppsspp_bringup_triangle_vert_spirv, ppsspp_bringup_triangle_vert_spirv_bytes, "bringup_vs");
	ShaderModule *fs = draw->CreateShaderModule(ShaderStage::Fragment, ShaderLanguage::GLSL_VULKAN,
		(const uint8_t *)ppsspp_bringup_triangle_frag_spirv, ppsspp_bringup_triangle_frag_spirv_bytes, "bringup_fs");
	if (!vs || !fs) { xsdk_log_write("shader module creation failed vs=%p fs=%p", vs, fs); return 2; }

	InputLayoutDesc ilDesc{};
	ilDesc.stride = sizeof(Vertex);
	ilDesc.attributes = {
		{ 0, DataFormat::R32G32B32A32_FLOAT, 0 },
		{ 1, DataFormat::R32G32B32A32_FLOAT, 16 },
	};
	InputLayout *il = draw->CreateInputLayout(ilDesc);

	BlendStateDesc bsDesc{}; bsDesc.enabled = false; bsDesc.colorMask = 0xF;
	DepthStencilStateDesc dsDesc{};
	RasterStateDesc rsDesc{}; rsDesc.cull = CullMode::NONE; rsDesc.frontFace = Facing::CCW;
	BlendState *bs = draw->CreateBlendState(bsDesc);
	DepthStencilState *dss = draw->CreateDepthStencilState(dsDesc);
	RasterState *rs = draw->CreateRasterState(rsDesc);

	PipelineDesc pDesc{};
	pDesc.prim = Primitive::TRIANGLE_LIST;
	pDesc.shaders = { vs, fs };
	pDesc.inputLayout = il;
	pDesc.depthStencil = dss;
	pDesc.blend = bs;
	pDesc.raster = rs;
	pDesc.uniformDesc = nullptr;
	Pipeline *pipeline = draw->CreateGraphicsPipeline(pDesc, "bringup_triangle");
	if (!pipeline) { xsdk_log_write("pipeline creation failed"); return 3; }

	Vertex verts[3] = {
		{  0.0f, -0.75f, 0.0f, 1.0f, 1,0,0,1 },
		{ -0.75f, 0.75f, 0.0f, 1.0f, 0,1,0,1 },
		{  0.75f, 0.75f, 0.0f, 1.0f, 0,0,1,1 },
	};
	Buffer *vb = draw->CreateBuffer(sizeof(verts), BufferUsageFlag::VERTEXDATA | BufferUsageFlag::DYNAMIC);
	draw->UpdateBuffer(vb, (const uint8_t *)verts, 0, sizeof(verts), Draw::UPDATE_DISCARD);

	xsdk_log_write("bringup: entering draw loop");
	for (int i = 0; i < 600; ++i) {
		draw->BeginFrame(DebugFlags::NONE);
		draw->BindFramebufferAsRenderTarget(nullptr, { RPAction::CLEAR, RPAction::DONT_CARE, RPAction::DONT_CARE, 0xFF103060u, 0.0f, 0, "bringup" }, "bringup");
		draw->SetViewport({ 0, 0, 1280, 720, 0, 1 });
		draw->SetScissorRect(0, 0, 1280, 720);
		draw->BindPipeline(pipeline);
		draw->BindVertexBuffer(vb, 0);
		draw->Draw(3, 0);
		draw->EndFrame();
		draw->Present(PresentMode::FIFO);
	}

	vb->Release();
	pipeline->Release();
	rs->Release();
	dss->Release();
	bs->Release();
	il->Release();
	fs->Release();
	vs->Release();
	delete draw;
	xsdk_log_write("bringup done");
	return 0;
}

#endif
