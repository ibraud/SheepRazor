/*
 *  rave_gpu.cpp - Drawing for the RAVE engine on the host's GPU
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  SDL's GPU API, drawing into a texture that is read back at the end of
 *  every frame: the guest and seamless mode both take the picture from the
 *  guest frame buffer.
 *
 *  Triangles are collected with the state they were drawn in and go to the
 *  GPU in one render pass per frame. Shaders exist for Metal only so far;
 *  elsewhere Available() is false.
 */

#include "sysdeps.h"
#include "prefs.h"
#include "rave_gpu.h"

#include <map>
#include <string>
#include <vector>

#if defined(__has_include)
#if __has_include(<SDL3/SDL.h>)
#include <SDL3/SDL.h>
#endif
#endif

#if defined(SDL_VERSION_ATLEAST) && SDL_VERSION_ATLEAST(3, 2, 0)
#define RAVE_HAVE_GPU 1
#else
#define RAVE_HAVE_GPU 0
#endif

namespace rave_gpu {

#if RAVE_HAVE_GPU

namespace {

// Position goes out multiplied by w so that the GPU interpolates colours
// and texture coordinates the way the guest's 1/w asks for
const char vertex_msl[] =
	"#include <metal_stdlib>\n"
	"using namespace metal;\n"
	"struct VIn { float4 pos [[attribute(0)]]; float4 color [[attribute(1)]]; float2 uv [[attribute(2)]];\n"
	"             float3 kd [[attribute(3)]]; float3 ks [[attribute(4)]]; };\n"
	"struct VOut { float4 position [[position]]; float4 color; float2 uv; float3 kd; float3 ks;\n"
	"              float inv_w [[center_no_perspective]]; float z [[center_no_perspective]]; };\n"
	"struct VU { float4 inv_size; };\n"
	"vertex VOut main0(VIn in [[stage_in]], constant VU &u [[buffer(0)]]) {\n"
	"  VOut o;\n"
	"  float w = in.pos.w > 0.0 ? 1.0 / in.pos.w : 1.0;\n"
	"  float2 ndc = float2(in.pos.x * u.inv_size.x * 2.0 - 1.0, 1.0 - in.pos.y * u.inv_size.y * 2.0);\n"
	"  float z = clamp(in.pos.z, 0.0, 1.0);\n"
	"  o.position = float4(ndc * w, z * w, w);\n"
	"  o.color = in.color; o.uv = in.uv * w; o.kd = in.kd; o.ks = in.ks;\n"
	"  o.inv_w = in.pos.w; o.z = z;\n"
	"  return o;\n"
	"}\n";

const char fragment_msl[] =
	"#include <metal_stdlib>\n"
	"using namespace metal;\n"
	"struct VOut { float4 position [[position]]; float4 color; float2 uv; float3 kd; float3 ks;\n"
	"              float inv_w [[center_no_perspective]]; float z [[center_no_perspective]]; };\n"
	"struct FU { float4 a; float4 b; };\n"		// a: textured, texture op, alpha test, alpha reference; b: depth from 1/w
	"struct FOut { float4 color [[color(0)]]; float depth [[depth(any)]]; };\n"
	"fragment FOut main0(VOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]],\n"
	"                    constant FU &u [[buffer(0)]]) {\n"
	"  float4 c = in.color;\n"
	"  if (u.a.x > 0.5) {\n"
	"    float4 t = tex.sample(smp, in.uv);\n"
	"    int op = int(u.a.y);\n"
	"    float3 rgb = t.rgb; float a = c.a;\n"
	"    if (op & 4) rgb = t.a * t.rgb + (1.0 - t.a) * c.rgb; else a *= t.a;\n"
	"    if (op & 1) rgb *= in.kd;\n"
	"    if (op & 2) rgb += in.ks;\n"
	"    c = float4(rgb, a);\n"
	"  }\n"
	"  int f = int(u.a.z); float r = u.a.w; bool pass = true;\n"
	"  if (f == 1) pass = c.a < r; else if (f == 2) pass = c.a == r; else if (f == 3) pass = c.a <= r;\n"
	"  else if (f == 4) pass = c.a > r; else if (f == 5) pass = c.a != r; else if (f == 6) pass = c.a >= r;\n"
	"  if (!pass) discard_fragment();\n"
	"  FOut o;\n"
	"  o.color = saturate(c);\n"
	"  o.depth = u.b.x > 0.5 ? 1.0 / (1.0 + max(in.inv_w, 0.0)) : in.z;\n"
	"  return o;\n"
	"}\n";

SDL_GPUDevice *device = NULL;
bool tried = false;
std::string why_not = "not tried";
SDL_GPUShader *vertex_shader = NULL, *fragment_shader = NULL;
SDL_GPUSampler *sampler_nearest = NULL, *sampler_linear = NULL;
SDL_GPUTexture *white = NULL;
std::map<uint32, SDL_GPUGraphicsPipeline *> pipelines;

const SDL_GPUTextureFormat COLOR_FORMAT = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;	// 0xAARRGGBB as a little-endian word
const SDL_GPUTextureFormat DEPTH_FORMAT = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

struct Batch {
	State state;
	uint32 first, count;
};

struct Target {
	int w, h;
	SDL_GPUTexture *color, *depth;
	SDL_GPUTransferBuffer *download;
	SDL_GPUBuffer *vbuf;
	SDL_GPUTransferBuffer *vupload;
	uint32 vcapacity;				// Vertices the two buffers hold
	std::vector<Vertex> verts;
	std::vector<Batch> batches;
	bool clear_color, clear_depth;
	float bg[4];					// a r g b
};

std::vector<SDL_GPUTexture *> dead_textures;	// Deleted by the guest, perhaps still in a batch
std::vector<Target *> targets;

SDL_GPUShader *make_shader(const char *source, SDL_GPUShaderStage stage, uint32 samplers)
{
	SDL_GPUShaderCreateInfo ci;
	SDL_zero(ci);
	ci.code = (const Uint8 *)source;
	ci.code_size = strlen(source);
	ci.entrypoint = "main0";
	ci.format = SDL_GPU_SHADERFORMAT_MSL;
	ci.stage = stage;
	ci.num_samplers = samplers;
	ci.num_uniform_buffers = 1;
	return SDL_CreateGPUShader(device, &ci);
}

void upload_texture(SDL_GPUTexture *tex, int w, int h, const uint32 *argb)
{
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tci.size = w * h * 4;
	SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(device, &tci);
	if (!tb)
		return;
	uint32 *p = (uint32 *)SDL_MapGPUTransferBuffer(device, tb, false);
	if (p) {
		for (int i = 0; i < w * h; i++)
			p[i] = SDL_Swap32LE(argb[i]);
		SDL_UnmapGPUTransferBuffer(device, tb);
		SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
		SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
		SDL_GPUTextureTransferInfo src;
		SDL_zero(src);
		src.transfer_buffer = tb;
		src.pixels_per_row = w;
		src.rows_per_layer = h;
		SDL_GPUTextureRegion dst;
		SDL_zero(dst);
		dst.texture = tex;
		dst.w = w; dst.h = h; dst.d = 1;
		SDL_UploadToGPUTexture(pass, &src, &dst, false);
		SDL_EndGPUCopyPass(pass);
		SDL_SubmitGPUCommandBuffer(cmd);
	}
	SDL_ReleaseGPUTransferBuffer(device, tb);
}

SDL_GPUTexture *make_texture(int w, int h, SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage)
{
	SDL_GPUTextureCreateInfo ci;
	SDL_zero(ci);
	ci.type = SDL_GPU_TEXTURETYPE_2D;
	ci.format = format;
	ci.usage = usage;
	ci.width = w; ci.height = h;
	ci.layer_count_or_depth = 1;
	ci.num_levels = 1;
	ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
	return SDL_CreateGPUTexture(device, &ci);
}

bool init()
{
	if (tried)
		return device != NULL;
	tried = true;

	if (!PrefsFindBool("ravegpu")) {
		why_not = "ravegpu is off";
		return false;
	}
	const char *want = getenv("RAVE_BACKEND");
	if (want && !strcmp(want, "soft")) {
		why_not = "RAVE_BACKEND=soft";
		return false;
	}

	device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, false, NULL);
	if (!device) {
		why_not = std::string("no GPU device: ") + SDL_GetError();
		return false;
	}

