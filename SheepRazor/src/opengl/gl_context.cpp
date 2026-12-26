/*
 *  gl_context.cpp - The OpenGL state machine behind the guest's contexts
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

/*
 *  OpenGL 1.1 on the CPU as far as the vertices go: transformation,
 *  texture coordinate generation (glTexGen), fog, clipping against the near and
 *  far planes, w and the user clip planes, culling, and polygon offset happen
 *  here. What is left is triangles in pixels, and those go to the RAVE
 *  engine's GPU drawing (gpu.h) as they are. Raster images (glDrawPixels,
 *  glBitmap) are textures drawn as rectangles there.
 *
  *  Two texture units, as ARB_multitexture names them (GL_TEXTURE0_ARB and
 *  GL_TEXTURE1_ARB; the engine's count is gpu::TextureUnits()). Each
 *  has its own enable, binding, environment, texture matrix, current
 *  coordinates, texture generation and client array. Unit 1 is drawn after
 *  unit 0, as the environments say; see make_state().
 *
 *  Lighting (gl_light.h) is worked out per vertex here, from the eye-space
 *  position and normal, and its colours feed the same path as glColor.
 *
 *  Display lists keep the calls made between glNewList and glEndList. A
 *  call that reads guest memory has its data copied when it is recorded,
 *  and a list runs with those copies in place of the guest's memory.
 *
 *  The stencil buffer is on the GPU with the depth buffer, per context:
 *  see gpu::TargetNew. Raster images (glDrawPixels, glBitmap) are
 *  textures drawn as rectangles there.
 *
 *  The front and back buffers are one picture, the context's target. The
 *  four auxiliary buffers (GL_AUX0 to GL_AUX3) are colour buffers of
 *  their own that share that target's depth and stencil buffers, made when
 *  first named: see select_buffers().
 *
 *  Not done yet: colour-index and luminance images and pixel
 *  transfer maps for glDrawPixels (and the other formats and packed types it
 *  does not read), and more. Each is noted once in the log when the guest
 *  asks for it.
 */

#include "gl_calls.h"
#include "gl_guest.h"
#include "gl_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace gl {

// Names of the calls, for the variants of glVertex, glColor and so on
const char *const call_names[] = {
#define GL_FUNCTION(n, name, ret, args) #name,
#include "gl_functions.inc"
#undef GL_FUNCTION
};

// How many arguments each call takes
const int call_nargs[] = {
#define GL_FUNCTION(n, name, ret, args) (int)(sizeof(args) - 1),
#include "gl_functions.inc"
#undef GL_FUNCTION
};

Immediate immediate[F_COUNT];

namespace {

Handler handlers[F_COUNT];		// NULL for a call we do not have
bool unlisted[F_COUNT];			// A display list does not keep it


// --- The variants of glVertex, glColor and the rest ---

void parse_immediate()
{
	static const struct { const char *prefix; uint8 what; } kinds[] = {
		{"glVertex", IM_VERTEX}, {"glColor", IM_COLOR}, {"glTexCoord", IM_TEXCOORD}, {"glNormal", IM_NORMAL},
		{"glMultiTexCoord", IM_MULTITEXCOORD}, {"glRasterPos", IM_RASTERPOS}, {"glIndex", IM_INDEX},
		{"glSecondaryColor", IM_SECONDARY}		// EXT_secondary_color's: glSecondaryColor3fEXT and the rest
	};
	for (int f = 0; f < F_COUNT; f++) {
		const char *name = call_names[f];
		for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
			const size_t len = strlen(kinds[k].prefix);
			if (strncmp(name, kinds[k].prefix, len) != 0)
				continue;
			const char *p = name + len;
			Immediate im;
			im.what = kinds[k].what;
			if (*p >= '1' && *p <= '4')
				im.count = *p++ - '0';
			else if (im.what == IM_INDEX)
				im.count = 1;
			else
				break;						// glColorPointer and the like
			if (strncmp(p, "ub", 2) == 0) { im.type = GL_UNSIGNED_BYTE; p += 2; }
			else if (strncmp(p, "us", 2) == 0) { im.type = GL_UNSIGNED_SHORT; p += 2; }
			else if (strncmp(p, "ui", 2) == 0) { im.type = GL_UNSIGNED_INT; p += 2; }
			else if (*p == 'b') { im.type = GL_BYTE; p++; }
			else if (*p == 's') { im.type = GL_SHORT; p++; }
			else if (*p == 'i') { im.type = GL_INT; p++; }
			else if (*p == 'f') { im.type = GL_FLOAT; p++; }
			else if (*p == 'd') { im.type = GL_DOUBLE; p++; }
			else break;
			im.vector = *p == 'v';
			immediate[f] = im;
			break;
		}
	}
}

