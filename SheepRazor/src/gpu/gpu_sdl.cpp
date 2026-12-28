/*
 *  gpu_sdl.cpp - Drawing on the host's GPU through SDL's GPU API
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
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
 *  GPU in one render pass per frame. The shaders are written once in HLSL
 *  (tools/gpu/shaders) and compiled ahead of time into gpu_shaders.h.
 */

#include "sysdeps.h"
#include "gpu.h"
#include "gpu_overlap.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <stdlib.h>
#include <string>
#include <time.h>
#include <vector>

// The build's own choice of SDL (USE_SDL3, from configure or the Xcode
// project), not whichever headers are installed: an SDL2 build on a
// machine that also has SDL3's headers links no SDL3 library. The
// version test stays inside: with no SDL header, SDL_VERSION_ATLEAST is
// not a macro and the preprocessor cannot read the call.
#if defined(USE_SDL3)
#include <SDL3/SDL.h>
#if SDL_VERSION_ATLEAST(3, 2, 0)
#define GPU_HAVE_SDL 1
#endif
#endif
#ifndef GPU_HAVE_SDL
#define GPU_HAVE_SDL 0
#endif

namespace gpu {

#if GPU_HAVE_SDL

namespace {

// The shaders, compiled for each kind of GPU from tools/gpu/shaders
#include "gpu_shaders.h"

SDL_GPUDevice *device = NULL;
bool tried = false;
std::string why_not = "not tried";
std::string forbidden;				// Forbid()'s reason
SDL_GPUShaderFormat shader_format = SDL_GPU_SHADERFORMAT_INVALID;
SDL_GPUShader *vertex_shader = NULL, *fragment_shader = NULL;
// The fragment shader's variants (tools/gpu/mkshaders.py compiles the one
// source seven ways): as it is; with 3D textures sampled by hand
// (VOLUME_BY_HAND); for units that are combiners (COMBINERS, State's
// TEXOP_COMBINE); with both; without every part that most draws do not
// need (LEAN); and the first and the third without sampling by hand
// (SAMPLERS_ONLY). The numbers go in the pipeline's key (pipeline_key()).
enum { FRAGMENT_PLAIN = 0, FRAGMENT_VOLUME = 1, FRAGMENT_COMBINE = 2, FRAGMENT_COMBINE_VOLUME = 3, FRAGMENT_LEAN = 4,
	FRAGMENT_SAMPLED = 5, FRAGMENT_COMBINE_SAMPLED = 6, FRAGMENT_VARIANTS = 7 };
// The lean fragment shader, for the draws lean_draw() names: it gives them
// the colours the first one would, and costs a fraction a pixel. NULL where
// there is none, and those draws then take the first.
SDL_GPUShader *fragment_shader_lean = NULL;
// The first shader and the combiners' without sampling by hand, for the
// draws sampled_draw() names; NULL where there are none, and those draws
// then take the first shader or the combiners'
SDL_GPUShader *fragment_shader_sampled = NULL;
SDL_GPUShader *combine_shader_sampled = NULL;
// The fragment shader that also samples 3D textures by hand, for the draws
// that have one to sample so (see volume_by_hand()); NULL where there is none
SDL_GPUShader *fragment_shader_volume = NULL;
SDL_GPUShader *combine_shader = NULL;		// The fragment shader for units that are combiners
// For combiners with a 3D texture sampled by hand: made at the first draw
// that needs it (see combine_volume_now())
SDL_GPUShader *combine_shader_volume = NULL;
bool combine_volume_tried = false;
// A sampler's key: the sample bits and filter, the levels, and the level of detail's range
struct SamplerKey {
	uint32 bits;
	float min_lod, max_lod;
	bool operator<(const SamplerKey &o) const
	{
		return bits != o.bits ? bits < o.bits : min_lod != o.min_lod ? min_lod < o.min_lod : max_lod < o.max_lod;
	}
};
std::map<SamplerKey, SDL_GPUSampler *> samplers;
SDL_GPUTexture *white = NULL;
SDL_GPUTexture *white_volume = NULL;	// What the 3D samplers read where no 3D texture is drawn
// Zeros for the vertex shader's second buffer (VertexMore), which the
// draws that give none read: room for zero_capacity vertices
SDL_GPUBuffer *zero_more = NULL;
uint32 zero_capacity = 0;
std::map<uint64, SDL_GPUGraphicsPipeline *> pipelines;
// The most batches flush() puts in one command buffer, 0 for no limit. On
// Direct3D 12 each batch writes its samplers into the command buffer's
// sampler heap, which holds 2048 (the most a heap the shaders see may
// hold). When it fills, SDL takes a new pair of heaps, the other for 65536
// views, and gives them back only when the command buffer is done: a
// frame of 43,000 batches took 126 pairs, more than a 32-bit emulator had
// room for, and SDL then read through a null heap. (It also looks for room
// only before a write: the 342nd batch's 6 samplers ran 4 past the end.)
// With no more batches than fill one sampler heap, a command buffer needs
// one pair, and flush() has no more than three at once (SentParts).
size_t batches_per_command = 0;

const SDL_GPUTextureFormat COLOR_FORMAT = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;	// 0xAARRGGBB as a little-endian word
const SDL_GPUTextureFormat DEPTH_FORMAT = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
// Depth with 8 stencil bits: the first of these the device makes targets
// of. Some GPUs (the Raspberry Pi 5's, for one) have no 32-bit float depth
// with a stencil, and a 24-bit depth is then what a stencil costs.
const SDL_GPUTextureFormat STENCIL_DEPTH_FORMATS[] = {
	SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT, SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT
};
SDL_GPUTextureFormat stencil_depth_format = SDL_GPU_TEXTUREFORMAT_INVALID;	// INVALID: no target has a stencil

struct Batch {
	State state;
	uint32 first, count;
	// A logic op that reads the target: these pixels of it are copied for
	// the shader to read before the batch is drawn
	bool copy_first;
	Box copy;
	// state.cover: the vertices are pairs, a Vertex and its Cover, and
	// 'first' and 'count' count both
	bool more;		// Some vertex of the batch came with a VertexMore (see lean_draw())
};

struct Target {
	int w, h;
	SDL_GPUTexture *color, *depth;
	SDL_GPUTexture *copy;			// Of 'color', for the logic ops; NULL until one is drawn
	bool stencil;					// The depth texture has stencil bits (stencil_depth_format)
	SDL_GPUTransferBuffer *download;
	SDL_GPUBuffer *vbuf;
	SDL_GPUTransferBuffer *vupload;
	uint32 vcapacity;				// Vertices the two buffers hold
	std::vector<Vertex> verts;
	// Empty, or as many as verts when a batch came with them: zeros for the
	// vertices of the batches that did not
	std::vector<VertexMore> more;
	SDL_GPUBuffer *mbuf;
	SDL_GPUTransferBuffer *mupload;
	uint32 mcapacity;
	bool more_bound;				// This flush's batches read mbuf, not zero_more
	std::vector<Batch> batches;
	bool clear_color, clear_depth, clear_stencil;
	uint8 stencil_value;			// What clear_stencil clears to
	float bg[4];					// a r g b
	SDL_GPUFence *fence;			// A read-back FinishLater() sent, not yet waited for
	bool borrowed_depth;			// 'depth' is another target's (TargetNewColor): not this one's to release
	// The part of the picture the download buffer holds, or will once
	// 'fence' is waited for: down_w by down_h at down_x, down_y, in rows of
	// down_row words. down_held while nothing has been drawn or cleared
	// since it was sent for.
	int down_x, down_y, down_w, down_h, down_row;
	bool down_held;
	// Nothing has been drawn or cleared since the last Wait(); and the part
	// read since then (ahead_w 0: none), which the next Wait() reads back
	bool waited;
	int ahead_x, ahead_y, ahead_w, ahead_h;
};

std::vector<SDL_GPUTexture *> dead_textures;	// Deleted by the guest, perhaps still in a batch
std::vector<Target *> targets;

// The vertex shader, or a variant of the fragment shader (a FRAGMENT_ value)
SDL_GPUShader *make_shader(SDL_GPUShaderFormat format, bool vertex, uint32 samplers, int variant = FRAGMENT_PLAIN)
{
	SDL_GPUShaderCreateInfo ci;
	SDL_zero(ci);
	ci.format = format;
	ci.entrypoint = "main";
	if (format == SDL_GPU_SHADERFORMAT_MSL) {
		const char *const sources[FRAGMENT_VARIANTS] = {fragment_msl, fragment_volume_msl, fragment_combine_msl,
			fragment_combine_volume_msl, fragment_lean_msl, fragment_sampled_msl, fragment_combine_sampled_msl};
		const char *source = vertex ? vertex_msl : sources[variant];
		ci.code = (const Uint8 *)source;
		ci.code_size = strlen(source);
		ci.entrypoint = "main0";			// spirv-cross's name for it
	} else if (format == SDL_GPU_SHADERFORMAT_SPIRV) {
		static const struct { const unsigned char *code; size_t size; } spirv[FRAGMENT_VARIANTS] = {
			{fragment_spirv, sizeof(fragment_spirv)}, {fragment_volume_spirv, sizeof(fragment_volume_spirv)},
			{fragment_combine_spirv, sizeof(fragment_combine_spirv)},
			{fragment_combine_volume_spirv, sizeof(fragment_combine_volume_spirv)},
			{fragment_lean_spirv, sizeof(fragment_lean_spirv)}, {fragment_sampled_spirv, sizeof(fragment_sampled_spirv)},
			{fragment_combine_sampled_spirv, sizeof(fragment_combine_sampled_spirv)}
		};
		ci.code = vertex ? vertex_spirv : spirv[variant].code;
		ci.code_size = vertex ? sizeof(vertex_spirv) : spirv[variant].size;
#if RAVE_SHADERS_HAVE_DXIL
	} else if (format == SDL_GPU_SHADERFORMAT_DXIL) {
		ci.code = vertex ? vertex_dxil : fragment_dxil;
		ci.code_size = vertex ? sizeof(vertex_dxil) : sizeof(fragment_dxil);
		if (!vertex && variant == FRAGMENT_VOLUME) {
#if RAVE_SHADERS_DXIL_VOLUME
			ci.code = fragment_volume_dxil;
			ci.code_size = sizeof(fragment_volume_dxil);
#else
			return NULL;
#endif
		}
		if (!vertex && variant == FRAGMENT_COMBINE) {
#if RAVE_SHADERS_DXIL_COMBINE
			ci.code = fragment_combine_dxil;
			ci.code_size = sizeof(fragment_combine_dxil);
#else
			return NULL;
#endif
		}
		if (!vertex && variant == FRAGMENT_COMBINE_VOLUME) {
#if RAVE_SHADERS_DXIL_COMBINE && RAVE_SHADERS_DXIL_VOLUME
			ci.code = fragment_combine_volume_dxil;
			ci.code_size = sizeof(fragment_combine_volume_dxil);
#else
			return NULL;
#endif
		}
		if (!vertex && variant == FRAGMENT_LEAN) {
#if RAVE_SHADERS_DXIL_LEAN
			ci.code = fragment_lean_dxil;
			ci.code_size = sizeof(fragment_lean_dxil);
#else
			return NULL;
#endif
		}
		if (!vertex && variant == FRAGMENT_SAMPLED) {
#if RAVE_SHADERS_DXIL_SAMPLED
			ci.code = fragment_sampled_dxil;
			ci.code_size = sizeof(fragment_sampled_dxil);
#else
			return NULL;
#endif
		}
		if (!vertex && variant == FRAGMENT_COMBINE_SAMPLED) {
#if RAVE_SHADERS_DXIL_SAMPLED && RAVE_SHADERS_DXIL_COMBINE
			ci.code = fragment_combine_sampled_dxil;
			ci.code_size = sizeof(fragment_combine_sampled_dxil);
#else
			return NULL;
#endif
		}
#endif
	} else
		return NULL;
	ci.stage = vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
	ci.num_samplers = samplers;
	ci.num_uniform_buffers = 1;
	return SDL_CreateGPUShader(device, &ci);
}

// Texture uploads wait in one transfer buffer, the ring, and go to the GPU
// at the head of the next command buffer (acquire()), in the order they were
// asked for. A transfer buffer and a command buffer for each upload took 0.1
// to 0.3 ms on Direct3D 12 and Vulkan, most of it in making the transfer
// buffer. Each upload is written after the one before, also while the GPU
// may still be reading those before it, which are not written again; when
// the ring is full, mapping it again cycles it, and SDL hands out one the
// GPU has done with.
struct Staged {
	SDL_GPUTexture *texture;
	uint32 offset;					// In the ring
	int level, x, y, z, w, h, d;
};
std::vector<Staged> staged;
SDL_GPUTransferBuffer *ring = NULL;
uint32 ring_size = 0, ring_used = 0;
uint8 *ring_map = NULL;				// While uploads gather
const uint32 RING_FIRST = 4 << 20;	// A 1024 by 1024 texture
const uint32 RING_MOST = 16 << 20;	// A 2048 by 2048 level: a larger upload has a transfer buffer of its own
const uint32 STAGE_ALIGN = 512;		// Direct3D 12's for the start of a texture's data

void stage_region(SDL_GPUCopyPass *pass, SDL_GPUTransferBuffer *tb, const Staged &s)
{
	SDL_GPUTextureTransferInfo src;
	SDL_zero(src);
	src.transfer_buffer = tb;
	src.offset = s.offset;
	src.pixels_per_row = s.w;
	src.rows_per_layer = s.h;
	SDL_GPUTextureRegion dst;
	SDL_zero(dst);
	dst.texture = s.texture;
	dst.mip_level = s.level;
	dst.x = s.x; dst.y = s.y; dst.z = s.z;
	dst.w = s.w; dst.h = s.h; dst.d = s.d;
	SDL_UploadToGPUTexture(pass, &src, &dst, false);
}

// The uploads waiting, into cmd; with no cmd, only unmaps the ring
void encode_staged(SDL_GPUCommandBuffer *cmd)
{
	if (ring_map) {
		SDL_UnmapGPUTransferBuffer(device, ring);
		ring_map = NULL;
	}
	if (staged.empty() || !cmd)
		return;
	SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
	for (size_t i = 0; i < staged.size(); i++)
		stage_region(pass, ring, staged[i]);
	SDL_EndGPUCopyPass(pass);
	staged.clear();
}

// A command buffer was taken since Wait() last waited for the GPU: every
// command buffer this module sends is taken through acquire()
bool sent_since_wait = false;

// Every command buffer starts with the uploads waiting, so that the GPU
// takes them before anything sent after them
SDL_GPUCommandBuffer *acquire()
{
	SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
	if (cmd) {
		sent_since_wait = true;
		encode_staged(cmd);
	}
	return cmd;
}

// Room in the ring for 'size' bytes, mapped: false if there is none to be had
bool ring_room(uint64 size)
{
	if (size > RING_MOST)
		return false;
	if (ring_map && ring_used + size <= ring_size)
		return true;
	// What is past the last upload has not been given to the GPU
	bool cycle = !ring || ring_used + size > ring_size;
	if (ring_map) {					// Full: the uploads in it go first
		if (SDL_GPUCommandBuffer *cmd = acquire())
			SDL_SubmitGPUCommandBuffer(cmd);
		else
			return false;
		cycle = true;
	}
	if (size > ring_size) {
		if (ring)
			SDL_ReleaseGPUTransferBuffer(device, ring);
		ring_size = RING_FIRST;
		while (ring_size < size)
			ring_size *= 2;
		SDL_GPUTransferBufferCreateInfo tci;
		SDL_zero(tci);
		tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tci.size = ring_size;
		ring = SDL_CreateGPUTransferBuffer(device, &tci);
		if (!ring) {
			ring_size = 0;
			return false;
		}
	}
	ring_map = (uint8 *)SDL_MapGPUTransferBuffer(device, ring, cycle);
	if (cycle)
		ring_used = 0;
	return ring_map != NULL;
}

// Where an upload of n texels is written, between upload_begin() and
// upload_end(): the ring, or a transfer buffer of its own
struct Upload {
	SDL_GPUTransferBuffer *own;
	uint32 offset;
};

// Room for n texels, mapped, for upload_end(), or NULL
uint32 *upload_begin(Upload &u, size_t n)
{
	const uint64 size = (uint64)n * 4;
	if (ring_room(size)) {
		u.own = NULL;
		u.offset = ring_used;
		ring_used = (uint32)((ring_used + size + STAGE_ALIGN - 1) & ~(uint64)(STAGE_ALIGN - 1));
		return (uint32 *)(ring_map + u.offset);
	}
	// Too large for the ring, or no ring
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tci.size = (Uint32)size;
	u.own = size <= 0xffffffffu ? SDL_CreateGPUTransferBuffer(device, &tci) : NULL;
	u.offset = 0;
	if (!u.own)
		return NULL;
	uint32 *p = (uint32 *)SDL_MapGPUTransferBuffer(device, u.own, false);
	if (!p) {
		SDL_ReleaseGPUTransferBuffer(device, u.own);
		u.own = NULL;
	}
	return p;
}

// What upload_begin() mapped, into d images of w by h of a level, at (x, y)
// from image z on: waiting in the ring, or at once after the uploads waiting
void upload_end(const Upload &u, SDL_GPUTexture *tex, int level, int x, int y, int w, int h, int z, int d)
{
	const Staged s = { tex, u.offset, level, x, y, z, w, h, d };
	if (!u.own) {
		staged.push_back(s);
		return;
	}
	SDL_UnmapGPUTransferBuffer(device, u.own);
	if (SDL_GPUCommandBuffer *cmd = acquire()) {
		SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
		stage_region(pass, u.own, s);
		SDL_EndGPUCopyPass(pass);
		SDL_SubmitGPUCommandBuffer(cmd);
	}
	SDL_ReleaseGPUTransferBuffer(device, u.own);
}

void swap_into(uint32 *to, const uint32 *argb, size_t n)
{
	for (size_t i = 0; i < n; i++)
		to[i] = SDL_Swap32LE(argb[i]);
}

// Pictures put side by side along a row of a texture (TextureUpdateFresh)
// gather here, and go to the GPU as one upload of the rectangle they span
// before the next draws are sent, or when a picture goes elsewhere. On a
// Raspberry Pi 5's V3D each copy into a texture took some 47 us of the GPU's
// time, however small, and a draw some 10 us.
struct Gathered {
	struct Part {
		int x, w, h;
		size_t at;					// In pixels
	};
	SDL_GPUTexture *texture;		// NULL while none are
	int x0, x1, y, h;				// The rectangle they span
	std::vector<Part> parts;
	std::vector<uint32> pixels;		// As the caller gave them
};
Gathered gathered = { NULL, 0, 0, 0, 0 };
const uint64 GATHER_MOST = 4 << 20;	// Bytes

// The pictures gathered, as one upload. Below a picture shorter than the
// tallest the rectangle's texels are made 0.
void gather_send()
{
	SDL_GPUTexture *tex = gathered.texture;
	if (!tex)
		return;
	gathered.texture = NULL;
	const int x0 = gathered.x0, y = gathered.y, w = gathered.x1 - gathered.x0, h = gathered.h;
	const std::vector<Gathered::Part> &parts = gathered.parts;
	Upload u;
	if (uint32 *map = upload_begin(u, (size_t)w * h)) {
		uint32 *to = map;			// In order, as the buffer may not be cached
		for (int r = 0; r < h; r++)
			for (size_t i = 0; i < parts.size(); i++) {
				const Gathered::Part &p = parts[i];
				if (r < p.h)
					swap_into(to, &gathered.pixels[p.at + (size_t)r * p.w], (size_t)p.w);
				else
					memset(to, 0, (size_t)p.w * 4);
				to += p.w;
			}
		upload_end(u, tex, 0, x0, y, w, h, 0, 1);
	}
	gathered.parts.clear();
	gathered.pixels.clear();
}

// d images of w by h into a level, at (x, y) from image z on: d is 1 and z 0 for a 2D texture
void upload_texture(SDL_GPUTexture *tex, int level, int x, int y, int w, int h, const uint32 *argb, int z = 0, int d = 1)
{
	if (tex == gathered.texture)
		gather_send();				// In the order asked for
	Upload u;
	if (uint32 *map = upload_begin(u, (size_t)w * h * d)) {
		swap_into(map, argb, (size_t)w * h * d);
		upload_end(u, tex, level, x, y, w, h, z, d);
	}
}

// With a depth, a 3D texture
SDL_GPUTexture *make_texture(int w, int h, SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage, int levels = 1, int depth = 0)
{
	SDL_GPUTextureCreateInfo ci;
	SDL_zero(ci);
	ci.type = depth ? SDL_GPU_TEXTURETYPE_3D : SDL_GPU_TEXTURETYPE_2D;
	ci.format = format;
	ci.usage = usage;
	ci.width = w; ci.height = h;
	ci.layer_count_or_depth = depth ? depth : 1;
	ci.num_levels = levels;
	ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
	return SDL_CreateGPUTexture(device, &ci);
}

// Texture units the shaders for a format sample: the DXIL in the header
// may predate unit 1 (see RAVE_SHADERS_DXIL_UNITS)
int units_for(SDL_GPUShaderFormat format)
{
	return format == SDL_GPU_SHADERFORMAT_DXIL && !RAVE_SHADERS_DXIL_UNITS ? 1 : 2;
}

// Whether the shaders for a format have the 3D samplers and read the
// second vertex buffer: the DXIL in the header may predate them (see
// RAVE_SHADERS_DXIL_MORE)
bool more_for(SDL_GPUShaderFormat format)
{
	return !(format == SDL_GPU_SHADERFORMAT_DXIL && !RAVE_SHADERS_DXIL_MORE);
}

// Whether the fragment shader for 'format' draws combiners (State's
// TEXOP_COMBINE): the same, for DXIL that predates them (see
// RAVE_SHADERS_DXIL_COMBINE)
bool combine_for(SDL_GPUShaderFormat format)
{
	return !(format == SDL_GPU_SHADERFORMAT_DXIL && !RAVE_SHADERS_DXIL_COMBINE);
}

// The fragment shader that draws combiners is made apart from the others:
// most programs never draw one, and every other draw keeps the smaller
// shader. Metal compiles it from source, which takes most of a second the
// first time a build runs (the system keeps the result), so it is made on
// a thread of its own once PrepareCombiners() has asked for it, and
// combine_shader_now() waits for that thread where a draw comes first.
//
// The thread calls SDL_CreateGPUShader() and nothing else, while this
// module's thread goes on using the device. In every back end that call
// reads the device and writes only the new shader (Metal: a library and a
// function from the device, which Metal lets any thread ask for; Vulkan: a
// shader module; Direct3D 12: a copy of the bytes). combine_shader and
// combine_shader_sampled are written by the thread alone and read only
// after it has been waited for.
bool combine_asked = false;				// PrepareCombiners() was called
bool combine_tried = false;				// The shader was made, or its thread started
SDL_Thread *combine_thread = NULL;		// Making it now; NULL once waited for

// Both shaders for combiners: the one most of their draws take first
void make_combine_shaders()
{
	combine_shader_sampled = make_shader(shader_format, false, 6, FRAGMENT_COMBINE_SAMPLED);
	combine_shader = make_shader(shader_format, false, 6, FRAGMENT_COMBINE);
}

int combine_thread_main(void *)
{
	make_combine_shaders();
	return 0;
}

// Starts making the shader, if it was asked for and there is a device
void combine_shader_start()
{
	if (combine_tried || !combine_asked || !device || !combine_for(shader_format))
		return;
	combine_tried = true;
	combine_thread = SDL_CreateThread(combine_thread_main, "GPU combiner shader", NULL);
	if (!combine_thread)
		make_combine_shaders();
}

// The shader, made by now: NULL if it cannot be made
SDL_GPUShader *combine_shader_now()
{
	if (combine_thread) {
		SDL_WaitThread(combine_thread, NULL);		// A draw that comes before the shader waits for it
		combine_thread = NULL;
	} else if (!combine_tried) {
		combine_tried = true;						// Nobody asked beforehand
		if (combine_for(shader_format))
			make_combine_shaders();
	} else
		return combine_shader;
	if (!combine_shader)
		fprintf(stderr, "GPU: no shader for texture combiners: they are drawn as GL_MODULATE\n");
	return combine_shader;
}

// Whether a state's units are drawn as combiners
bool draws_combiners(const State &s)
{
	return (s.tex_op & TEXOP_COMBINE) && combine_shader_now();
}

// The buffer of zeros that stands in for VertexMore, for at least nverts vertices
void reserve_zero_more(uint32 nverts)
{
	if (nverts <= zero_capacity && zero_more)
		return;
	if (zero_more)
		SDL_ReleaseGPUBuffer(device, zero_more);
	zero_capacity = nverts + nverts / 2 + 3000;
	SDL_GPUBufferCreateInfo bci;
	SDL_zero(bci);
	bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
	bci.size = zero_capacity * sizeof(VertexMore);
	zero_more = SDL_CreateGPUBuffer(device, &bci);
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tci.size = bci.size;
	SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(device, &tci);
	if (!zero_more || !tb) {
		zero_capacity = 0;
		if (tb)
			SDL_ReleaseGPUTransferBuffer(device, tb);
		return;
	}
	if (void *p = SDL_MapGPUTransferBuffer(device, tb, false)) {
		memset(p, 0, bci.size);
		SDL_UnmapGPUTransferBuffer(device, tb);
	}
	SDL_GPUCommandBuffer *cmd = acquire();
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	SDL_GPUTransferBufferLocation src;
	SDL_zero(src);
	src.transfer_buffer = tb;
	SDL_GPUBufferRegion dst;
	SDL_zero(dst);
	dst.buffer = zero_more;
	dst.size = bci.size;
	SDL_UploadToGPUBuffer(copy, &src, &dst, false);
	SDL_EndGPUCopyPass(copy);
	SDL_SubmitGPUCommandBuffer(cmd);
	SDL_ReleaseGPUTransferBuffer(device, tb);
}

void ahead_start();

bool init()
{
	if (tried)
		return device != NULL;
	tried = true;

	if (!forbidden.empty()) {
		why_not = forbidden;
		return false;
	}

	// Offer every form the shaders exist in; the device says which it takes
	SDL_GPUShaderFormat have = SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_SPIRV;
#if RAVE_SHADERS_HAVE_DXIL
	have |= SDL_GPU_SHADERFORMAT_DXIL;
#endif
	device = SDL_CreateGPUDevice(have, false, NULL);
	if (!device) {
		why_not = std::string("no GPU device: ") + SDL_GetError();
		return false;
	}
	const SDL_GPUShaderFormat takes = SDL_GetGPUShaderFormats(device);
	const SDL_GPUShaderFormat format = (takes & SDL_GPU_SHADERFORMAT_MSL) ? SDL_GPU_SHADERFORMAT_MSL
		: (takes & SDL_GPU_SHADERFORMAT_DXIL & have) ? SDL_GPU_SHADERFORMAT_DXIL
		: (takes & SDL_GPU_SHADERFORMAT_SPIRV) ? SDL_GPU_SHADERFORMAT_SPIRV : SDL_GPU_SHADERFORMAT_INVALID;
	shader_format = format;

	const int units = units_for(format);
	vertex_shader = make_shader(format, true, 0);
	// Besides the units' 2D textures: their 3D textures, the copy of the
	// target that logic ops read and the picture over the pixels
	fragment_shader = make_shader(format, false, more_for(format) ? 6 : units);
	if (more_for(format)) {
		fragment_shader_volume = make_shader(format, false, 6, FRAGMENT_VOLUME);
		fragment_shader_lean = make_shader(format, false, 6, FRAGMENT_LEAN);
		fragment_shader_sampled = make_shader(format, false, 6, FRAGMENT_SAMPLED);
	}

	white = make_texture(1, 1, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	if (more_for(format))
		white_volume = make_texture(1, 1, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER, 1, 1);
	if (!vertex_shader || !fragment_shader || !white || (more_for(format) && !white_volume)) {
		why_not = std::string("GPU set-up failed: ") + SDL_GetError();
		SDL_DestroyGPUDevice(device);
		device = NULL;
		return false;
	}
	const uint32 one = 0xffffffff;
	upload_texture(white, 0, 0, 0, 1, 1, &one);
	if (white_volume)
		upload_texture(white_volume, 0, 0, 0, 1, 1, &one);
	for (SDL_GPUTextureFormat f : STENCIL_DEPTH_FORMATS)
		if (stencil_depth_format == SDL_GPU_TEXTUREFORMAT_INVALID
			&& SDL_GPUTextureSupportsFormat(device, f, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
			stencil_depth_format = f;
	// As many batches as fill one sampler heap, with the samplers draw_batch() binds
	batches_per_command = SDL_strcmp(SDL_GetGPUDeviceDriver(device), "direct3d12") == 0
		? 2048 / (more_for(format) ? 6 : units) : 0;
	ahead_start();
	combine_shader_start();
	return true;
}

// The sampler for a texture's sample bits, filter and levels, and the
// range its level of detail is kept in
SDL_GPUSampler *sampler_for(uint32 given, bool filter, uint32 levels, float min_lod, float max_lod)
{
	const uint32 sample = (given & SAMPLE_GIVEN) ? given : filter ? (uint32)SAMPLE_MIN_LINEAR : 0;
	const bool mip = (sample & (SAMPLE_MIP_NEAREST | SAMPLE_MIP_LINEAR)) != 0;
	const uint32 max_level = mip ? levels : 0;
	if (!mip || !(min_lod > 0))
		min_lod = 0;
	if (!mip || !(max_lod < (float)max_level))
		max_lod = (float)max_level;
	if (max_lod < min_lod)
		max_lod = min_lod;
	// With no mipmaps the one level is drawn through the minifying filter
	// where the texture is made smaller. A sampler whose level of detail
	// stops at 0 never finds that it is, and magnifies throughout; one that
	// goes to a quarter does, and still rounds to level 0.
	if (!mip)
		max_lod = 0.25f;
	const SamplerKey key = {(sample & 0x7f) | (filter ? 0x100 : 0) | (max_level << 16), min_lod, max_lod};
	std::map<SamplerKey, SDL_GPUSampler *>::iterator i = samplers.find(key);
	if (i != samplers.end())
		return i->second;

	SDL_GPUSamplerCreateInfo si;
	SDL_zero(si);
	si.mag_filter = filter ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
	si.min_filter = (sample & SAMPLE_MIN_LINEAR) ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
	si.mipmap_mode = (sample & SAMPLE_MIP_LINEAR) ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
	si.address_mode_u = (sample & SAMPLE_CLAMP_S) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.address_mode_v = (sample & SAMPLE_CLAMP_T) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.address_mode_w = (sample & SAMPLE_CLAMP_R) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.min_lod = min_lod;
	si.max_lod = max_lod;
	SDL_GPUSampler *p = SDL_CreateGPUSampler(device, &si);
	if (!p)
		fprintf(stderr, "RAVE: sampler %#x failed: %s\n", key.bits, SDL_GetError());
	samplers[key] = p;
	return p;
}

// The blending a state asks for: RAVE's two ways, or OpenGL's factors
struct Blend {
	bool on;
	uint32 src, dst, src_alpha, dst_alpha;		// BF_ values
	uint32 op;									// A BO_ value
};

Blend blend_for(const State &s)
{
	Blend b;
	b.op = BO_ADD;
	if (s.src_factor == BF_RAVE || s.dst_factor == BF_RAVE) {
		b.on = true;
		b.src = s.blend == 0 ? BF_ONE : BF_SRC_ALPHA;
		b.dst = BF_ONE_MINUS_SRC_ALPHA;
		b.src_alpha = BF_ONE;
		b.dst_alpha = BF_ONE_MINUS_SRC_ALPHA;
	} else {
		b.src = b.src_alpha = s.src_factor;
		b.dst = b.dst_alpha = s.dst_factor;
		b.op = s.blend_op > BO_MAX ? (uint32)BO_ADD : s.blend_op;
		// One times the source, plus or minus nothing, is no blending
		b.on = !(s.src_factor == BF_ONE && s.dst_factor == BF_ZERO && b.op <= BO_SUBTRACT);
	}
	return b;
}

// The stencil test of a pipeline, when the target has stencil bits
SDL_GPUStencilOp stencil_op_for(uint8 op)
{
	static const SDL_GPUStencilOp sops[6] = {
		SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_ZERO, SDL_GPU_STENCILOP_REPLACE,
		SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP, SDL_GPU_STENCILOP_DECREMENT_AND_CLAMP, SDL_GPU_STENCILOP_INVERT
	};
	return op < 6 ? sops[op] : SDL_GPU_STENCILOP_KEEP;
}

// Whether a state's draws take the fragment shader that samples 3D textures
// by hand: a unit's 3D texture with a border to reach. Without that shader
// such a texture is left to its sampler, which stops at the edge.
// A draw of combiners needs the shader that does both, made here the first
// time one comes: few programs draw a combiner over a 3D texture's border.
SDL_GPUShader *combine_volume_now()
{
	if (!combine_volume_tried) {
		combine_volume_tried = true;
		if (fragment_shader_volume)
			combine_shader_volume = make_shader(shader_format, false, 6, FRAGMENT_COMBINE_VOLUME);
		if (!combine_shader_volume)
			fprintf(stderr, "GPU: no shader for texture combiners with a 3D texture's border: GL_CLAMP is drawn as GL_CLAMP_TO_EDGE there\n");
	}
	return combine_shader_volume;
}

inline bool volume_by_hand(const State &s)
{
	if (!fragment_shader_volume || !((s.volume && s.hand && s.texture) || (s.volume1 && s.hand1 && s.texture1)))
		return false;
	return !draws_combiners(s) || combine_volume_now();
}

// Whether a batch's draws take the lean fragment shader: they have none of
// the parts it leaves out (rave.frag.hlsl's main). 'more' says that some
// vertex of the batch came with a VertexMore, which holds the colour sum.
// What is asked here is what draw_batch() gives the other shaders as
// uniforms and textures, or more: a draw that is turned away needlessly
// only costs what it did.
inline bool lean_draw(const State &s, bool more)
{
	if (!fragment_shader_lean || more || s.cover || s.image || s.logic_op != LOGIC_NONE || (s.tex_op & TEXOP_COMBINE))
		return false;
	if (s.texture && (s.hand || s.volume))
		return false;
	return !s.env1 || !(s.hand1 || s.volume1);
}

// Whether a state's draws, not lean and with no 3D texture sampled by hand
// (volume_by_hand()), sample no unit by hand: what draw_batch() gives the
// shaders as each unit's HAND_ bits, where the shaders read them. Those
// draws take a shader without sampling by hand, where there is one.
inline bool sampled_draw(const State &s)
{
	return !(s.texture && s.hand && !s.volume) && !(s.env1 && s.hand1 && !s.volume1);
}

// The variant of the fragment shader (a FRAGMENT_ value) a state's draws
// take: one that was made
int fragment_variant(const State &s, bool lean)
{
	if (lean)
		return FRAGMENT_LEAN;
	const bool by_hand = volume_by_hand(s), combiners = draws_combiners(s);
	if (by_hand)
		return combiners ? FRAGMENT_COMBINE_VOLUME : FRAGMENT_VOLUME;
	if (combiners)
		return combine_shader_sampled && sampled_draw(s) ? FRAGMENT_COMBINE_SAMPLED : FRAGMENT_COMBINE;
	return fragment_shader_sampled && sampled_draw(s) ? FRAGMENT_SAMPLED : FRAGMENT_PLAIN;
}

// The fragment shader of a variant (a FRAGMENT_ value)
SDL_GPUShader *fragment_shader_of(int variant)
{
	switch (variant) {
	case FRAGMENT_LEAN: return fragment_shader_lean;
	case FRAGMENT_VOLUME: return fragment_shader_volume;
	case FRAGMENT_COMBINE: return combine_shader;
	case FRAGMENT_COMBINE_VOLUME: return combine_shader_volume;
	case FRAGMENT_SAMPLED: return fragment_shader_sampled;
	case FRAGMENT_COMBINE_SAMPLED: return combine_shader_sampled;
	default: return fragment_shader;
	}
}

// What tells one pipeline from another: the depth test, the blending, the
// colour mask, the fragment shader ('variant', from fragment_variant()) and,
// on a target with stencil bits, the stencil test. The depth write counts
// only with the depth test, as in depth_stencil_for(): without the test the
// two pipelines would be the same.
uint64 pipeline_key(const State &s, uint32 z_func, const Blend &bl, bool target_stencil, int variant)
{
	static_assert(BO_MAX < 8, "the blend operation has bits 57 to 59");
	uint64 key = z_func | (z_func && s.z_write ? 0x10 : 0) | (bl.src << 5) | (bl.dst << 9) | (bl.src_alpha << 13)
		| (bl.dst_alpha << 17) | (bl.on ? 1u << 21 : 0) | ((s.color_mask_off & 0xf) << 22);
	key |= (uint64)bl.op << 57;
	if (target_stencil)
		key |= (uint64)1 << 56;
	if (s.cover)
		key |= (uint64)1 << 60;
	// Bits 61 to 63: the fragment shader's variant
	static_assert(FRAGMENT_VARIANTS <= 8, "the fragment shader's variant has bits 61 to 63");
	key |= (uint64)variant << 61;
	if (target_stencil && s.stencil_test) {
		const uint32 func = s.stencil_func > 8 ? 0 : s.stencil_func;
		key |= (uint64)1 << 26 | (uint64)func << 27 | (uint64)(s.stencil_fail & 7) << 31
			| (uint64)(s.stencil_zfail & 7) << 34 | (uint64)(s.stencil_zpass & 7) << 37
			| (uint64)s.stencil_write << 40 | (uint64)s.stencil_mask << 48;
	}
	return key;
}

// Vertex, then VertexMore, then Cover, as the vertex shader's inputs;
// returns how many there are. Without 'cover', VertexMore comes from a
// second buffer, and the last two inputs read the vertex's own start: the
// shaders ignore them. With it, each vertex is followed by its Cover in the
// first buffer, which the last two inputs read, and VertexMore is the one
// inside the Cover: the second buffer is not read.
int vertex_attributes(SDL_GPUVertexAttribute at[13], bool cover)
{
	static const SDL_GPUVertexElementFormat formats[13] = {
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT,
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT,
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4
	};
	static const uint32 offsets[8] = { 0, 16, 32, 40, 52, 64, 68, 76 };
	static_assert(offsetof(Vertex, rq) == 64 && offsetof(Vertex, u1) == 68 && offsetof(Vertex, g1) == 76
		&& sizeof(Vertex) == 80, "Vertex is laid out as the shaders read it");
	static_assert(offsetof(VertexMore, sum_r) == 8 && offsetof(VertexMore, less_r) == 20 && sizeof(VertexMore) == 32,
		"VertexMore is laid out as the shaders read it");
	static_assert(sizeof(Cover) == sizeof(Vertex) && offsetof(Cover, m) == 16 && offsetof(Cover, more) == 32,
		"a Cover takes a Vertex's place");
	// The DXIL in gpu_shaders.h may be older than the shaders' source, and
	// not read rq; Direct3D is then told of the other five only. Once dxc has
	// rebuilt the DXIL (tools/gpu/mkshaders.py --dxc), RAVE_SHADERS_DXIL_RQ
	// is 1 and Direct3D gets all six, as it must. Its older DXIL reads none
	// of the unit 1 attributes either (see units_for()), and none of the
	// last five (see more_for()).
	const int attributes = shader_format == SDL_GPU_SHADERFORMAT_DXIL && units_for(shader_format) == 1
		? (RAVE_SHADERS_DXIL_RQ ? 6 : 5) : more_for(shader_format) ? 13 : 8;
	static const uint32 more_offsets[3] = { 0, 8, 20 };
	for (int k = 0; k < attributes; k++) {
		at[k].location = k;
		at[k].format = formats[k];
		if (k < 8)
			at[k].offset = offsets[k];
		else if (k < 11) {
			// VertexMore: the second buffer's, or the one in the Cover
			at[k].buffer_slot = cover ? 0 : 1;
			at[k].offset = more_offsets[k - 8] + (cover ? (uint32)(sizeof(Vertex) + offsetof(Cover, more)) : 0);
		} else
			at[k].offset = (cover ? (uint32)sizeof(Vertex) : 0) + 16 * (k - 11);
	}
	return attributes;
}

SDL_GPUColorTargetDescription color_target_for(const Blend &bl, uint32 mask_off)
{
	SDL_GPUColorTargetDescription ct;
	SDL_zero(ct);
	ct.format = COLOR_FORMAT;
	static const SDL_GPUBlendOp ops[5] = {
		SDL_GPU_BLENDOP_ADD, SDL_GPU_BLENDOP_SUBTRACT, SDL_GPU_BLENDOP_REVERSE_SUBTRACT, SDL_GPU_BLENDOP_MIN,
		SDL_GPU_BLENDOP_MAX
	};
	// BF_ values are SDL's
	ct.blend_state.enable_blend = bl.on;
	ct.blend_state.src_color_blendfactor = (SDL_GPUBlendFactor)bl.src;
	ct.blend_state.dst_color_blendfactor = (SDL_GPUBlendFactor)bl.dst;
	ct.blend_state.color_blend_op = ops[bl.op];
	ct.blend_state.src_alpha_blendfactor = (SDL_GPUBlendFactor)bl.src_alpha;
	ct.blend_state.dst_alpha_blendfactor = (SDL_GPUBlendFactor)bl.dst_alpha;
	ct.blend_state.alpha_blend_op = ops[bl.op];
	if (mask_off) {
		ct.blend_state.enable_color_write_mask = true;
		ct.blend_state.color_write_mask = (SDL_GPUColorComponentFlags)(~mask_off & 0xf);
	}
	return ct;
}

SDL_GPUCompareOp compare_op_for(uint32 func)
{
	static const SDL_GPUCompareOp ops[9] = {
		SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
		SDL_GPU_COMPAREOP_GREATER, SDL_GPU_COMPAREOP_NOT_EQUAL, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
		SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_NEVER
	};
	return ops[func > 8 ? 0 : func];
}

// The depth and stencil tests of a state; 'stencil' is whether the stencil test is on
SDL_GPUDepthStencilState depth_stencil_for(const State &s, uint32 z_func, bool stencil)
{
	SDL_GPUDepthStencilState ds;
	SDL_zero(ds);
	ds.compare_op = compare_op_for(z_func);
	ds.enable_depth_test = z_func != 0;
	ds.enable_depth_write = z_func != 0 && s.z_write;
	// Off, the stencil operations are KEEP and ALWAYS, as they were before
	SDL_GPUStencilOpState so;
	SDL_zero(so);
	so.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
	so.fail_op = so.pass_op = so.depth_fail_op = SDL_GPU_STENCILOP_KEEP;
	if (stencil) {
		so.compare_op = compare_op_for(s.stencil_func);
		so.fail_op = stencil_op_for(s.stencil_fail);
		so.depth_fail_op = stencil_op_for(s.stencil_zfail);
		so.pass_op = stencil_op_for(s.stencil_zpass);
	}
	ds.front_stencil_state = so;
	ds.back_stencil_state = so;
	ds.compare_mask = stencil ? s.stencil_mask : 0xff;
	ds.write_mask = stencil ? s.stencil_write : 0xff;
	ds.enable_stencil_test = stencil;
	return ds;
}

// A pipeline for a state's draws, made now: NULL if SDL cannot make it.
// It reads the state, the device, the shaders and the formats, all set by
// init(), and nothing else: the thread that makes pipelines ahead calls it.
SDL_GPUGraphicsPipeline *make_pipeline(const State &s, uint32 z_func, const Blend &bl, bool target_stencil, int variant)
{
	SDL_GPUVertexBufferDescription vb[2];
	SDL_zeroa(vb);
	vb[0].slot = 0;
	vb[0].pitch = s.cover ? sizeof(Vertex) + sizeof(Cover) : sizeof(Vertex);
	vb[0].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
	vb[1].slot = 1;
	vb[1].pitch = sizeof(VertexMore);
	vb[1].input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
	SDL_GPUVertexAttribute at[13];
	SDL_zeroa(at);
	const int attributes = vertex_attributes(at, s.cover);
	const SDL_GPUColorTargetDescription ct = color_target_for(bl, s.color_mask_off & 0xf);

	SDL_GPUGraphicsPipelineCreateInfo ci;
	SDL_zero(ci);
	ci.vertex_shader = vertex_shader;
	ci.fragment_shader = fragment_shader_of(variant);
	ci.vertex_input_state.vertex_buffer_descriptions = vb;
	ci.vertex_input_state.num_vertex_buffers = more_for(shader_format) && !s.cover ? 2 : 1;		// A Cover has its VertexMore in it
	ci.vertex_input_state.vertex_attributes = at;
	ci.vertex_input_state.num_vertex_attributes = attributes;
	ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
	ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
	ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
	ci.rasterizer_state.enable_depth_clip = false;
	ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
	ci.depth_stencil_state = depth_stencil_for(s, z_func, target_stencil && s.stencil_test);
	ci.target_info.color_target_descriptions = &ct;
	ci.target_info.num_color_targets = 1;
	ci.target_info.depth_stencil_format = target_stencil ? stencil_depth_format : DEPTH_FORMAT;
	ci.target_info.has_depth_stencil_target = true;

	return SDL_CreateGPUGraphicsPipeline(device, &ci);
}

// The pipelines of the states that most programs draw first are made
// ahead, on a thread of their own ("GPU pipelines") that init() starts.
// Otherwise a pipeline is made at the first flush that draws its state,
// and where the driver has not compiled its shaders before (a new build, a
// new driver) the program stops for it: on one PC's Direct3D 12 the first
// pipeline of each fragment shader took 17 to 45 ms, and 306 ms for the
// first shader's (the next ones with that shader a twentieth of a
// millisecond: the driver keeps the shader), and on its Vulkan, where SDL
// gives the driver no pipeline cache, every new state took 9 to 58 ms, and
// 431 ms for the first shader's. There the thread took 360 ms on Direct3D
// 12 and 660 ms on Vulkan with the driver's cache cold, 5 ms with it warm.
// On a Raspberry Pi 5 (V3DV) with Mesa's cache cold the first shader's
// pipelines took 69 to 88 s each, whether made ahead or by a draw, so the
// thread runs at low priority. At exit the thread starts no more, and the
// exit waits for the one it is making, at most a second (ahead_exit()).
//
// The thread calls make_pipeline(), so SDL_CreateGPUGraphicsPipeline(),
// and nothing else of SDL's GPU API, while this module's thread goes on
// using the device. SDL's header says nothing of threads for that call;
// in SDL 3.4's source each back end reads the device and writes only the
// new pipeline: SDL's own part reads the device's settings, and its error
// message is the calling thread's own; Vulkan passes no pipeline cache,
// makes and destroys a render pass of its own, and keeps its layouts in
// caches under locks of their own; Direct3D 12 makes the root signature
// and the pipeline state on the device, which Direct3D lets any thread
// use; Metal asks the device for a depth-stencil state and a pipeline
// state, which Metal lets any thread do. The combiners' shader is made on
// a thread on the same grounds (combine_shader_start()).
//
// Draws take what the thread made (made_ahead()): one being made when a
// draw needs it is waited for, one not yet started is made by the draw as
// before, and one that failed is made again by the draw, which says why if
// it fails too. A failure on the thread is a line on standard error, never
// a refusal. Once the thread is done its pipelines go into 'pipelines'.
// GL_PREWARM=0 in the environment turns it off, as before 2026-12-28;
// GL_PREWARM=log prints the time of each pipeline made, ahead or by its
// draw, and of each wait for one; GL_PREWARM=0,log the same with it off.
enum { AHEAD_WAITING, AHEAD_MAKING, AHEAD_MADE, AHEAD_TAKEN };

struct Ahead {
	uint64 key;
	State s;
	uint32 z_func;
	Blend bl;
	bool target_stencil;
	int variant;
	int status;							// An AHEAD_ value, under WarmUp::lock
	SDL_GPUGraphicsPipeline *made;		// Under the lock
};

// On the heap, and freed only after the thread was waited for: nothing of
// it is destroyed at exit while the thread may be at work
struct WarmUp {
	std::vector<Ahead> list;			// Fixed before the thread starts
	std::map<uint64, size_t> index;		// The list's keys, read by draws only
	SDL_Mutex *lock;
	SDL_Condition *changed;				// An entry was made
	SDL_AtomicInt done;					// The thread is about to end
	SDL_Thread *thread;
	bool log;
	int taken, waited;					// Draws' counts
};
WarmUp *ahead = NULL;
bool ahead_log = false;				// GL_PREWARM=log, also once 'ahead' is gone

double ms_since(uint64 t0)
{
	return (SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency();
}

// The calling thread's processor time in ms, where the host says; -1 if not
double thread_cpu_ms()
{
#ifdef CLOCK_THREAD_CPUTIME_ID
	struct timespec t;
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0)
		return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
#endif
	return -1;
}

// Set at exit: the thread makes no more; and set while the thread is at
// work. Outside 'ahead', which a draw frees once the thread is done
SDL_AtomicInt ahead_stop, ahead_busy;

// At exit, before the GPU drivers' own exit work (registered earlier, so
// run later): the thread starts no more pipelines, and the exit waits for
// the one it is making, at most a second, so that the thread is not inside
// a driver while that driver is taken down
void ahead_exit()
{
	SDL_SetAtomicInt(&ahead_stop, 1);
	const uint64 t0 = SDL_GetPerformanceCounter();
	while (SDL_GetAtomicInt(&ahead_busy) && ms_since(t0) < 1000)
		SDL_Delay(1);
}

int ahead_main(void *)
{
	// Below the emulation thread: with the driver's cache cold, the first
	// shader's pipeline took 69 s on a Raspberry Pi 5's Vulkan driver
	SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
	WarmUp &w = *ahead;
	const uint64 t0 = SDL_GetPerformanceCounter();
	const double cpu0 = thread_cpu_ms();
	int made = 0, failed = 0, left = 0;
	for (Ahead &a : w.list) {
		if (SDL_GetAtomicInt(&ahead_stop))
			break;
		SDL_LockMutex(w.lock);
		const bool mine = a.status == AHEAD_WAITING;
		if (mine)
			a.status = AHEAD_MAKING;
		SDL_UnlockMutex(w.lock);
		if (!mine) {
			left++;					// A draw came first and made it
			continue;
		}
		const uint64 t = SDL_GetPerformanceCounter();
		SDL_GPUGraphicsPipeline *p = make_pipeline(a.s, a.z_func, a.bl, a.target_stencil, a.variant);
		if (p)
			made++;
		else {
			failed++;
			fprintf(stderr, "GPU: pipeline %#llx could not be made ahead: %s\n", (unsigned long long)a.key, SDL_GetError());
		}
		if (w.log)
			fprintf(stderr, "GPU: pipeline %#llx made ahead in %.2f ms\n", (unsigned long long)a.key, ms_since(t));
		SDL_LockMutex(w.lock);
		a.made = p;
		a.status = AHEAD_MADE;
		SDL_BroadcastCondition(w.changed);
		SDL_UnlockMutex(w.lock);
	}
	if (w.log) {
		const double cpu = thread_cpu_ms();
		fprintf(stderr, "GPU: %d pipelines made ahead in %.1f ms", made, ms_since(t0));
		if (cpu >= 0 && cpu0 >= 0)
			fprintf(stderr, ", %.1f ms of processor time", cpu - cpu0);
		fprintf(stderr, "; %d failed, %d made by their draws first%s\n", failed, left,
			SDL_GetAtomicInt(&ahead_stop) ? "; stopped at exit" : "");
	}
	SDL_SetAtomicInt(&w.done, 1);
	SDL_SetAtomicInt(&ahead_busy, 0);	// Nothing of 'w' is touched from here
	return 0;
}

// Waits for the thread, which is done or about to be, and keeps what it made
void ahead_end()
{
	SDL_WaitThread(ahead->thread, NULL);
	int kept = 0;
	for (Ahead &a : ahead->list)
		if (a.status == AHEAD_MADE && a.made) {
			pipelines[a.key] = a.made;
			kept++;
		}
	if (ahead->log)
		fprintf(stderr, "GPU: pipelines made ahead: %d taken by draws (%d of them waited for), %d kept for later\n",
			ahead->taken, ahead->waited, kept);
	SDL_DestroyCondition(ahead->changed);
	SDL_DestroyMutex(ahead->lock);
	delete ahead;
	ahead = NULL;
}

// The pipeline made ahead for 'key', waited for if it is being made now;
// NULL where it is not one of them, was not started yet (the draw makes
// it then) or could not be made
SDL_GPUGraphicsPipeline *made_ahead(uint64 key)
{
	WarmUp &w = *ahead;
	SDL_GPUGraphicsPipeline *p = NULL;
	std::map<uint64, size_t>::const_iterator i = w.index.find(key);
	if (i != w.index.end()) {
		Ahead &a = w.list[i->second];
		const uint64 t0 = SDL_GetPerformanceCounter();
		SDL_LockMutex(w.lock);
		const bool wait = a.status == AHEAD_MAKING;
		w.waited += wait;
		while (a.status == AHEAD_MAKING)
			SDL_WaitCondition(w.changed, w.lock);
		if (wait && w.log)
			fprintf(stderr, "GPU: pipeline %#llx waited for, %.2f ms\n", (unsigned long long)key, ms_since(t0));
		if (a.status == AHEAD_MADE) {
			p = a.made;
			w.taken += p != NULL;
		}
		a.status = AHEAD_TAKEN;
		a.made = NULL;
		SDL_UnlockMutex(w.lock);
	}
	if (SDL_GetAtomicInt(&w.done))
		ahead_end();
	return p;
}

// Starts making the pipelines ahead; init() calls it once the shaders and
// formats are set
void ahead_start()
{
	const char *e = SDL_getenv("GL_PREWARM");
	ahead_log = e && SDL_strstr(e, "log");
	if (e && e[0] == '0')
		return;
	enum { LEAN, PICTURE, FIRST };		// The lean shader's draw, a picture's (glDrawPixels, glBitmap), the first shader's
	enum { NO_ALPHA = 8 };				// OpenGL's colour mask for a format without alpha, which most programs ask for
	// OpenGL's defaults, for a draw and a picture, into a format without
	// alpha and one with; RAVE's defaults, with its two blends; the depth
	// tests and blends games draw with most; a target with stencil bits;
	// and last the first shader (FRAGMENT_PLAIN), which draws a texture
	// sampled by hand (a GL_CLAMP border under a linear filter, a base
	// level above 0), and every draw where the GPU has too few samplers
	// for the others, and takes longest (on a cold cache 306 ms on
	// Direct3D 12 and 431 ms on Vulkan, against 10 to 57 ms for the
	// others). Where there are no lean and sampled shaders, every entry
	// takes the first one (fragment_variant()). On Direct3D 12 the
	// first of each shader also makes the others' first draws quick; on
	// Vulkan each one counts.
	static const struct {
		uint8 kind, mask_off, z_func;
		bool z_write;
		uint8 src, dst, rave_blend;
		bool target_stencil;
	} wanted[] = {
		{ LEAN, NO_ALPHA, CMP_NONE, true, BF_ONE, BF_ZERO, 0, false },
		{ PICTURE, NO_ALPHA, CMP_NONE, true, BF_ONE, BF_ZERO, 0, false },
		{ LEAN, 0, CMP_NONE, true, BF_ONE, BF_ZERO, 0, false },
		{ PICTURE, 0, CMP_NONE, true, BF_ONE, BF_ZERO, 0, false },
		{ LEAN, 0, CMP_LT, true, BF_RAVE, BF_RAVE, BLEND_PREMULTIPLY, false },
		{ LEAN, 0, CMP_LT, true, BF_RAVE, BF_RAVE, BLEND_INTERPOLATE, false },
		{ LEAN, NO_ALPHA, CMP_LE, true, BF_ONE, BF_ZERO, 0, false },
		{ LEAN, NO_ALPHA, CMP_LT, true, BF_ONE, BF_ZERO, 0, false },
		{ LEAN, NO_ALPHA, CMP_NONE, true, BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, 0, false },
		{ LEAN, NO_ALPHA, CMP_LE, false, BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, 0, false },
		{ LEAN, NO_ALPHA, CMP_LE, false, BF_ONE, BF_ONE, 0, false },
		{ LEAN, NO_ALPHA, CMP_LE, false, BF_DST_COLOR, BF_ZERO, 0, false },
		{ LEAN, 0, CMP_LE, true, BF_ONE, BF_ZERO, 0, false },
		{ LEAN, 0, CMP_LT, true, BF_ONE, BF_ZERO, 0, false },
		{ LEAN, 0, CMP_NONE, true, BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, 0, false },
		{ LEAN, 0, CMP_LE, false, BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, 0, false },
		{ LEAN, 0, CMP_LE, false, BF_ONE, BF_ONE, 0, false },
		{ LEAN, NO_ALPHA, CMP_NONE, true, BF_ONE, BF_ZERO, 0, true },
		{ PICTURE, NO_ALPHA, CMP_NONE, true, BF_ONE, BF_ZERO, 0, true },
		{ LEAN, NO_ALPHA, CMP_LE, true, BF_ONE, BF_ZERO, 0, true },
		{ FIRST, NO_ALPHA, CMP_NONE, true, BF_ONE, BF_ZERO, 0, false },
	};
	WarmUp *w = new WarmUp();
	w->log = ahead_log;
	for (const auto &x : wanted) {
		if (x.target_stencil && stencil_depth_format == SDL_GPU_TEXTUREFORMAT_INVALID)
			continue;
		Ahead a;
		a.s.z_func = x.z_func;
		a.s.z_write = x.z_write;
		a.s.src_factor = x.src;
		a.s.dst_factor = x.dst;
		a.s.blend = x.rave_blend;
		a.s.color_mask_off = x.mask_off;
		a.z_func = x.z_func;
		a.bl = blend_for(a.s);
		a.target_stencil = x.target_stencil;
		// As pipeline_for() finds them for such draws: these states have no
		// texture, combiner or 3D texture
		a.variant = x.kind == FIRST ? (int)FRAGMENT_PLAIN : fragment_variant(a.s, x.kind == LEAN && fragment_shader_lean);
		a.key = pipeline_key(a.s, a.z_func, a.bl, a.target_stencil, a.variant);
		a.status = AHEAD_WAITING;
		a.made = NULL;
		if (w->index.count(a.key))
			continue;
		w->index[a.key] = w->list.size();
		w->list.push_back(a);
	}
	w->lock = SDL_CreateMutex();
	w->changed = SDL_CreateCondition();
	SDL_SetAtomicInt(&w->done, 0);
	w->taken = w->waited = 0;
	ahead = w;
	SDL_SetAtomicInt(&ahead_busy, 1);
	w->thread = w->lock && w->changed ? SDL_CreateThread(ahead_main, "GPU pipelines", NULL) : NULL;
	if (w->thread)
		atexit(ahead_exit);
	else {
		SDL_SetAtomicInt(&ahead_busy, 0);
		fprintf(stderr, "GPU: pipelines are not made ahead: %s\n", SDL_GetError());
		if (w->changed)
			SDL_DestroyCondition(w->changed);
		if (w->lock)
			SDL_DestroyMutex(w->lock);
		delete w;
		ahead = NULL;
	}
}

SDL_GPUGraphicsPipeline *pipeline_for(const State &s, bool target_stencil, bool lean)
{
	const uint32 z_func = s.z_func > 8 ? 0 : s.z_func;
	const Blend bl = blend_for(s);
	const int variant = fragment_variant(s, lean);
	const uint64 key = pipeline_key(s, z_func, bl, target_stencil, variant);
	std::map<uint64, SDL_GPUGraphicsPipeline *>::iterator i = pipelines.find(key);
	if (i != pipelines.end())
		return i->second;
	SDL_GPUGraphicsPipeline *p = ahead ? made_ahead(key) : NULL;
	if (!p) {
		const uint64 t0 = SDL_GetPerformanceCounter();
		p = make_pipeline(s, z_func, bl, target_stencil, variant);
		if (!p)
			fprintf(stderr, "RAVE: pipeline %#llx failed: %s\n", (unsigned long long)key, SDL_GetError());
		if (ahead_log)
			fprintf(stderr, "GPU: pipeline %#llx made by its draw in %.2f ms\n", (unsigned long long)key, ms_since(t0));
	}
	pipelines[key] = p;
	return p;
}

bool same_state(const State &a, const State &b)
{
	return a.z_func == b.z_func && a.z_write == b.z_write && a.persp_z == b.persp_z && a.blend == b.blend
		&& a.texture == b.texture && a.filter == b.filter && a.tex_op == b.tex_op
		&& a.alpha_func == b.alpha_func && a.alpha_ref == b.alpha_ref
		&& a.src_factor == b.src_factor && a.dst_factor == b.dst_factor && a.color_mask_off == b.color_mask_off
		&& a.sample == b.sample && a.max_level == b.max_level && a.scissor == b.scissor
		&& (!a.scissor || (a.sx == b.sx && a.sy == b.sy && a.sw == b.sw && a.sh == b.sh))
		&& a.env1 == b.env1 && a.texture1 == b.texture1 && a.filter1 == b.filter1 && a.sample1 == b.sample1
		&& a.max_level1 == b.max_level1
		&& a.stencil_test == b.stencil_test && a.stencil_func == b.stencil_func && a.stencil_ref == b.stencil_ref
		&& a.stencil_mask == b.stencil_mask && a.stencil_write == b.stencil_write
		&& a.stencil_fail == b.stencil_fail && a.stencil_zfail == b.stencil_zfail && a.stencil_zpass == b.stencil_zpass
		&& a.blend_op == b.blend_op && a.src_mode == b.src_mode && a.lod_bias == b.lod_bias && a.lod_bias1 == b.lod_bias1
		&& (!(a.tex_op & TEXOP_COMBINE) || (a.combine == b.combine && a.combine1 == b.combine1))
		&& memcmp(a.env_color, b.env_color, sizeof(a.env_color)) == 0
		&& memcmp(a.env_color1, b.env_color1, sizeof(a.env_color1)) == 0
		&& memcmp(a.blend_constant, b.blend_constant, sizeof(a.blend_constant)) == 0
		&& a.volume == b.volume && a.volume1 == b.volume1 && a.min_lod == b.min_lod && a.max_lod == b.max_lod
		&& a.min_lod1 == b.min_lod1 && a.max_lod1 == b.max_lod1
		&& a.logic_op == b.logic_op && a.cover == b.cover
		&& a.hand == b.hand && a.hand1 == b.hand1
		&& (!a.hand || (a.tex_w == b.tex_w && a.tex_h == b.tex_h && a.tex_d == b.tex_d && a.hand_base == b.hand_base
			&& memcmp(a.border_color, b.border_color, sizeof(a.border_color)) == 0))
		&& (!a.hand1 || (a.tex_w1 == b.tex_w1 && a.tex_h1 == b.tex_h1 && a.tex_d1 == b.tex_d1 && a.hand_base1 == b.hand_base1
			&& memcmp(a.border_color1, b.border_color1, sizeof(a.border_color1)) == 0))
		&& a.image_mode == b.image_mode
		&& (!a.image_mode || (a.image == b.image && memcmp(a.image_rect, b.image_rect, sizeof(a.image_rect)) == 0
			&& memcmp(a.image_fog, b.image_fog, sizeof(a.image_fog)) == 0));
}

// The sampler of a unit: the one its texture's filters, wrap modes and
// level-of-detail range ask for or, where the shader samples by hand, one
// that gives single texels (the shader keeps to the range itself)
SDL_GPUSampler *unit_sampler(uint32 hand, uint32 sample, bool filter, uint32 levels, float min_lod, float max_lod)
{
	if (!hand)
		return sampler_for(sample, filter, levels, min_lod, max_lod);
	return sampler_for(SAMPLE_GIVEN | SAMPLE_CLAMP_S | SAMPLE_CLAMP_T | SAMPLE_CLAMP_R | SAMPLE_MIP_NEAREST, false,
		(hand & HAND_TEXELS) ? 0 : levels, 0, 1000);
}

// What the fragment shader's sample_by_hand() is told of a unit: the size
// of the base level, how to sample (its HAND_ bits: the state's, then the
// filters and the axes that repeat), the highest level counted from the
// base level plus 32 times the texture's level that is the base level, and
// the border's colour or, with HAND_TEXELS, one over the size of the
// texture's image (which starts at the base level). d is a 3D texture's
// depth, 0 for any other.
void hand_uniforms(float *u, uint32 hand, uint32 w, uint32 h, uint32 d, uint32 base, uint32 given, bool filter, uint32 levels,
	const float *border)
{
	for (int i = 0; i < 8; i++)
		u[i] = 0;
	if (!hand)
		return;
	const uint32 sample = (given & SAMPLE_GIVEN) ? given : filter ? (uint32)SAMPLE_MIN_LINEAR : 0;
	const uint32 bits = (hand & 15) | (filter ? 16 : 0) | ((sample & SAMPLE_MIN_LINEAR) ? 32 : 0)
		| ((sample & SAMPLE_MIP_NEAREST) ? 64 : 0) | ((sample & SAMPLE_MIP_LINEAR) ? 128 : 0)
		| ((sample & SAMPLE_CLAMP_S) ? 0 : 256) | ((sample & SAMPLE_CLAMP_T) ? 0 : 512)
		| ((hand & HAND_BORDER_R) ? 1024 : 0) | ((sample & SAMPLE_CLAMP_R) ? 0 : 2048)
		| 4096;		// Never 0: that leaves the sampling to the sampler
	const bool mip = (sample & (SAMPLE_MIP_NEAREST | SAMPLE_MIP_LINEAR)) != 0;
	const uint32 top = mip && levels > base ? levels - base : 0;
	u[0] = (float)w;
	u[1] = (float)h;
	u[2] = (float)bits;
	u[3] = (float)(top + 32 * ((hand & HAND_TEXELS) ? 0 : base));
	if ((hand & HAND_TEXELS) && d) {
		int aw, ah, ad;
		hand_atlas_size_3d(w, h, d, aw, ah, ad);
		u[4] = 1.0f / aw;
		u[5] = 1.0f / ah;
		u[6] = 1.0f / ad;
	} else if (hand & HAND_TEXELS) {
		int aw, ah;
		hand_atlas_size(w, h, (hand & HAND_1D) != 0, aw, ah);
		u[4] = 1.0f / aw;
		u[5] = 1.0f / ah;
	} else
		memcpy(u + 4, border, 4 * sizeof(float));
}

// Wait for the read-back sent last, if it may still be on the GPU
void collect(Target *t)
{
	SDL_GPUFence *fence = t->fence;
	if (!fence)
		return;
	t->fence = NULL;
	SDL_WaitForGPUFences(device, true, &fence, 1);
	SDL_ReleaseGPUFence(device, fence);
}

// The part w by h at x, y of the picture, which the download buffer holds
// (collect() first), to its place in 'pixels', t->w words a row
bool copy_download(Target *t, uint32 *pixels, int x, int y, int w, int h)
{
	const uint32 *p = (const uint32 *)SDL_MapGPUTransferBuffer(device, t->download, false);
	if (!p)
		return false;
	p += (size_t)(y - t->down_y) * t->down_row + (x - t->down_x);
	pixels += (size_t)y * t->w + x;
	const bool whole_rows = w == t->w && t->down_row == t->w;
	for (int j = 0; j < (whole_rows ? 1 : h); j++, p += t->down_row, pixels += t->w) {
		const size_t n = whole_rows ? (size_t)w * h : (size_t)w;
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
		memcpy(pixels, p, n * 4);
#else
		for (size_t i = 0; i < n; i++)
			pixels[i] = SDL_Swap32LE(p[i]);
#endif
	}
	SDL_UnmapGPUTransferBuffer(device, t->download);
	return true;
}

// The download buffer holds the part w by h at x, y of the picture as it is
// now, or will once collect() has waited for it
bool holds(const Target *t, int x, int y, int w, int h)
{
	return t->down_held && t->batches.empty() && !t->clear_color && !t->clear_depth
		&& x >= t->down_x && y >= t->down_y && x + w <= t->down_x + t->down_w && y + h <= t->down_y + t->down_h;
}

// A read of the part w by h at x, y. One made after a Wait() with nothing
// drawn or cleared in between is taken to come again after the next, which
// reads that part back as it waits (a glFinish, then a swap or a
// glReadPixels). It decides only what is read early: holds() decides what a
// read may take.
void note_read(Target *t, int x, int y, int w, int h)
{
	if (!t->waited || !t->batches.empty() || t->clear_color || t->clear_depth || t->clear_stencil)
		return;
	if (t->ahead_w) {
		const int x1 = std::max(x + w, t->ahead_x + t->ahead_w);
		const int y1 = std::max(y + h, t->ahead_y + t->ahead_h);
		x = std::min(x, t->ahead_x);
		y = std::min(y, t->ahead_y);
		w = x1 - x;
		h = y1 - y;
	}
	t->ahead_x = x;
	t->ahead_y = y;
	t->ahead_w = w;
	t->ahead_h = h;
}

// Buffers on the GPU for at least nverts vertices
void reserve_vertices(Target *t, uint32 nverts)
{
	if (nverts <= t->vcapacity)
		return;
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

// The same for the vertices' VertexMore, where a batch has them
void reserve_more(Target *t, uint32 nverts)
{
	if (nverts <= t->mcapacity)
		return;
	if (t->mbuf) SDL_ReleaseGPUBuffer(device, t->mbuf);
	if (t->mupload) SDL_ReleaseGPUTransferBuffer(device, t->mupload);
	t->mcapacity = nverts + nverts / 2 + 3000;
	SDL_GPUBufferCreateInfo bci;
	SDL_zero(bci);
	bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
	bci.size = t->mcapacity * sizeof(VertexMore);
	t->mbuf = SDL_CreateGPUBuffer(device, &bci);
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tci.size = bci.size;
	t->mupload = SDL_CreateGPUTransferBuffer(device, &tci);
}

// The collected vertices into the target's vertex buffer
void upload_vertices(SDL_GPUCommandBuffer *cmd, Target *t, uint32 nverts)
{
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
	if (t->more_bound) {
		// Target::more is as long as verts by now (see flush())
		void *m = SDL_MapGPUTransferBuffer(device, t->mupload, true);
		if (m) {
			memcpy(m, &t->more[0], nverts * sizeof(VertexMore));
			SDL_UnmapGPUTransferBuffer(device, t->mupload);
		}
		src.transfer_buffer = t->mupload;
		dst.buffer = t->mbuf;
		dst.size = nverts * sizeof(VertexMore);
		SDL_UploadToGPUBuffer(copy, &src, &dst, true);
	}
	SDL_EndGPUCopyPass(copy);
}

// A render pass on the target, which starts with the clears that are pending
SDL_GPURenderPass *begin_pass(SDL_GPUCommandBuffer *cmd, Target *t)
{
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
	depth.clear_depth = 1.0f;
	// The stencil bits are kept from one pass to the next, as the depth are
	if (t->stencil) {
		depth.stencil_load_op = t->clear_stencil ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
		depth.stencil_store_op = SDL_GPU_STOREOP_STORE;
		depth.clear_stencil = t->stencil_value;
	} else {
		depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
	}
	t->clear_color = t->clear_depth = t->clear_stencil = false;
	return SDL_BeginGPURenderPass(cmd, &color, 1, &depth);
}

// The part of the target a batch may draw on; false if that is nothing
bool scissor_for(const State &s, const Target *t, SDL_Rect &r)
{
	r.x = 0; r.y = 0; r.w = t->w; r.h = t->h;
	if (!s.scissor)
		return true;
	const int x0 = SDL_max((int)s.sx, 0), y0 = SDL_max((int)s.sy, 0);
	const int x1 = SDL_min(s.sx + s.sw, t->w), y1 = SDL_min(s.sy + s.sh, t->h);
	if (x1 <= x0 || y1 <= y0)
		return false;
	r.x = x0; r.y = y0; r.w = x1 - x0; r.h = y1 - y0;
	return true;
}

inline bool uses_constant(uint8 factor) { return factor == BF_CONSTANT || factor == BF_ONE_MINUS_CONSTANT; }

// One batch's triangles, in its state
void draw_batch(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, const Target *t, const Batch &b)
{
	SDL_Rect r;
	if (!scissor_for(b.state, t, r))
		return;
	SDL_GPUGraphicsPipeline *p = pipeline_for(b.state, t->stencil, lean_draw(b.state, b.more));
	const State &bs = b.state;
	// What the shaders for this format have: unit 1, and all that came with
	// the second vertex buffer (see units_for() and more_for())
	const bool two = units_for(shader_format) == 2, more = more_for(shader_format);
	// A 3D texture is sampled by hand only by the shader that can
	const bool by_hand = volume_by_hand(bs);
	const uint32 hand = more && (by_hand || !bs.volume) ? bs.hand : 0, hand1 = more && (by_hand || !bs.volume1) ? bs.hand1 : 0;
	SDL_GPUSampler *smp = unit_sampler(hand, bs.sample, bs.filter, bs.max_level, bs.min_lod, bs.max_lod);
	SDL_GPUSampler *smp1 = unit_sampler(hand1, bs.sample1, bs.filter1, bs.max_level1, bs.min_lod1, bs.max_lod1);
	SDL_GPUSampler *smp_copy = sampler_for(SAMPLE_GIVEN | SAMPLE_CLAMP_S | SAMPLE_CLAMP_T, false, 0, 0, 1000);
	if (!p || !smp || !smp1 || !smp_copy)
		return;
	SDL_GPUBufferBinding vb[2];
	SDL_zeroa(vb);
	vb[0].buffer = t->vbuf;
	vb[1].buffer = t->more_bound ? t->mbuf : zero_more;
	SDL_BindGPUGraphicsPipeline(pass, p);
	SDL_SetGPUScissor(pass, &r);
	SDL_SetGPUStencilReference(pass, b.state.stencil_ref);
	if (uses_constant(b.state.src_factor) || uses_constant(b.state.dst_factor)) {
		const SDL_FColor k = {b.state.blend_constant[0], b.state.blend_constant[1], b.state.blend_constant[2],
			b.state.blend_constant[3]};
		SDL_SetGPUBlendConstants(pass, k);
	}
	SDL_BindGPUVertexBuffers(pass, 0, vb, more ? 2 : 1);
	// Unit 1 only where the shaders sample it; otherwise its environment is
	// none. A unit's 3D texture goes to the 3D sampler of that unit, and the
	// other sampler of the unit gets the white texture of its kind.
	const bool v0 = more && bs.volume && bs.texture, v1 = more && bs.volume1 && bs.texture1;
	SDL_GPUTextureSamplerBinding ts[6];
	ts[0].texture = bs.texture && !bs.volume ? (SDL_GPUTexture *)bs.texture : white;
	ts[0].sampler = smp;
	ts[1].texture = bs.texture1 && !bs.volume1 ? (SDL_GPUTexture *)bs.texture1 : white;
	ts[1].sampler = smp1;
	ts[2].texture = v0 ? (SDL_GPUTexture *)bs.texture : white_volume;
	ts[2].sampler = smp;
	ts[3].texture = v1 ? (SDL_GPUTexture *)bs.texture1 : white_volume;
	ts[3].sampler = smp1;
	// The copy of the target, read one pixel for one: the plainest sampler does
	const bool reads = more && logic_reads_target(bs.logic_op) && t->copy;
	ts[4].texture = reads ? t->copy : white;
	ts[4].sampler = smp_copy;
	// The picture over the pixels: also one pixel for one
	const unsigned image = more && bs.image ? bs.image_mode : 0;
	ts[5].texture = image ? (SDL_GPUTexture *)bs.image : white;
	ts[5].sampler = (image & IMAGE_REPEAT) ? sampler_for(SAMPLE_GIVEN, false, 0, 0, 1000) : smp_copy;
	if (!ts[5].sampler)
		return;
	SDL_BindGPUFragmentSamplers(pass, 0, ts, more ? 6 : two ? 2 : 1);
	// The colour as drawn, one minus it, or one (State::src_mode): times fu[6] plus fu[7]
	static const float out_scale[3] = {1, -1, 0}, out_add[3] = {0, 1, 1};
	const State &st = b.state;
	const int mode = st.src_mode > SRC_ONE ? (int)SRC_DRAWN : st.src_mode;
	// A logic op that reads the target and has no copy of it to read draws as GL_COPY
	const unsigned logic = !more || (logic_reads_target(st.logic_op) && !reads) ? (unsigned)LOGIC_NONE : st.logic_op;
	const bool combiners = draws_combiners(st);
	float fu[64] = {
		st.texture ? 1.0f : 0.0f, (float)(combiners ? st.tex_op : st.tex_op & ~(uint32)TEXOP_COMBINE), (float)st.alpha_func, st.alpha_ref,
		st.persp_z ? 1.0f : 0.0f, two ? (float)st.env1 : 0.0f, out_scale[mode], out_add[mode],
		st.env_color[0], st.env_color[1], st.env_color[2], st.env_color[3],
		st.env_color1[0], st.env_color1[1], st.env_color1[2], st.env_color1[3],
		st.lod_bias, st.lod_bias1, (float)logic, st.cover && more ? 1.0f : 0.0f,
		1.0f / t->w, 1.0f / t->h, (float)t->h, (float)(image & ~(unsigned)IMAGE_REPEAT)
	};
	memcpy(fu + 40, st.image_rect, sizeof(st.image_rect));
	memcpy(fu + 44, st.image_fog, sizeof(st.image_fog));
	hand_uniforms(fu + 24, hand, st.tex_w, st.tex_h, v0 ? st.tex_d : 0, st.hand_base, st.sample, st.filter, st.max_level,
		st.border_color);
	hand_uniforms(fu + 32, hand1, st.tex_w1, st.tex_h1, v1 ? st.tex_d1 : 0, st.hand_base1, st.sample1, st.filter1, st.max_level1,
		st.border_color1);
	// The units whose texture is the 3D one, with its depth where it is
	// sampled by hand, and the range the level of detail is kept in where a
	// unit is sampled by hand, counted from the base level
	fu[48] = v0 ? 1.0f : 0.0f;
	fu[49] = v1 ? 1.0f : 0.0f;
	fu[50] = (float)st.tex_d;
	fu[51] = (float)st.tex_d1;
	fu[52] = st.min_lod - st.hand_base; fu[53] = st.max_lod - st.hand_base;
	fu[54] = st.min_lod1 - st.hand_base1; fu[55] = st.max_lod1 - st.hand_base1;
	if (combiners) {
		fu[56] = (float)st.combine.rgb; fu[57] = (float)st.combine.alpha;
		fu[58] = (float)st.combine.rgb_scale; fu[59] = (float)st.combine.alpha_scale;
		fu[60] = (float)st.combine1.rgb; fu[61] = (float)st.combine1.alpha;
		fu[62] = (float)st.combine1.rgb_scale; fu[63] = (float)st.combine1.alpha_scale;
	}
	// The shaders without combiners have no more than the first 56
	SDL_PushGPUFragmentUniformData(cmd, 0, fu, combiners ? sizeof(fu) : 56 * sizeof(float));
	if (st.cover)
		SDL_DrawGPUPrimitives(pass, b.count / 2, 1, b.first / 2, 0);	// Pairs of a Vertex and a Cover
	else
		SDL_DrawGPUPrimitives(pass, b.count, 1, b.first, 0);
}

// For a batch whose logic op reads the target: the pass is ended, the pixels
// the batch may draw on are copied to the target's copy, and a new pass on
// the target is begun, which is returned. The GPU API has no logic ops and
// gives a shader nothing of the target it draws on, so this is what a batch
// of them costs: two passes' ends and a copy of its rectangle.
SDL_GPURenderPass *copy_target(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, Target *t, const Batch &b)
{
	Box c = b.copy;
	SDL_Rect r;
	if (!scissor_for(b.state, t, r))
		return pass;
	if (c.x0 < r.x) c.x0 = r.x;
	if (c.y0 < r.y) c.y0 = r.y;
	if (c.x1 > r.x + r.w) c.x1 = r.x + r.w;
	if (c.y1 > r.y + r.h) c.y1 = r.y + r.h;
	if (c.x1 <= c.x0 || c.y1 <= c.y0)
		return pass;
	if (!t->copy)
		t->copy = make_texture(t->w, t->h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	if (!t->copy)
		return pass;
	SDL_EndGPURenderPass(pass);
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	SDL_GPUTextureLocation from, to;
	SDL_zero(from);
	SDL_zero(to);
	from.texture = t->color;
	from.x = c.x0; from.y = c.y0;
	to.texture = t->copy;
	to.x = c.x0; to.y = c.y0;
	SDL_CopyGPUTextureToTexture(copy, &from, &to, c.x1 - c.x0, c.y1 - c.y0, 1, false);
	SDL_EndGPUCopyPass(copy);
	return begin_pass(cmd, t);
}

// A part of a target's picture: w by h at x, y, rows counted from the top
struct Part {
	int x, y, w, h;
};

// Ask for the part of the target's picture in its download buffer. Its rows
// are a multiple of 64 pixels apart where that fits, since Direct3D 12 copies
// rows 256 bytes apart and SDL otherwise copies through a buffer it makes for
// the purpose.
void download_picture(SDL_GPUCommandBuffer *cmd, Target *t, const Part &part)
{
	int row = (part.w + 63) & ~63;
	if ((size_t)row * part.h > (size_t)t->w * t->h)
		row = part.w;
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
	SDL_GPUTextureRegion src;
	SDL_zero(src);
	src.texture = t->color;
	src.x = part.x; src.y = part.y;
	src.w = part.w; src.h = part.h; src.d = 1;
	SDL_GPUTextureTransferInfo dst;
	SDL_zero(dst);
	dst.transfer_buffer = t->download;
	dst.pixels_per_row = row;
	dst.rows_per_layer = part.h;
	SDL_DownloadFromGPUTexture(copy, &src, &dst);
	SDL_EndGPUCopyPass(copy);
	t->down_x = part.x; t->down_y = part.y;
	t->down_w = part.w; t->down_h = part.h;
	t->down_row = row;
	t->down_held = true;
}

// Textures the guest deleted can go once nothing pending draws with them
void release_dead_textures()
{
	for (size_t i = 0; i < targets.size(); i++)
		if (!targets[i]->batches.empty())
			return;
	if (dead_textures.empty())
		return;
	// Uploads still waiting for them are for nothing
	for (size_t i = 0; i < staged.size(); )
		if (std::find(dead_textures.begin(), dead_textures.end(), staged[i].texture) != dead_textures.end())
			staged.erase(staged.begin() + i);
		else
			i++;
	for (size_t i = 0; i < dead_textures.size(); i++)
		SDL_ReleaseGPUTexture(device, dead_textures[i]);
	dead_textures.clear();
}

// The fences of command buffers that flush() sent part of a frame in and
// did not wait for. SDL gives a released fence back to its pool whether its
// command buffer is done or not, and the next fence it hands out is reset and
// given to another command buffer: when the old one ends, it signals the new
// one's fence, which then says done too soon (a picture read back before it
// is drawn, and on Direct3D 12 the new command buffer's allocator reset while
// the GPU still runs it). So each is released only once it says done.
std::vector<SDL_GPUFence *> parts_sent;
const size_t PARTS_SENT_MOST = 64;

void release_parts_done()
{
	size_t kept = 0;
	for (size_t i = 0; i < parts_sent.size(); i++)
		if (SDL_QueryGPUFence(device, parts_sent[i]))
			SDL_ReleaseGPUFence(device, parts_sent[i]);
		else
			parts_sent[kept++] = parts_sent[i];
	parts_sent.resize(kept);
}

// The command buffers that flush() has sent the first batches of a frame
// in, while they may still be on the GPU, oldest first. Each holds a pair of
// heaps on Direct3D 12 (see batches_per_command), so a third waits for the
// first to be done, which gives its heaps back, however far behind the GPU is.
// At the end their fences go to parts_sent, to be released once done.
struct SentParts {
	SDL_GPUFence *fence[2];
	int n;
	SentParts() : n(0) {}
	~SentParts()
	{
		for (int i = 0; i < n; i++) {
			if (parts_sent.size() >= PARTS_SENT_MOST) {
				SDL_WaitForGPUFences(device, true, &parts_sent[0], 1);
				SDL_ReleaseGPUFence(device, parts_sent[0]);
				parts_sent.erase(parts_sent.begin());
			}
			parts_sent.push_back(fence[i]);
		}
	}
	void send(SDL_GPUCommandBuffer *cmd)
	{
		if (n == 2) {
			SDL_WaitForGPUFences(device, true, fence, 1);
			SDL_ReleaseGPUFence(device, fence[0]);
			fence[0] = fence[1];
			n = 1;
		}
		if ((fence[n] = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd)) != NULL)
			n++;
	}
};

// Send what is pending to the GPU. With 'read', send for that part of the
// picture too, and leave the waiting to collect().
bool flush(Target *t, const Part *read = NULL)
{
	gather_send();					// The draws may use them
	collect(t);						// The download buffer is about to be used again
	if (!parts_sent.empty())
		release_parts_done();
	t->down_held = false;			// What it holds is about to be drawn over
	if (!t->batches.empty() || t->clear_color || t->clear_depth || t->clear_stencil)
		t->waited = false;
	const uint32 nverts = t->verts.size();
	reserve_vertices(t, nverts);
	// The second vertex buffer: the target's own where a batch gave
	// VertexMore, else the zeros every target reads
	t->more_bound = false;
	if (nverts && more_for(shader_format)) {
		if (!t->more.empty()) {
			t->more.resize(nverts);
			reserve_more(t, nverts);
			t->more_bound = t->mbuf && t->mupload;
		}
		if (!t->more_bound)
			reserve_zero_more(t->vcapacity);
	}

	SDL_GPUCommandBuffer *cmd = acquire();
	if (!cmd)
		return false;
	if (nverts && t->vbuf && t->vupload)
		upload_vertices(cmd, t, nverts);
	const bool can_draw = t->vbuf && (!more_for(shader_format) || t->more_bound || zero_more);

	SDL_GPURenderPass *pass = begin_pass(cmd, t);
	const float vu[4] = { 1.0f / t->w, 1.0f / t->h, 0, 0 };
	SentParts sent;
	if (pass) {
		SDL_PushGPUVertexUniformData(cmd, 0, vu, sizeof(vu));
		if (nverts && can_draw)
			for (size_t i = 0, in_cmd = 0; i < t->batches.size() && pass; i++) {
				// The batches so far go to the GPU, and the rest in a new
				// command buffer and pass, which keeps what they drew
				if (batches_per_command && in_cmd == batches_per_command) {
					SDL_EndGPURenderPass(pass);
					sent.send(cmd);
					pass = NULL;
					cmd = acquire();
					if (!cmd)
						break;
					pass = begin_pass(cmd, t);
					if (!pass)
						break;
					SDL_PushGPUVertexUniformData(cmd, 0, vu, sizeof(vu));
					in_cmd = 0;
				}
				if (t->batches[i].copy_first)
					pass = copy_target(cmd, pass, t, t->batches[i]);
				if (pass)
					draw_batch(cmd, pass, t, t->batches[i]);
				in_cmd++;
			}
		if (pass)
			SDL_EndGPURenderPass(pass);
	}
	t->verts.clear();
	t->more.clear();
	t->batches.clear();
	if (!cmd) {
		release_dead_textures();
		return false;
	}

	bool ok = true;
	if (read) {
		download_picture(cmd, t, *read);
		t->fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
		if (!t->fence) {
			t->down_held = false;
			ok = false;
		}
	} else
		SDL_SubmitGPUCommandBuffer(cmd);

	release_dead_textures();
	return ok;
}

}	// namespace

void Forbid(const char *why)
{
	if (!tried)
		forbidden = why;
}

bool Available()
{
	return init();
}

int TextureUnits()
{
	if (!init())
		return 2;				// Nothing is drawn without a GPU
	return units_for(shader_format);
}

const char *DriverName()
{
	return device ? SDL_GetGPUDeviceDriver(device) : why_not.c_str();
}

void *TargetNew(int w, int h, bool stencil)
{
	if (!init())
		return NULL;
	Target *t = new Target();		// Every member zero, so that one added later is never left unset
	t->w = w; t->h = h;
	t->stencil = stencil && stencil_depth_format != SDL_GPU_TEXTUREFORMAT_INVALID;
	t->color = make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
	t->depth = make_texture(w, h, t->stencil ? stencil_depth_format : DEPTH_FORMAT, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	tci.size = w * h * 4;
	t->download = SDL_CreateGPUTransferBuffer(device, &tci);
	t->copy = NULL;
	t->vbuf = NULL; t->vupload = NULL; t->vcapacity = 0;
	t->mbuf = NULL; t->mupload = NULL; t->mcapacity = 0;
	t->more_bound = false;
	t->fence = NULL;
	t->borrowed_depth = false;
	t->clear_color = t->clear_depth = t->clear_stencil = true;
	t->stencil_value = 0;
	t->bg[0] = 1; t->bg[1] = t->bg[2] = t->bg[3] = 0;
	if (!t->color || !t->depth || !t->download) {
		fprintf(stderr, "RAVE: GPU target %dx%d failed: %s\n", w, h, SDL_GetError());
		TargetDelete(t);
		return NULL;
	}
	targets.push_back(t);
	return t;
}

void *TargetNewColor(void *target)
{
	const Target *of = (const Target *)target;
	if (!of)
		return NULL;
	Target *t = new Target();		// Every member zero, so that one added later is never left unset
	t->w = of->w; t->h = of->h;
	t->stencil = of->stencil;
	t->color = make_texture(t->w, t->h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
	t->depth = of->depth;
	t->borrowed_depth = true;
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	tci.size = t->w * t->h * 4;
	t->download = SDL_CreateGPUTransferBuffer(device, &tci);
	t->copy = NULL;
	t->vbuf = NULL; t->vupload = NULL; t->vcapacity = 0;
	t->mbuf = NULL; t->mupload = NULL; t->mcapacity = 0;
	t->more_bound = false;
	t->fence = NULL;
	// Every channel 0; the depth and stencil stay as the first target has them
	t->clear_color = true;
	t->clear_depth = t->clear_stencil = false;
	t->stencil_value = 0;
	t->bg[0] = t->bg[1] = t->bg[2] = t->bg[3] = 0;
	if (!t->color || !t->download) {
		fprintf(stderr, "RAVE: GPU colour buffer %dx%d failed: %s\n", t->w, t->h, SDL_GetError());
		TargetDelete(t);
		return NULL;
	}
	targets.push_back(t);
	return t;
}

bool TargetHasStencil(void *target)
{
	return target && ((Target *)target)->stencil;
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
	collect(t);
	if (t->color) SDL_ReleaseGPUTexture(device, t->color);
	if (t->depth && !t->borrowed_depth) SDL_ReleaseGPUTexture(device, t->depth);
	if (t->copy) SDL_ReleaseGPUTexture(device, t->copy);
	if (t->download) SDL_ReleaseGPUTransferBuffer(device, t->download);
	if (t->vbuf) SDL_ReleaseGPUBuffer(device, t->vbuf);
	if (t->vupload) SDL_ReleaseGPUTransferBuffer(device, t->vupload);
	if (t->mbuf) SDL_ReleaseGPUBuffer(device, t->mbuf);
	if (t->mupload) SDL_ReleaseGPUTransferBuffer(device, t->mupload);
	delete t;
}

void *TextureNew(int w, int h, const uint32 *argb)
{
	if (!init())
		return NULL;
	SDL_GPUTexture *tex = make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	if (tex)
		upload_texture(tex, 0, 0, 0, w, h, argb);
	return tex;
}

void *TextureNewLevels(int w, int h, int levels)
{
	if (!init())
		return NULL;
	return make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER, levels);
}

// An upload goes to the GPU ahead of everything not sent yet (acquire()),
// so what was drawn with the texture's old contents must be sent first
static void flush_users(void *texture)
{
	for (size_t i = 0; i < targets.size(); i++) {
		Target *t = targets[i];
		for (size_t k = 0; k < t->batches.size(); k++)
			if (t->batches[k].state.texture == texture || t->batches[k].state.texture1 == texture
				|| t->batches[k].state.image == texture) {
				flush(t);
				break;
			}
	}
}

void TextureUpdateRect(void *texture, int level, int x, int y, int w, int h, const uint32 *argb)
{
	if (!texture || w <= 0 || h <= 0)
		return;
	flush_users(texture);
	upload_texture((SDL_GPUTexture *)texture, level, x, y, w, h, argb);
}

void TextureUpdateFresh(void *texture, int x, int y, int w, int h, const uint32 *argb)
{
	if (!texture || w <= 0 || h <= 0)
		return;
	SDL_GPUTexture *tex = (SDL_GPUTexture *)texture;
	Gathered &g = gathered;
	if (g.texture && (g.texture != tex || g.y != y || g.x1 != x
		|| (uint64)(x + w - g.x0) * std::max(h, g.h) * 4 > GATHER_MOST))
		gather_send();
	if ((uint64)w * h * 4 > GATHER_MOST) {
		upload_texture(tex, 0, x, y, w, h, argb);
		return;
	}
	if (!g.texture) {
		g.texture = tex;
		g.x0 = g.x1 = x;
		g.y = y;
		g.h = 0;
	}
	const Gathered::Part p = { x, w, h, g.pixels.size() };
	g.parts.push_back(p);
	g.pixels.insert(g.pixels.end(), argb, argb + (size_t)w * h);
	g.x1 = x + w;
	if (h > g.h)
		g.h = h;
}

bool Volumes()
{
	return init() && more_for(shader_format);
}

bool Combiners()
{
	return init() && combine_for(shader_format);
}

void PrepareCombiners()
{
	combine_asked = true;
	combine_shader_start();		// Now if there is a device, else when init() has made one
}

void *TextureNew3D(int w, int h, int d, int levels)
{
	if (!Volumes())
		return NULL;
	return make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER, levels, d);
}

void TextureUpdateBox(void *texture, int level, int x, int y, int z, int w, int h, int d, const uint32 *argb)
{
	if (!texture || w <= 0 || h <= 0 || d <= 0)
		return;
	flush_users(texture);
	upload_texture((SDL_GPUTexture *)texture, level, x, y, w, h, argb, z, d);
}

void TextureUpdate(void *texture, int w, int h, const uint32 *argb)
{
	TextureUpdateRect(texture, 0, 0, 0, w, h, argb);
}

void TextureDelete(void *texture)
{
	if (texture == gathered.texture)
		gather_send();				// What is still to draw may use them
	if (texture)
		dead_textures.push_back((SDL_GPUTexture *)texture);
}

// Triangles whose logic op reads the target, as batches that each start
// with a copy of the pixels they are drawn on. A batch's triangles share no
// pixel: one that lies over an earlier one starts the next batch, whose
// copy has the earlier one in it. So each fragment is put together with
// what the fragments before it left, as OpenGL has it. The n vertices are
// 'step' apart in v, and are at 'first' of the target's, 'step' apart too.
static void draw_reading(Target *t, const State &state, uint32 first, const Vertex *v, int n, int step)
{
	const int MOST = 256;				// Triangles in a batch: each is tried against all before it
	std::vector<Box> boxes;
	std::vector<Vertex> tris;			// The batch's, three each
	Batch b;
	b.state = state;
	b.copy_first = true;
	b.first = first;
	b.more = true;			// Not asked: a logic op is not for the lean shader
	for (int i = 0; i + 2 < n; i += 3) {
		const Vertex tri[3] = {v[i * step], v[(i + 1) * step], v[(i + 2) * step]};
		const Box box = triangle_box(tri);
		bool over = (int)boxes.size() >= MOST;
		for (size_t j = 0; j < boxes.size() && !over; j++)
			over = boxes_overlap(boxes[j], box) && triangles_overlap(&tris[3 * j], tri);
		if (over) {
			b.count = first + i * step - b.first;
			t->batches.push_back(b);
			b.first = first + i * step;
			boxes.clear();
			tris.clear();
		}
		if (boxes.empty())
			b.copy = box;
		else {
			if (box.x0 < b.copy.x0) b.copy.x0 = box.x0;
			if (box.y0 < b.copy.y0) b.copy.y0 = box.y0;
			if (box.x1 > b.copy.x1) b.copy.x1 = box.x1;
			if (box.y1 > b.copy.y1) b.copy.y1 = box.y1;
		}
		boxes.push_back(box);
		tris.insert(tris.end(), tri, tri + 3);
	}
	b.count = first + n / 3 * 3 * step - b.first;
	if (b.count)
		t->batches.push_back(b);
}

// The vertices that wait for a flush at most, when there is a batch to
// send: a frame of very many is sent in parts, as Flush() would send it,
// so that the vertices and the GPU's buffers for them keep to a size
// (20 MB here, and three times that on the GPU's side).
const size_t VERTS_MOST = 1 << 18;

void Draw(void *target, const State &state, const Vertex *v, int n, const VertexMore *more)
{
	Target *t = (Target *)target;
	if (n <= 0)
		return;
	if (t->verts.size() + (size_t)n > VERTS_MOST && !t->batches.empty())
		flush(t);
	const uint32 first = t->verts.size();
	t->verts.insert(t->verts.end(), v, v + n);
	if (more) {
		t->more.resize(first);			// Zeros for the vertices before that had none
		t->more.insert(t->more.end(), more, more + n);
	}
	if (logic_reads_target(state.logic_op)) {
		draw_reading(t, state, first, v, n, 1);
		return;
	}
	if (!t->batches.empty() && !t->batches.back().copy_first && same_state(t->batches.back().state, state)) {
		t->batches.back().count += n;
		t->batches.back().more |= more != NULL;
	} else {
		Batch b;
		b.state = state;
		b.first = first;
		b.count = n;
		b.copy_first = false;
		b.more = more != NULL;
		t->batches.push_back(b);
	}
}

void DrawCovered(void *target, const State &given, const Vertex *v, const Cover *c, int n)
{
	Target *t = (Target *)target;
	if (n <= 0)
		return;
	if (t->verts.size() + 2 * (size_t)n > VERTS_MOST && !t->batches.empty())
		flush(t);
	// Each Vertex with its Cover after it, where a Vertex would be: the pairs
	// are drawn as vertices twice the size, so they start at an even place
	if (t->verts.size() & 1)
		t->verts.push_back(Vertex());
	const uint32 first = t->verts.size();
	t->verts.resize(first + 2 * (size_t)n);
	for (int i = 0; i < n; i++) {
		t->verts[first + 2 * i] = v[i];
		memcpy(&t->verts[first + 2 * i + 1], &c[i], sizeof(Cover));
	}
	State state = given;
	state.cover = true;
	if (logic_reads_target(state.logic_op)) {
		draw_reading(t, state, first, &t->verts[first], n, 2);
		return;
	}
	if (!t->batches.empty() && !t->batches.back().copy_first && same_state(t->batches.back().state, state))
		t->batches.back().count += 2 * n;
	else {
		Batch b;
		b.state = state;
		b.first = first;
		b.count = 2 * n;
		b.copy_first = false;
		b.more = true;		// A Cover has its VertexMore in it
		t->batches.push_back(b);
	}
}

void Clear(void *target, bool color, bool depth, const float *argb, bool stencil, uint8 stencil_value)
{
	Target *t = (Target *)target;
	if (!t->batches.empty())
		flush(t);				// What was drawn before the clear still counts
	if (color) {
		t->clear_color = true;
		memcpy(t->bg, argb, sizeof(t->bg));
	}
	if (depth)
		t->clear_depth = true;
	if (stencil && t->stencil) {
		t->clear_stencil = true;
		t->stencil_value = stencil_value;
	}
}

void Discard(void *target)
{
	Target *t = (Target *)target;
	t->verts.clear();
	t->more.clear();
	t->batches.clear();
}

void Flush(void *target)
{
	Target *t = (Target *)target;
	if (!t->batches.empty() || t->clear_color || t->clear_depth || t->clear_stencil)
		flush(t);
}

void Wait(void *target)
{
	if (!device)
		return;
	if (Target *t = (Target *)target) {
		const Part ahead = {t->ahead_x, t->ahead_y, t->ahead_w, t->ahead_h};
		if (!ahead.w)
			Flush(target);
		else if (!holds(t, ahead.x, ahead.y, ahead.w, ahead.h))
			flush(t, &ahead);
		t->ahead_w = 0;
		t->waited = true;
	}
	gather_send();
	if (!staged.empty())
		if (SDL_GPUCommandBuffer *cmd = acquire())
			SDL_SubmitGPUCommandBuffer(cmd);
	// With nothing sent since the last wait the GPU has done all it was
	// given already: a glFinish after a glFinish costs nothing
	if (sent_since_wait && SDL_WaitForGPUIdle(device))
		sent_since_wait = false;
	if (!parts_sent.empty())
		release_parts_done();
}

bool FinishRect(void *target, uint32 *pixels, int x, int y, int w, int h)
{
	Target *t = (Target *)target;
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	w = std::min(w, t->w - x);
	h = std::min(h, t->h - y);
	if (w <= 0 || h <= 0)
		return true;
	// The read-back sent last still holds the part if nothing was drawn or
	// cleared since
	const Part part = {x, y, w, h};
	note_read(t, x, y, w, h);
	if (!holds(t, x, y, w, h) && !flush(t, &part))
		return false;
	collect(t);
	return copy_download(t, pixels, x, y, w, h);
}

bool Finish(void *target, uint32 *pixels)
{
	Target *t = (Target *)target;
	return FinishRect(target, pixels, 0, 0, t->w, t->h);
}

bool FinishLater(void *target)
{
	Target *t = (Target *)target;
	const Part whole = {0, 0, t->w, t->h};
	note_read(t, 0, 0, t->w, t->h);
	return holds(t, 0, 0, t->w, t->h) || flush(t, &whole);
}

const uint32 *FinishMap(void *target)
{
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
	Target *t = (Target *)target;
	// As in FinishRect(): the read-back already sent, or one sent now. The
	// whole picture's rows are always t->w words apart (download_picture).
	const Part whole = {0, 0, t->w, t->h};
	note_read(t, 0, 0, t->w, t->h);
	if (!holds(t, 0, 0, t->w, t->h) && !flush(t, &whole))
		return NULL;
	collect(t);
	return (const uint32 *)SDL_MapGPUTransferBuffer(device, t->download, false);
#else
	return NULL;
#endif
}

void FinishUnmap(void *target)
{
	SDL_UnmapGPUTransferBuffer(device, ((Target *)target)->download);
}

#else	// No GPU API in this build

void Forbid(const char *) {}
bool Available() { return false; }
int TextureUnits() { return 1; }
const char *DriverName() { return "no GPU API in this build"; }
void *TargetNew(int, int, bool) { return NULL; }
bool TargetHasStencil(void *) { return false; }
void TargetDelete(void *) {}
void *TargetNewColor(void *) { return NULL; }
void *TextureNew(int, int, const uint32 *) { return NULL; }
void TextureUpdate(void *, int, int, const uint32 *) {}
void *TextureNewLevels(int, int, int) { return NULL; }
bool Volumes() { return false; }
bool Combiners() { return false; }
void PrepareCombiners() {}
void *TextureNew3D(int, int, int, int) { return NULL; }
void TextureUpdateBox(void *, int, int, int, int, int, int, int, const uint32 *) {}
void TextureUpdateRect(void *, int, int, int, int, int, const uint32 *) {}
void TextureUpdateFresh(void *, int, int, int, int, const uint32 *) {}
void TextureDelete(void *) {}
void Draw(void *, const State &, const Vertex *, int, const VertexMore *) {}
void DrawCovered(void *, const State &, const Vertex *, const Cover *, int) {}
void Clear(void *, bool, bool, const float *, bool, uint8) {}
void Discard(void *) {}
void Flush(void *) {}
void Wait(void *) {}
bool Finish(void *, uint32 *) { return false; }
bool FinishRect(void *, uint32 *, int, int, int, int) { return false; }
bool FinishLater(void *) { return false; }
const uint32 *FinishMap(void *) { return NULL; }
void FinishUnmap(void *) {}

#endif

}