	vertex_shader = make_shader(vertex_msl, SDL_GPU_SHADERSTAGE_VERTEX, 0);
	fragment_shader = make_shader(fragment_msl, SDL_GPU_SHADERSTAGE_FRAGMENT, 1);

	SDL_GPUSamplerCreateInfo si;
	SDL_zero(si);
	si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.min_filter = si.mag_filter = SDL_GPU_FILTER_NEAREST;
	sampler_nearest = SDL_CreateGPUSampler(device, &si);
	si.min_filter = si.mag_filter = SDL_GPU_FILTER_LINEAR;
	sampler_linear = SDL_CreateGPUSampler(device, &si);

	white = make_texture(1, 1, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	if (!vertex_shader || !fragment_shader || !sampler_nearest || !sampler_linear || !white) {
		why_not = std::string("GPU set-up failed: ") + SDL_GetError();
		SDL_DestroyGPUDevice(device);
		device = NULL;
		return false;
	}
	const uint32 one = 0xffffffff;
	upload_texture(white, 1, 1, &one);
	return true;
}

SDL_GPUGraphicsPipeline *pipeline_for(const State &s)
{
	const uint32 z_func = s.z_func > 8 ? 0 : s.z_func;
	const uint32 key = z_func | (s.z_write ? 16 : 0) | (s.blend == 0 ? 32 : 0);
	std::map<uint32, SDL_GPUGraphicsPipeline *>::iterator i = pipelines.find(key);
	if (i != pipelines.end())
		return i->second;

	static const SDL_GPUCompareOp ops[9] = {
		SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
		SDL_GPU_COMPAREOP_GREATER, SDL_GPU_COMPAREOP_NOT_EQUAL, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
		SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_NEVER
	};

	SDL_GPUVertexBufferDescription vb;
	SDL_zero(vb);
	vb.slot = 0;
	vb.pitch = sizeof(Vertex);
	vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
	SDL_GPUVertexAttribute at[5];
	SDL_zeroa(at);
	static const SDL_GPUVertexElementFormat formats[5] = {
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3
	};
	static const uint32 offsets[5] = { 0, 16, 32, 40, 52 };
	for (int k = 0; k < 5; k++) {
		at[k].location = k;
		at[k].format = formats[k];
		at[k].offset = offsets[k];
	}

	SDL_GPUColorTargetDescription ct;
	SDL_zero(ct);
	ct.format = COLOR_FORMAT;
	ct.blend_state.enable_blend = true;
	ct.blend_state.src_color_blendfactor = s.blend == 0 ? SDL_GPU_BLENDFACTOR_ONE : SDL_GPU_BLENDFACTOR_SRC_ALPHA;
	ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
	ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
	ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
	ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

	SDL_GPUGraphicsPipelineCreateInfo ci;
	SDL_zero(ci);
	ci.vertex_shader = vertex_shader;
	ci.fragment_shader = fragment_shader;
	ci.vertex_input_state.vertex_buffer_descriptions = &vb;
	ci.vertex_input_state.num_vertex_buffers = 1;
	ci.vertex_input_state.vertex_attributes = at;
	ci.vertex_input_state.num_vertex_attributes = 5;
	ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
	ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
	ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
	ci.rasterizer_state.enable_depth_clip = false;
	ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
	ci.depth_stencil_state.compare_op = ops[z_func];
	ci.depth_stencil_state.enable_depth_test = z_func != 0;
	ci.depth_stencil_state.enable_depth_write = z_func != 0 && s.z_write;
	ci.target_info.color_target_descriptions = &ct;
	ci.target_info.num_color_targets = 1;
	ci.target_info.depth_stencil_format = DEPTH_FORMAT;
	ci.target_info.has_depth_stencil_target = true;

	SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(device, &ci);
	if (!p)
		fprintf(stderr, "RAVE: pipeline %#x failed: %s\n", key, SDL_GetError());
	pipelines[key] = p;
	return p;
}

bool same_state(const State &a, const State &b)
{
	return a.z_func == b.z_func && a.z_write == b.z_write && a.persp_z == b.persp_z && a.blend == b.blend
		&& a.texture == b.texture && a.filter == b.filter && a.tex_op == b.tex_op
		&& a.alpha_func == b.alpha_func && a.alpha_ref == b.alpha_ref;
}

// Send what is pending to the GPU; with pixels, wait for it and read the picture back
bool flush(Target *t, uint32 *pixels)
{
	const uint32 nverts = t->verts.size();
	if (nverts > t->vcapacity) {
		if (t->vbuf) SDL_ReleaseGPUBuffer(device, t->vbuf);
		if (t->vupload) SDL_ReleaseGPUTransferBuffer(device, t->vupload);
		t->vcapacity = nverts + nverts / 2 + 3000;
		SDL_GPUBufferCreateInfo bci;
		SDL_zero(bci);
		bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
		bci.size = t->vcapacity * sizeof(Vertex);
		t->vbuf = SDL_CreateGPUBuffer(device, &bci);
		SDL_GPUTransferBufferCreateInfo tci;
		SDL_zero(tci);
		tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tci.size = bci.size;
		t->vupload = SDL_CreateGPUTransferBuffer(device, &tci);
	}

	SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
	if (!cmd)
		return false;

	if (nverts && t->vbuf && t->vupload) {
		void *p = SDL_MapGPUTransferBuffer(device, t->vupload, true);
		if (p) {
			memcpy(p, &t->verts[0], nverts * sizeof(Vertex));
			SDL_UnmapGPUTransferBuffer(device, t->vupload);
		}
		SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
		SDL_GPUTransferBufferLocation src;
		SDL_zero(src);
		src.transfer_buffer = t->vupload;
		SDL_GPUBufferRegion dst;
		SDL_zero(dst);
		dst.buffer = t->vbuf;
		dst.size = nverts * sizeof(Vertex);
		SDL_UploadToGPUBuffer(copy, &src, &dst, true);
		SDL_EndGPUCopyPass(copy);
	}

	SDL_GPUColorTargetInfo color;
	SDL_zero(color);
	color.texture = t->color;
	color.load_op = t->clear_color ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
	color.store_op = SDL_GPU_STOREOP_STORE;
	color.clear_color.a = t->bg[0]; color.clear_color.r = t->bg[1];
	color.clear_color.g = t->bg[2]; color.clear_color.b = t->bg[3];
	SDL_GPUDepthStencilTargetInfo depth;
	SDL_zero(depth);
	depth.texture = t->depth;
	depth.load_op = t->clear_depth ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
	depth.store_op = SDL_GPU_STOREOP_STORE;
	depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
	depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
	depth.clear_depth = 1.0f;
	t->clear_color = t->clear_depth = false;

	SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &color, 1, &depth);
	if (pass) {
		const float vu[4] = { 1.0f / t->w, 1.0f / t->h, 0, 0 };
		SDL_PushGPUVertexUniformData(cmd, 0, vu, sizeof(vu));
		SDL_GPUBufferBinding vb;
		SDL_zero(vb);
		vb.buffer = t->vbuf;
		if (nverts && t->vbuf)
			for (size_t i = 0; i < t->batches.size(); i++) {
				const Batch &b = t->batches[i];
				SDL_GPUGraphicsPipeline *p = pipeline_for(b.state);
				if (!p)
					continue;
				SDL_BindGPUGraphicsPipeline(pass, p);
				SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
				SDL_GPUTextureSamplerBinding ts;
				ts.texture = b.state.texture ? (SDL_GPUTexture *)b.state.texture : white;
				ts.sampler = b.state.filter ? sampler_linear : sampler_nearest;
				SDL_BindGPUFragmentSamplers(pass, 0, &ts, 1);
				const float fu[8] = {
					b.state.texture ? 1.0f : 0.0f, (float)b.state.tex_op, (float)b.state.alpha_func, b.state.alpha_ref,
					b.state.persp_z ? 1.0f : 0.0f, 0, 0, 0
				};
				SDL_PushGPUFragmentUniformData(cmd, 0, fu, sizeof(fu));
				SDL_DrawGPUPrimitives(pass, b.count, 1, b.first, 0);
			}
		SDL_EndGPURenderPass(pass);
	}
	t->verts.clear();
	t->batches.clear();