// The values of a call to one of them
int immediate_values(const Immediate &im, const Arg *a, float *v)
{
	const bool normalize = im.what == IM_COLOR || im.what == IM_NORMAL || im.what == IM_SECONDARY;
	if (im.vector) {
		const uint32 addr = a[0].u;
		const int size = type_size(im.type);
		if (addr == 0 || !readable(addr, im.count * size))
			return 0;
		const uint8 *p = host_addr(addr);
		for (int i = 0; i < im.count; i++)
			v[i] = read_value(p + i * size, im.type, normalize);
		return im.count;
	}
	for (int i = 0; i < im.count; i++) {
		const uint32 u = a[i].u;
		switch (im.type) {
		case GL_BYTE: { const int x = (int8)u; v[i] = normalize ? (2 * x + 1) / 255.0f : x; break; }
		case GL_UNSIGNED_BYTE: v[i] = normalize ? (u & 0xff) / 255.0f : (u & 0xff); break;
		case GL_SHORT: { const int x = (int16)u; v[i] = normalize ? (2 * x + 1) / 65535.0f : x; break; }
		case GL_UNSIGNED_SHORT: v[i] = normalize ? (u & 0xffff) / 65535.0f : (u & 0xffff); break;
		case GL_INT: v[i] = normalize ? (float)((2.0 * (int32)u + 1) / 4294967295.0) : (int32)u; break;
		case GL_UNSIGNED_INT: v[i] = normalize ? (float)(u / 4294967295.0) : u; break;
		default: v[i] = (float)a[i].d; break;
		}
	}
	return im.count;
}

void call_immediate(Context *c, int f, const Arg *a)
{
	const Immediate &im = immediate[f];
	float v[4] = {0, 0, 0, 1};
	switch (im.what) {
	case IM_VERTEX: {
		if (!immediate_values(im, a, v))
			return;
		if (!c->in_begin)
			return;
		Vtx x;
		VtxBack b, *back = two_sided(c->a) ? &b : NULL;
		const float *cur[MAX_UNITS] = {c->a.tu[0].texcoord, c->a.tu[1].texcoord};
		make_vtx(c, v, c->a.normal, c->a.color, cur, x, back);
		add_vertex(c, x, back);
		break;
	}
	case IM_COLOR:
		if (im.count == 3)
			v[3] = 1;
		if (immediate_values(im, a, v)) {
			memcpy(c->a.color, v, sizeof(v));
			light::track_colour(c->a.lit, c->a.color);
		}
		break;
	case IM_TEXCOORD:		// Unit 0, as ARB_multitexture has it
		if (immediate_values(im, a, v))
			memcpy(c->a.tu[0].texcoord, v, sizeof(v));
		break;
	case IM_MULTITEXCOORD:
		if (immediate_values(im, a + 1, v)) {
			const uint32 unit = a[0].u - GL_TEXTURE0_ARB;
			if (a[0].u >= GL_TEXTURE0_ARB && unit < (uint32)units_available())
				memcpy(c->a.tu[unit].texcoord, v, sizeof(v));
			else
				set_error(c, GL_INVALID_ENUM);
		}
		break;
	case IM_NORMAL:
		if (immediate_values(im, a, v))
			memcpy(c->a.normal, v, sizeof(c->a.normal));
		break;
	case IM_RASTERPOS:
		if (c->in_begin)
			set_error(c, GL_INVALID_OPERATION);
		else if (immediate_values(im, a, v))
			raster_pos(c, v);
		break;
	case IM_INDEX:
		if (immediate_values(im, a, v))
			c->a.k.index = v[0];
		break;
	case IM_SECONDARY:
		if (immediate_values(im, a, v))
			memcpy(c->a.secondary, v, sizeof(c->a.secondary));
		break;
	}
}


// --- Calls that belong nowhere else ---

uint32 on_GetError(Context *c, int, const Arg *)
{
	const uint32 e = c->error;
	c->error = GL_NO_ERROR;
	return e;
}

// Accepted and not acted on
uint32 on_Nothing(Context *, int, const Arg *)
{
	return 0;
}