	bool ok = true;
	if (pixels) {
		SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
		SDL_GPUTextureRegion src;
		SDL_zero(src);
		src.texture = t->color;
		src.w = t->w; src.h = t->h; src.d = 1;
		SDL_GPUTextureTransferInfo dst;
		SDL_zero(dst);
		dst.transfer_buffer = t->download;
		dst.pixels_per_row = t->w;
		dst.rows_per_layer = t->h;
		SDL_DownloadFromGPUTexture(copy, &src, &dst);
		SDL_EndGPUCopyPass(copy);

		SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
		if (fence) {
			SDL_WaitForGPUFences(device, true, &fence, 1);
			SDL_ReleaseGPUFence(device, fence);
			const uint32 *p = (const uint32 *)SDL_MapGPUTransferBuffer(device, t->download, false);
			if (p) {
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
				memcpy(pixels, p, t->w * t->h * 4);
#else
				for (int i = 0; i < t->w * t->h; i++)
					pixels[i] = SDL_Swap32LE(p[i]);
#endif
				SDL_UnmapGPUTransferBuffer(device, t->download);
			} else
				ok = false;
		} else
			ok = false;
	} else
		SDL_SubmitGPUCommandBuffer(cmd);

	// Textures the guest deleted can go once nothing pending draws with them
	bool pending = false;
	for (size_t i = 0; i < targets.size(); i++)
		if (!targets[i]->batches.empty())
			pending = true;
	if (!pending) {
		for (size_t i = 0; i < dead_textures.size(); i++)
			SDL_ReleaseGPUTexture(device, dead_textures[i]);
		dead_textures.clear();
	}
	return ok;
}

}	// namespace

bool Available()
{
	return init();
}

const char *DriverName()
{
	return device ? SDL_GetGPUDeviceDriver(device) : why_not.c_str();
}

void *TargetNew(int w, int h)
{
	if (!init())
		return NULL;
	Target *t = new Target;
	t->w = w; t->h = h;
	t->color = make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
	t->depth = make_texture(w, h, DEPTH_FORMAT, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	tci.size = w * h * 4;
	t->download = SDL_CreateGPUTransferBuffer(device, &tci);
	t->vbuf = NULL; t->vupload = NULL; t->vcapacity = 0;
	t->clear_color = t->clear_depth = true;
	t->bg[0] = 1; t->bg[1] = t->bg[2] = t->bg[3] = 0;
	if (!t->color || !t->depth || !t->download) {
		fprintf(stderr, "RAVE: GPU target %dx%d failed: %s\n", w, h, SDL_GetError());
		TargetDelete(t);
		return NULL;
	}
	targets.push_back(t);
	return t;
}

void TargetDelete(void *target)
{
	Target *t = (Target *)target;
	if (!t)
		return;
	for (size_t i = 0; i < targets.size(); i++)
		if (targets[i] == t) {
			targets.erase(targets.begin() + i);
			break;
		}
	if (t->color) SDL_ReleaseGPUTexture(device, t->color);
	if (t->depth) SDL_ReleaseGPUTexture(device, t->depth);
	if (t->download) SDL_ReleaseGPUTransferBuffer(device, t->download);
	if (t->vbuf) SDL_ReleaseGPUBuffer(device, t->vbuf);
	if (t->vupload) SDL_ReleaseGPUTransferBuffer(device, t->vupload);
	delete t;
}

void *TextureNew(int w, int h, const uint32 *argb)
{
	if (!init())
		return NULL;
	SDL_GPUTexture *tex = make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	if (tex)
		upload_texture(tex, w, h, argb);
	return tex;
}

void TextureUpdate(void *texture, int w, int h, const uint32 *argb)
{
	if (texture)
		upload_texture((SDL_GPUTexture *)texture, w, h, argb);
}

void TextureDelete(void *texture)
{
	if (texture)
		dead_textures.push_back((SDL_GPUTexture *)texture);
}

void Draw(void *target, const State &state, const Vertex *v, int n)
{
	Target *t = (Target *)target;
	if (n <= 0)
		return;
	const uint32 first = t->verts.size();
	t->verts.insert(t->verts.end(), v, v + n);
	if (!t->batches.empty() && same_state(t->batches.back().state, state))
		t->batches.back().count += n;
	else {
		Batch b;
		b.state = state;
		b.first = first;
		b.count = n;
		t->batches.push_back(b);
	}
}

void Clear(void *target, bool color, bool depth, const float *argb)
{
	Target *t = (Target *)target;
	if (!t->batches.empty())
		flush(t, NULL);				// What was drawn before the clear still counts
	if (color) {
		t->clear_color = true;
		memcpy(t->bg, argb, sizeof(t->bg));
	}
	if (depth)
		t->clear_depth = true;
}

void Discard(void *target)
{
	Target *t = (Target *)target;
	t->verts.clear();
	t->batches.clear();
}

bool Finish(void *target, uint32 *pixels)
{
	return flush((Target *)target, pixels);
}

#else	// No GPU API in this build

bool Available() { return false; }
const char *DriverName() { return "no GPU API in this build"; }
void *TargetNew(int, int) { return NULL; }
void TargetDelete(void *) {}
void *TextureNew(int, int, const uint32 *) { return NULL; }
void TextureUpdate(void *, int, int, const uint32 *) {}
void TextureDelete(void *) {}
void Draw(void *, const State &, const Vertex *, int) {}
void Clear(void *, bool, bool, const float *) {}
void Discard(void *) {}
bool Finish(void *, uint32 *) { return false; }

#endif

}