// glFinish returns once every call before it has had its effect, on the
// frame buffer too (OpenGL 1.2.1, section 5.5): what was sent to the GPU is
// done. To the front buffer, opengl.cpp then puts the picture into the
// window before the call returns.
uint32 on_Finish(Context *c, int, const Arg *)
{
	gpu::Wait(c->draw);
	return 0;
}

const CallEntry context_calls[] = {
	{F_glGetError, on_GetError},
	{F_glFlush, on_Nothing},
	{F_glFinish, on_Finish},
	{-1, NULL}
};

}	// namespace


/*
 *  Objects
 */

Shared *SharedNew()
{
	Shared *s = new Shared;
	s->textures[0] = Texture();
	return s;
}

void SharedDelete(Shared *s)
{
	if (s == NULL)
		return;
	for (std::map<uint32, Texture>::iterator i = s->textures.begin(); i != s->textures.end(); ++i) {
		if (i->second.gpu)
			gpu::TextureDelete(i->second.gpu);
		if (i->second.gpu_atlas)
			gpu::TextureDelete(i->second.gpu_atlas);
	}
	if (s->default_1d.gpu)
		gpu::TextureDelete(s->default_1d.gpu);
	if (s->default_3d.gpu)
		gpu::TextureDelete(s->default_3d.gpu);
	if (s->default_1d.gpu_atlas)
		gpu::TextureDelete(s->default_1d.gpu_atlas);
	if (s->default_3d.gpu_atlas)
		gpu::TextureDelete(s->default_3d.gpu_atlas);
	delete s;
}

namespace {

// Every call's handler, from the tables above, once
void make_handlers()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	parse_immediate();
	make_checks();
	static const CallEntry *const tables[] = {
		context_calls, query_calls, vertex_calls, transform_calls, modes_calls, draw_calls, texture_calls,
		texgen_calls, raster_calls, lists_calls, lighting_calls, attrib_calls, eval_calls, feedback_calls,
		pixelio_calls, values_calls, texture3d_calls, compressed_calls, imaging_calls
	};
	for (size_t t = 0; t < sizeof(tables) / sizeof(tables[0]); t++)
		for (const CallEntry *e = tables[t]; e->f >= 0; e++) {
			if (handlers[e->f] || immediate[e->f].what != IM_NONE) {
				// Two handlers for one call: a mistake in the tables
				fprintf(stderr, "OpenGL: %s is in two tables\n", call_names[e->f]);
				abort();
			}
			handlers[e->f] = e->handler;
		}
	for (const int *f = unlisted_calls; *f >= 0; f++)
		unlisted[*f] = true;
}

}	// namespace

// The auxiliary buffers freed; nothing is drawn to or read from until
// select_buffers() is called again
static void delete_aux(Context *c)
{
	for (uint32 i = 0; i < AUX_BUFFERS; i++) {
		if (c->aux[i])
			gpu::TargetDelete(c->aux[i]);
		c->aux[i] = NULL;
	}
	c->draw = c->read = NULL;
}

// The target a buffer's name stands for. An auxiliary buffer is made the
// first time it is asked for: a colour buffer of the drawable's size with
// every channel 0, which shares the drawable's depth and stencil buffers.
// One the GPU cannot make is the drawable's own picture.
static void *buffer_target(Context *c, uint32 buffer)
{
	if (buffer < GL_AUX0 || buffer >= GL_AUX0 + AUX_BUFFERS || !c->target)
		return c->target;
	void *&t = c->aux[buffer - GL_AUX0];
	if (!t) {
		t = gpu::TargetNewColor(c->target);
		if (t)
			Note("auxiliary buffer %u made: %d x %d", buffer - GL_AUX0, c->w, c->h);
		else
			Missing("an auxiliary buffer the GPU could not make");
	}
	return t ? t : c->target;
}

// Sets Context::draw and Context::read from the draw and read buffers'
// names: call it after any change to either. The GPU module keeps what is
// pending for each target apart, and the targets share the depth and
// stencil buffers, so what is pending for the old draw target is drawn
// before anything goes to the new one.
void select_buffers(Context *c)
{
	void *draw = buffer_target(c, c->a.draw_buffer);
	if (c->draw && c->draw != draw)
		gpu::Flush(c->draw);
	c->draw = draw;
	c->read = buffer_target(c, c->a.read_buffer);
}

Context *ContextNew(Shared *s, const Format &f)
{
	make_handlers();
	Context *c = new Context;
	c->shared = s;
	c->format = f;
	for (size_t i = 0; i < sizeof(c->stacks) / sizeof(c->stacks[0]); i++)
		c->stacks[i].push_back(IDENTITY);
	c->a.draw_buffer = c->a.read_buffer = f.double_buffer ? GL_BACK : GL_FRONT;
	c->a.enabled.insert(GL_DITHER);
	init_maps(c);
	s->contexts.insert(c);
	gpu::PrepareCombiners();		// A program may draw them (GL_COMBINE, or fog after two units)
	return c;
}

void ContextDelete(Context *c)
{
	if (c == NULL)
		return;
	c->shared->contexts.erase(c);
	delete_aux(c);
	if (c->target)
		gpu::TargetDelete(c->target);
	if (c->stipple_texture)
		gpu::TextureDelete(c->stipple_texture);
	if (c->picture_texture)
		gpu::TextureDelete(c->picture_texture);
	delete c;
}

bool ContextSetSize(Context *c, int w, int h)
{
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	if (w > 2048) w = 2048;
	if (h > 2048) h = 2048;
	if (!c->sized) {
		// The viewport and scissor box start as the first drawable's size
		c->a.viewport[2] = c->a.scissor_box[2] = w;
		c->a.viewport[3] = c->a.scissor_box[3] = h;
		c->sized = true;
	}
	if (c->target && c->w == w && c->h == h)
		return true;
	// The auxiliary buffers go with the drawable; those in use come back
	// at the new size, empty
	delete_aux(c);
	if (c->target)
		gpu::TargetDelete(c->target);
	c->target = NULL;
	c->w = w;
	c->h = h;
	c->stencil_ok = false;
	c->target = gpu::TargetNew(w, h, c->format.stencil != 0);
	if (!c->target) {
		Missing("drawing without a GPU");
		return false;
	}
	// The stencil bits are there only if the target could have them
	c->stencil_ok = c->format.stencil != 0 && gpu::TargetHasStencil(c->target);
	// Black, as a new drawable is; alpha one where there is no alpha
	const float black[4] = {1, 0, 0, 0};
	gpu::Clear(c->target, true, true, black);
	select_buffers(c);
	return true;
}

void ContextGetSize(const Context *c, int &w, int &h)
{
	w = c->w;
	h = c->h;
}

bool ContextDrawsToFront(const Context *c)
{
	return !c->format.double_buffer || c->a.draw_buffer == GL_FRONT || c->a.draw_buffer == GL_FRONT_AND_BACK
		|| c->a.draw_buffer == GL_FRONT_LEFT;
}

bool ContextRead(Context *c, uint32 *pixels)
{
	return c->target && gpu::Finish(c->target, pixels);
}

bool ContextReadLater(Context *c)
{
	return c->target && gpu::FinishLater(c->target);
}

const uint32 *ContextReadMap(Context *c)
{
	return c->target ? gpu::FinishMap(c->target) : NULL;
}

void ContextReadUnmap(Context *c)
{
	if (c->target)
		gpu::FinishUnmap(c->target);
}


/*
 *  A call
 */

uint32 ContextCall(Context *c, int f, const Arg *a)
{
	if (f < 0 || f >= F_COUNT)
		return 0;
	// A call made while a list is made is kept in it. Under GL_COMPILE it
	// does nothing else; under GL_COMPILE_AND_EXECUTE it goes on to run.
	if (c->list_mode && !unlisted[f] && f != F_glNewList) {
		record(c, f, a);
		if (c->list_mode == GL_COMPILE)
			return 0;
	}
	// The variants of glVertex, glColor and the rest: most of the calls made
	if (immediate[f].what != IM_NONE) {
		call_immediate(c, f, a);
		return 0;
	}
	// Between glBegin and glEnd only a few calls may come. The others, and
	// calls with arguments that are wrong, set the error and do nothing.
	if (c->in_begin && !call_in_begin[f]) {
		set_error(c, GL_INVALID_OPERATION);
		// glGetError says so at once, and the error stays for the next one
		return f == F_glGetError ? GL_INVALID_OPERATION : 0;
	}
	if (const Check check = call_checks[f])
		if (const uint32 e = check(c, f, a)) {
			set_error(c, e);
			return 0;
		}
	if (const Handler h = handlers[f])
		return h(c, f, a);
	Missing(call_names[f]);
	return 0;
}

}	// namespace gl
