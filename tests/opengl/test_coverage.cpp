/*
 *  test_coverage.cpp - What of OpenGL 1.0 to 1.2 the state machine answers
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 *
 *  Asks the state machine (SheepRazor/src/opengl/gl_*.cpp), built around a
 *  pretend guest and a pretend GPU as in test_state.cpp, about every
 *  command and enumerant of OpenGL 1.0, 1.1 and 1.2 and of the extensions
 *  Apple's OpenGL for Mac OS 9 has (gl_spec.inc, from Khronos' registry by
 *  tools/gl/mkcoverage.py), and prints one line for each:
 *
 *    call      each call the guest library exports, made once with zero
 *              arguments: "handled", or "not done" when the state machine
 *              reports the call itself as not done (it has no handler, or says so)
 *    absent    a command of the specification that the library does not export
 *    get       each glGet name: how many values glGetFloatv gives, or
 *              INVALID_ENUM
 *    enable    each capability: whether turning it on changes what reaches
 *              the GPU for a scene made to show it (a lit or unlit textured
 *              triangle, a line and a point), and what was reported
 *    set       a call with one value of a parameter: the same, with the error
 *    image     each pixel format and type: whether glTexImage2D, glDrawPixels
 *              and glReadPixels take it
 *
 *  tests/opengl/run.sh compares the lines with coverage.txt. A line that
 *  changes is a feature gained or lost: check it, then update coverage.txt
 *  (run.sh says how). It shows what answers, not that the answer is right;
 *  test_state.cpp and gltest check that.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#if __has_include("../../SheepRazor/src/gpu/gpu.h")
#include "../../SheepRazor/src/gpu/gpu.h"
#define GPU_NS gpu
#else
#include "../../SheepRazor/src/rave/rave_gpu.h"
#define GPU_NS rave_gpu
#endif
#include "../../SheepRazor/src/opengl/gl_context.h"

#include <stdarg.h>
#include <functional>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

// --- The pretend guest ---

uint32 guest_base = 0x10000000;
uint32 RAMBase = guest_base, RAMSize = 4 << 20;
uint8 *guest_memory;

static uint32 ram_next;
static uint32 alloc(uint32 size)
{
	const uint32 a = ram_next;
	ram_next += (size + 15) & ~15;
	memset(Mac2HostAddr(a), 0, size);
	return a;
}
static void put_float(uint32 at, float x) { uint32 u; memcpy(&u, &x, 4); WriteMacInt32(at, u); }
static void put_double(uint32 at, double x) { uint64 u; memcpy(&u, &x, 8); WriteMacInt32(at, (uint32)(u >> 32)); WriteMacInt32(at + 4, (uint32)u); }
static uint32 floats(std::initializer_list<float> v)
{
	const uint32 a = alloc(4 * (uint32)v.size());
	uint32 p = a;
	for (float x : v) { put_float(p, x); p += 4; }
	return a;
}
static uint32 doubles(std::initializer_list<double> v)
{
	const uint32 a = alloc(8 * (uint32)v.size());
	uint32 p = a;
	for (double x : v) { put_double(p, x); p += 8; }
	return a;
}


// --- What the state machine reported, and the pretend GPU ---

static std::set<std::string> notes;			// Missing(), since the last fresh()
static uint32 gpu_hash;						// Of everything drawn since the last fresh()
static int gpu_draws, gpu_uploads;

static void mix(const void *p, size_t n)
{
	const uint8 *b = (const uint8 *)p;
	for (size_t i = 0; i < n; i++)
		gpu_hash = (gpu_hash ^ b[i]) * 16777619u;
}
template <class T> static void mix(const T &x) { mix(&x, sizeof(x)); }

namespace gl {
void Note(const char *, ...) {}
void Missing(const char *what) { notes.insert(what); }
}

static int fake_target, fake_texture[64], next_texture;

namespace GPU_NS {

void Forbid(const char *) {}
bool Available() { return true; }
const char *DriverName() { return "pretend"; }
int TextureUnits() { return 2; }
bool Volumes() { return true; }
bool Combiners() { return true; }
void PrepareCombiners() {}
void *TextureNew3D(int, int, int, int) { return NULL; }
void TextureUpdateBox(void *, int, int, int, int, int, int, int, const uint32 *) {}

void *TargetNew(int, int, bool) { return &fake_target; }
bool TargetHasStencil(void *) { return true; }
void TargetDelete(void *) {}
void *TargetNewColor(void *) { return &fake_target; }
void *TextureNew(int w, int h, const uint32_t *argb)
{
	mix(argb, 4 * (size_t)w * h);
	return &fake_texture[next_texture++ % 64];
}
void TextureUpdate(void *, int, int, const uint32_t *) {}
void *TextureNewLevels(int, int, int) { return &fake_texture[next_texture++ % 64]; }
void TextureUpdateRect(void *, int, int, int, int w, int h, const uint32_t *argb)
{
	gpu_uploads++;
	mix(argb, 4 * (size_t)w * h);
}
// A picture of glBitmap or glDrawPixels, as TextureNew's
void TextureUpdateFresh(void *, int, int, int w, int h, const uint32_t *argb) { mix(argb, 4 * (size_t)w * h); }
void TextureDelete(void *) {}

void Draw(void *, const State &s, const Vertex *v, int n, const VertexMore *)
{
	gpu_draws++;
	// The state field by field: the textures are pointers, and the padding is not ours
	mix(s.z_func); mix(s.z_write); mix(s.persp_z); mix(s.blend); mix(s.texture != NULL); mix(s.filter);
	mix(s.tex_op); mix(s.alpha_func); mix(s.alpha_ref); mix(s.src_factor); mix(s.dst_factor); mix(s.blend_constant);
	mix(s.color_mask_off); mix(s.sample); mix(s.max_level); mix(s.scissor); mix(s.sx); mix(s.sy); mix(s.sw);
	mix(s.sh); mix(s.env1); mix(s.texture1 != NULL); mix(s.filter1); mix(s.sample1); mix(s.max_level1);
	mix(s.blend_op); mix(s.src_mode); mix(s.lod_bias); mix(s.lod_bias1); mix(s.logic_op);
	if (s.tex_op & TEXOP_BLEND)
		mix(s.env_color, sizeof(s.env_color));
	if (s.env1 == ENV1_BLEND || s.env1 == ENV1_BLEND_ALL)
		mix(s.env_color1, sizeof(s.env_color1));
	mix(s.stencil_test);
	if (s.stencil_test) {
		mix(s.stencil_func); mix(s.stencil_ref); mix(s.stencil_mask); mix(s.stencil_write);
		mix(s.stencil_fail); mix(s.stencil_zfail); mix(s.stencil_zpass);
	}
	mix(n);
	for (int i = 0; i < n; i++) {
		const float f[] = {v[i].x, v[i].y, v[i].z, v[i].inv_w, v[i].r, v[i].g, v[i].b, v[i].a, v[i].u, v[i].v,
			v[i].kr, v[i].kg, v[i].kb, v[i].sr, v[i].sg, v[i].sb};
		mix(f, sizeof(f));
	}
}
void DrawCovered(void *target, const State &s, const Vertex *v, const Cover *c, int n)
{
	// Drawn by coverage: another drawing than the same triangles plain
	mix(1);
	for (int i = 0; i < n; i++)
		mix(c[i].m, sizeof(c[i].m));
	Draw(target, s, v, n);
}
void Clear(void *, bool color, bool depth, const float *argb, bool stencil, uint8_t value)
{
	mix(color); mix(depth); mix(argb, 16); mix(stencil); mix(value);
}
void Discard(void *) {}
void Flush(void *) {}
void Wait(void *) {}
bool Finish(void *, uint32_t *pixels)
{
	for (int i = 0; i < 64 * 64; i++)
		pixels[i] = 0x80102030 + i;
	return true;
}
bool FinishRect(void *, uint32_t *pixels, int x, int y, int w, int h)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			pixels[j * 64 + i] = 0x80102030 + j * 64 + i;
	return true;
}
bool FinishLater(void *) { return true; }
const uint32_t *FinishMap(void *) { return NULL; }
void FinishUnmap(void *) {}

}


// --- The specification's lists, and ours ---

struct SpecCommand { const char *name, *where; };
struct SpecEnum { const char *name; uint32 value; const char *where, *groups; };
static const SpecCommand spec_commands[] = {
#define SPEC_COMMAND(name, where) {#name, where},
#define SPEC_ENUM(name, value, where, groups)
#include "gl_spec.inc"
#undef SPEC_COMMAND
#undef SPEC_ENUM
};
static const SpecEnum spec_enums[] = {
#define SPEC_COMMAND(name, where)
#define SPEC_ENUM(name, value, where, groups) {#name, value, where, groups},
#include "gl_spec.inc"
#undef SPEC_COMMAND
#undef SPEC_ENUM
};
static const char *const our_calls[] = {
#define GL_FUNCTION(n, name, ret, args) #name,
#include "../../SheepRazor/src/opengl/gl_functions.inc"
#undef GL_FUNCTION
};
static const int our_count = sizeof(our_calls) / sizeof(our_calls[0]);

// The value of a name of the specification
static uint32 E(const char *name)
{
	for (const SpecEnum &e : spec_enums)
		if (strcmp(e.name, name) == 0)
			return e.value;
	fprintf(stderr, "test_coverage: no enumerant %s\n", name);
	exit(2);
}

static bool in_group(const SpecEnum &e, const char *group)
{
	const size_t n = strlen(group);
	for (const char *p = e.groups; (p = strstr(p, group)) != NULL; p += n)
		if ((p == e.groups || p[-1] == ',') && (p[n] == 0 || p[n] == ','))
			return true;
	return false;
}

static bool core(const SpecEnum &e)
{
	return strcmp(e.where, "1.0") == 0 || strcmp(e.where, "1.1") == 0 || strcmp(e.where, "1.2") == 0;
}

static int F(const char *name)
{
	for (int f = 0; f < our_count; f++)
		if (strcmp(our_calls[f], name) == 0)
			return f;
	fprintf(stderr, "test_coverage: no call %s\n", name);
	exit(2);
}


// --- Calls ---

struct V {
	gl::Arg a;
	V(int v) { a.u = (uint32)v; a.d = 0; }
	V(uint32 v) { a.u = v; a.d = 0; }
	V(double v) { a.u = 0; a.d = v; }
};

static gl::Shared *shared;
static gl::Context *ctx;

static uint32 call(const char *name, std::initializer_list<V> args = {})
{
	gl::Arg a[16];
	memset(a, 0, sizeof(a));
	int n = 0;
	for (const V &v : args)
		a[n++] = v.a;
	return gl::ContextCall(ctx, F(name), a);
}

static void fresh()
{
	if (ctx)
		gl::ContextDelete(ctx);
	if (shared)
		gl::SharedDelete(shared);
	ram_next = guest_base + 0x1000;
	shared = gl::SharedNew();
	gl::Format format;
	format.double_buffer = true;
	format.alpha = 8;
	format.depth = 16;
	format.stencil = 8;
	ctx = gl::ContextNew(shared, format);
	gl::ContextSetSize(ctx, 64, 64);
	notes.clear();
	gpu_hash = 2166136261u;
	gpu_draws = gpu_uploads = 0;
}

static std::string error_name(uint32 e)
{
	switch (e) {
	case 0: return "";
	case 0x500: return "INVALID_ENUM";
	case 0x501: return "INVALID_VALUE";
	case 0x502: return "INVALID_OPERATION";
	case 0x503: return "STACK_OVERFLOW";
	case 0x504: return "STACK_UNDERFLOW";
	}
	return "an error";
}

// What was reported since fresh(), for the end of a line
static std::string reported()
{
	std::string s;
	for (const std::string &n : notes)
		s += "; not done: " + n;
	return s;
}


// --- The scene ---

// State that makes each capability show once it is on. 'lit' has lighting
// on already, under a modelview matrix that scales, for the capabilities
// that only change lighting.
static void scene_state(bool lit)
{
	const uint32 image = alloc(16);
	for (int i = 0; i < 16; i++)
		WriteMacInt8(image + i, 40 + 13 * i);
	call("glBindTexture", {E("GL_TEXTURE_2D"), 1});
	call("glTexImage2D", {E("GL_TEXTURE_2D"), 0, E("GL_RGBA"), 2, 2, 0, E("GL_RGBA"), E("GL_UNSIGNED_BYTE"), image});
	call("glTexParameteri", {E("GL_TEXTURE_2D"), E("GL_TEXTURE_MIN_FILTER"), E("GL_NEAREST")});
	call("glBlendFunc", {E("GL_SRC_ALPHA"), E("GL_ONE_MINUS_SRC_ALPHA")});
	call("glAlphaFunc", {E("GL_GREATER"), 0.1});
	call("glDepthFunc", {E("GL_LEQUAL")});
	call("glScissor", {8, 8, 16, 16});
	call("glPolygonOffset", {1.0, 1.0});
	call("glStencilFunc", {E("GL_EQUAL"), 1, 0xff});
	call("glStencilOp", {E("GL_KEEP"), E("GL_INCR"), E("GL_REPLACE")});
	call("glFogi", {E("GL_FOG_MODE"), E("GL_LINEAR")});
	call("glFogf", {E("GL_FOG_START"), 0.0});
	call("glFogf", {E("GL_FOG_END"), 2.0});
	call("glFogfv", {E("GL_FOG_COLOR"), floats({1, 0, 0, 1})});
	call("glCullFace", {E("GL_FRONT")});
	call("glLineStipple", {3, 0x5555});
	call("glLogicOp", {E("GL_XOR")});
	for (int i = 0; i < 6; i++)
		call("glClipPlane", {E("GL_CLIP_PLANE0") + i, doubles({1, 0.1 * i, 0, 0.05})});
	for (int i = 0; i < 4; i++) {
		call("glTexGeni", {E("GL_S") + i, E("GL_TEXTURE_GEN_MODE"), E("GL_OBJECT_LINEAR")});
		call("glTexGenfv", {E("GL_S") + i, E("GL_OBJECT_PLANE"), floats({0.5f, 0.25f * i, 0, 0.75f})});
	}
	for (int i = 0; i < 8; i++) {
		call("glLightfv", {E("GL_LIGHT0") + i, E("GL_DIFFUSE"), floats({0.2f, 0.1f, 0.02f * i, 1})});
		call("glLightfv", {E("GL_LIGHT0") + i, E("GL_SPECULAR"), floats({0.1f, 0.1f, 0.1f, 1})});
		call("glLightfv", {E("GL_LIGHT0") + i, E("GL_POSITION"), floats({0.3f, 0.2f * i, 1, 0})});
	}
	call("glMaterialfv", {E("GL_FRONT_AND_BACK"), E("GL_SPECULAR"), floats({0.5f, 0.5f, 0.5f, 1})});
	call("glMaterialf", {E("GL_FRONT_AND_BACK"), E("GL_SHININESS"), 4.0});
	if (lit) {
		call("glEnable", {E("GL_LIGHTING")});
		call("glEnable", {E("GL_LIGHT0")});
		call("glScalef", {0.5, 0.5, 0.5});
	}
}

// A textured triangle with a normal and colours, a line and a point
static void scene_draw()
{
	call("glBegin", {E("GL_TRIANGLES")});
	call("glNormal3f", {0.0, 0.6, 0.8});
	call("glColor4f", {1.0, 0.5, 0.25, 0.5});
	call("glTexCoord2f", {0.0, 0.0});
	call("glVertex3f", {-0.5, -0.5, 0.25});
	call("glColor4f", {0.25, 1.0, 0.5, 0.75});
	call("glTexCoord2f", {2.0, 0.0});
	call("glVertex3f", {0.75, -0.5, 0.5});
	call("glTexCoord2f", {0.0, 2.0});
	call("glVertex3f", {0.0, 0.75, -0.25});
	call("glEnd");
	call("glBegin", {E("GL_LINES")});
	call("glVertex3f", {-0.5, 0.5, 0.0});
	call("glVertex3f", {0.5, 0.25, 0.0});
	call("glEnd");
	call("glBegin", {E("GL_POINTS")});
	call("glVertex3f", {0.25, 0.25, 0.0});
	call("glEnd");
}

// Whether 'change', made after the scene's state and 'prepare', alters what
// reaches the GPU for the scene, unlit or lit. The error and the reports
// are 'change's.
static std::string effect(const std::function<void()> &change, const std::function<void()> &prepare = [] {})
{
	bool differs = false;
	std::string rest;
	for (int lit = 0; lit < 2; lit++) {
		fresh();
		scene_state(lit != 0);
		prepare();
		scene_draw();
		const uint32 plain = gpu_hash;
		const int plain_draws = gpu_draws;
		fresh();
		scene_state(lit != 0);
		prepare();
		call("glGetError");
		notes.clear();
		change();
		const uint32 e = call("glGetError");
		scene_draw();
		if (gpu_hash != plain || gpu_draws != plain_draws)
			differs = true;
		if (lit == 0)
			rest = (e ? "; " + error_name(e) : "") + reported();
	}
	return (differs ? "changes the drawing" : "no change") + rest;
}


// --- The sections ---

static void section_calls()
{
	for (int f = 0; f < our_count; f++) {
		if (strncmp(our_calls[f], "gl", 2) != 0 || strcmp(our_calls[f], "glGetString") == 0)
			continue;			// agl calls and glGetString are opengl.cpp's
		fresh();
		gl::Arg a[16];
		memset(a, 0, sizeof(a));
		gl::ContextCall(ctx, f, a);
		printf("call %s: %s\n", our_calls[f], notes.count(our_calls[f]) ? "not done" : "handled");
	}
	for (const SpecCommand &c : spec_commands) {
		bool ours = false;
		for (int f = 0; f < our_count && !ours; f++)
			ours = strcmp(our_calls[f], c.name) == 0;
		if (!ours)
			printf("absent %s (%s)\n", c.name, c.where);
	}
}

static void section_gets()
{
	for (const SpecEnum &e : spec_enums) {
		if (!in_group(e, "GetPName"))
			continue;
		fresh();
		const uint32 out = alloc(256);
		// A value no glGet gives, to count how many were written
		for (int i = 0; i < 32; i++)
			put_float(out + 4 * i, -12345.5f);
		const uint32 untouched = ReadMacInt32(out);
		call("glGetFloatv", {e.value, out});
		const uint32 err = call("glGetError");
		int n = 0;
		while (n < 32 && ReadMacInt32(out + 4 * n) != untouched)
			n++;
		if (err)
			printf("get %s (%s): %s\n", e.name, e.where, error_name(err).c_str());
		else
			printf("get %s (%s): %d\n", e.name, e.where, n);
	}
}

static void section_enables()
{
	for (const SpecEnum &e : spec_enums) {
		if (!in_group(e, "EnableCap"))
			continue;
		const uint32 cap = e.value;
		const std::string r = effect([cap] { call("glEnable", {cap}); });
		printf("enable %s (%s): %s\n", e.name, e.where, r.c_str());
	}
}

// One value of a parameter
static void set(const std::string &what, const std::function<void()> &change, const std::function<void()> &prepare = [] {})
{
	printf("set %s: %s\n", what.c_str(), effect(change, prepare).c_str());
}

static void section_sets()
{
	const uint32 t2 = E("GL_TEXTURE_2D"), env = E("GL_TEXTURE_ENV"), mode = E("GL_TEXTURE_ENV_MODE");
	const std::function<void()> textured = [=] { call("glEnable", {t2}); };
	const std::function<void()> blending = [=] { call("glEnable", {E("GL_BLEND")}); };
	const std::function<void()> fogged = [=] { call("glEnable", {E("GL_FOG")}); };
	// Each against GL_MODULATE, the default
	for (const char *m : {"GL_DECAL", "GL_BLEND", "GL_REPLACE", "GL_ADD", "GL_COMBINE_EXT"}) {
		const uint32 v = E(m);
		set(std::string("glTexEnv mode ") + m + " (textured)", [=] { call("glTexEnvi", {env, mode, v}); }, textured);
	}
	set("glTexEnv GL_TEXTURE_ENV_COLOR (textured, mode GL_BLEND)", [=] {
		call("glTexEnvfv", {env, E("GL_TEXTURE_ENV_COLOR"), floats({0.5f, 0.25f, 1, 1})});
	}, [=] { call("glEnable", {t2}); call("glTexEnvi", {env, mode, E("GL_BLEND")}); });
	// Each against GL_REPEAT, the default
	for (const char *m : {"GL_CLAMP", "GL_CLAMP_TO_EDGE"}) {
		const uint32 v = E(m);
		set(std::string("glTexParameter GL_TEXTURE_WRAP_S ") + m + " (textured)",
			[=] { call("glTexParameteri", {t2, E("GL_TEXTURE_WRAP_S"), v}); }, textured);
	}
	for (const char *p : {"GL_TEXTURE_BASE_LEVEL", "GL_TEXTURE_MAX_LEVEL", "GL_TEXTURE_MIN_LOD", "GL_TEXTURE_MAX_LOD",
			"GL_TEXTURE_WRAP_R", "GL_TEXTURE_PRIORITY", "GL_TEXTURE_LOD_BIAS_EXT", "GL_TEXTURE_MAX_ANISOTROPY_EXT"}) {
		const uint32 v = E(p);
		set(std::string("glTexParameter ") + p + " 1 (textured)", [=] { call("glTexParameterf", {t2, v, 1.0}); }, textured);
	}
	set("glTexParameter GL_TEXTURE_BORDER_COLOR (textured, GL_CLAMP)", [=] {
		call("glTexParameterfv", {t2, E("GL_TEXTURE_BORDER_COLOR"), floats({1, 0, 0, 1})});
	}, [=] { call("glEnable", {t2}); call("glTexParameteri", {t2, E("GL_TEXTURE_WRAP_S"), E("GL_CLAMP")}); });
	// Each against GL_FUNC_ADD, the default
	for (const char *m : {"GL_FUNC_SUBTRACT_EXT", "GL_FUNC_REVERSE_SUBTRACT_EXT", "GL_MIN_EXT", "GL_MAX_EXT"}) {
		const uint32 v = E(m);
		set(std::string("glBlendEquationEXT ") + m + " (blending)", [=] { call("glBlendEquationEXT", {v}); }, blending);
	}
	for (const char *m : {"GL_CONSTANT_COLOR_EXT", "GL_ONE_MINUS_CONSTANT_COLOR_EXT", "GL_CONSTANT_ALPHA_EXT",
			"GL_ONE_MINUS_CONSTANT_ALPHA_EXT"}) {
		const uint32 v = E(m);
		// Against GL_ONE, which is what a factor the state machine does not know is drawn as
		set(std::string("glBlendFunc ") + m + ", GL_ZERO with glBlendColorEXT (blending, GL_ONE, GL_ZERO)", [=] {
			call("glBlendColorEXT", {0.5, 0.25, 0.125, 0.5});
			call("glBlendFunc", {v, E("GL_ZERO")});
		}, [=] { call("glEnable", {E("GL_BLEND")}); call("glBlendFunc", {E("GL_ONE"), E("GL_ZERO")}); });
	}
	for (const char *m : {"GL_SINGLE_COLOR", "GL_SEPARATE_SPECULAR_COLOR"}) {
		const uint32 v = E(m);
		set(std::string("glLightModel GL_LIGHT_MODEL_COLOR_CONTROL ") + m,
			[=] { call("glLightModeli", {E("GL_LIGHT_MODEL_COLOR_CONTROL"), v}); });
	}
	set("glLightModel GL_LIGHT_MODEL_LOCAL_VIEWER", [=] { call("glLightModeli", {E("GL_LIGHT_MODEL_LOCAL_VIEWER"), 1}); });
	set("glShadeModel GL_FLAT", [=] { call("glShadeModel", {E("GL_FLAT")}); });
	for (const char *m : {"GL_POINT", "GL_LINE"}) {
		const uint32 v = E(m);
		set(std::string("glPolygonMode ") + m, [=] { call("glPolygonMode", {E("GL_FRONT_AND_BACK"), v}); });
	}
	for (const char *m : {"GL_EXP", "GL_EXP2"}) {
		const uint32 v = E(m);
		set(std::string("glFog mode ") + m + " (fog)", [=] { call("glFogi", {E("GL_FOG_MODE"), v}); }, fogged);
	}
	// Each against GL_OBJECT_LINEAR, which the scene sets
	for (const char *m : {"GL_EYE_LINEAR", "GL_SPHERE_MAP", "GL_NORMAL_MAP_NV", "GL_REFLECTION_MAP_NV"}) {
		const uint32 v = E(m);
		set(std::string("glTexGen mode ") + m + " (textured, GL_TEXTURE_GEN_S)",
			[=] { call("glTexGeni", {E("GL_S"), E("GL_TEXTURE_GEN_MODE"), v}); },
			[=] { call("glEnable", {t2}); call("glEnable", {E("GL_TEXTURE_GEN_S")}); });
	}
	set("glLineWidth 4", [=] { call("glLineWidth", {4.0}); });
	set("glPointSize 4", [=] { call("glPointSize", {4.0}); });
	set("glColorMask red off", [=] { call("glColorMask", {0, 1, 1, 1}); });
	set("glDepthRange 0.25 0.75", [=] { call("glDepthRange", {0.25, 0.75}); });
	set("glDrawBuffer GL_NONE", [=] { call("glDrawBuffer", {E("GL_NONE")}); });
	set("glHint GL_PERSPECTIVE_CORRECTION_HINT GL_FASTEST", [=] {
		call("glHint", {E("GL_PERSPECTIVE_CORRECTION_HINT"), E("GL_FASTEST")});
	});
	{
		uint32 h[2];
		for (int k = 0; k < 2; k++) {
			fresh();
			if (k)
				call("glPixelTransferf", {E("GL_RED_SCALE"), 0.5});
			const uint32 image = alloc(16);
			Mac_memset(image, 0x80, 16);
			call("glTexImage2D", {t2, 0, E("GL_RGBA"), 2, 2, 0, E("GL_RGBA"), E("GL_UNSIGNED_BYTE"), image});
			h[k] = gpu_hash;
		}
		printf("set glPixelTransfer GL_RED_SCALE 0.5 before a texture image: %s\n",
			h[0] != h[1] ? "changes the texels" : "no change");
	}
	set("glInterleavedArrays GL_C4UB_V3F and glDrawArrays", [=] {
		const uint32 data = alloc(16 * 3);
		for (int i = 0; i < 3; i++) {
			WriteMacInt32(data + 16 * i, 0xff8040ff);
			put_float(data + 16 * i + 4, i == 1 ? 0.5f : -0.5f);
			put_float(data + 16 * i + 8, i == 2 ? 0.5f : -0.5f);
			put_float(data + 16 * i + 12, 0);
		}
		call("glInterleavedArrays", {E("GL_C4UB_V3F"), 0, data});
		call("glDrawArrays", {E("GL_TRIANGLES"), 0, 3});
	});
	set("glCopyTexSubImage2D into the bound texture", [=] { call("glCopyTexSubImage2D", {t2, 0, 0, 0, 0, 0, 2, 2}); });
	{
		fresh();
		const uint32 image = alloc(64);
		call("glTexImage2D", {t2, 0, E("GL_RGBA"), 4, 4, 1, E("GL_RGBA"), E("GL_UNSIGNED_BYTE"), image});
		printf("set glTexImage2D with a border: taken%s\n", reported().c_str());
	}
	set("glPushAttrib GL_CURRENT_BIT, glEnable GL_FOG, glPopAttrib (fog should stay on, so change)", [=] {
		call("glPushAttrib", {E("GL_CURRENT_BIT")});
		call("glEnable", {E("GL_FOG")});
		call("glPopAttrib");
	});
	// A list keeps the values a call was given when it was recorded
	{
		uint32 h[2];
		for (int k = 0; k < 2; k++) {
			fresh();
			scene_state(true);
			const uint32 v = floats({1, 0, 0, 1});
			if (k == 0)
				call("glMaterialfv", {E("GL_FRONT_AND_BACK"), E("GL_DIFFUSE"), v});
			else {
				call("glNewList", {1, E("GL_COMPILE")});
				call("glMaterialfv", {E("GL_FRONT_AND_BACK"), E("GL_DIFFUSE"), v});
				call("glEndList");
				put_float(v, 0);
				put_float(v + 4, 1);
				call("glCallList", {1});
			}
			scene_draw();
			h[k] = gpu_hash;
		}
		printf("set glMaterialfv in a display list, its values changed before glCallList: %s\n",
			h[0] == h[1] ? "the recorded values" : "the values at glCallList (wrong)");
	}
}

// A format and type that OpenGL 1.2 allows together
static bool pair_allowed(const char *format, const char *type)
{
	if (strcmp(type, "GL_BITMAP") == 0)
		return strcmp(format, "GL_COLOR_INDEX") == 0 || strcmp(format, "GL_STENCIL_INDEX") == 0;
	const bool three = strstr(type, "3_3_2") || strstr(type, "2_3_3") || strstr(type, "5_6_5");
	const bool four = strstr(type, "4_4_4_4") || strstr(type, "5_5_5") || strstr(type, "8_8_8_8") || strstr(type, "10_10_10");
	if (three)
		return strcmp(format, "GL_RGB") == 0;
	if (four)
		return strcmp(format, "GL_RGBA") == 0 || strcmp(format, "GL_BGRA") == 0 || strcmp(format, "GL_ABGR_EXT") == 0;
	return true;
}

static void section_images()
{
	static const char *const formats[] = {
		"GL_COLOR_INDEX", "GL_STENCIL_INDEX", "GL_DEPTH_COMPONENT", "GL_RED", "GL_GREEN", "GL_BLUE", "GL_ALPHA",
		"GL_RGB", "GL_RGBA", "GL_LUMINANCE", "GL_LUMINANCE_ALPHA", "GL_BGR", "GL_BGRA", "GL_ABGR_EXT"
	};
	static const char *const types[] = {
		"GL_UNSIGNED_BYTE", "GL_BYTE", "GL_BITMAP", "GL_UNSIGNED_SHORT", "GL_SHORT", "GL_UNSIGNED_INT", "GL_INT",
		"GL_FLOAT", "GL_UNSIGNED_BYTE_3_3_2", "GL_UNSIGNED_BYTE_2_3_3_REV", "GL_UNSIGNED_SHORT_5_6_5",
		"GL_UNSIGNED_SHORT_5_6_5_REV", "GL_UNSIGNED_SHORT_4_4_4_4", "GL_UNSIGNED_SHORT_4_4_4_4_REV",
		"GL_UNSIGNED_SHORT_5_5_5_1", "GL_UNSIGNED_SHORT_1_5_5_5_REV", "GL_UNSIGNED_INT_8_8_8_8",
		"GL_UNSIGNED_INT_8_8_8_8_REV", "GL_UNSIGNED_INT_10_10_10_2", "GL_UNSIGNED_INT_2_10_10_10_REV"
	};
	const uint32 t2 = E("GL_TEXTURE_2D");
	for (const char *format : formats)
		for (const char *type : types) {
			if (!pair_allowed(format, type))
				continue;
			const uint32 fv = E(format), tv = E(type);
			const bool colour = strcmp(format, "GL_COLOR_INDEX") && strcmp(format, "GL_STENCIL_INDEX")
				&& strcmp(format, "GL_DEPTH_COMPONENT");
			// A texture image: taken when pixels reach the GPU and nothing is reported
			fresh();
			uint32 image = alloc(256);
			Mac_memset(image, 0x5a, 256);
			call("glTexImage2D", {t2, 0, E("GL_RGBA"), 2, 2, 0, fv, tv, image});
			const bool tex_taken = gpu_uploads > 0 && notes.empty() && call("glGetError") == 0;
			// glDrawPixels: taken when something is drawn
			fresh();
			image = alloc(256);
			Mac_memset(image, 0x5a, 256);
			call("glRasterPos2f", {0.0, 0.0});
			call("glDrawPixels", {2, 2, fv, tv, image});
			const bool draw_taken = gpu_draws > 0 && notes.empty();
			// glReadPixels: taken when the guest's memory is written
			fresh();
			image = alloc(256);
			Mac_memset(image, 0x5a, 256);
			call("glReadPixels", {0, 0, 2, 2, fv, tv, image});
			bool read_taken = false;
			for (int i = 0; i < 64 && !read_taken; i++)
				read_taken = ReadMacInt8(image + i) != 0x5a;
			if (colour)
				printf("image %s %s: glTexImage2D %s, glDrawPixels %s, glReadPixels %s\n", format + 3, type + 3,
					tex_taken ? "yes" : "no", draw_taken ? "yes" : "no", read_taken ? "yes" : "no");
			else
				printf("image %s %s: glDrawPixels %s, glReadPixels %s\n", format + 3, type + 3,
					draw_taken ? "yes" : "no", read_taken ? "yes" : "no");
		}
	for (const SpecEnum &e : spec_enums) {
		if (!in_group(e, "InternalFormat") || !core(e))
			continue;
		fresh();
		const uint32 image = alloc(256);
		call("glTexImage2D", {t2, 0, e.value, 2, 2, 0, E("GL_RGBA"), E("GL_UNSIGNED_BYTE"), image});
		const uint32 err = call("glGetError");
		printf("internal format %s (%s): %s\n", e.name, e.where, err ? error_name(err).c_str() : "taken");
	}
}

int main()
{
	guest_memory = (uint8 *)calloc(RAMSize, 1);
	section_calls();
	section_gets();
	section_enables();
	section_sets();
	section_images();
	return 0;
}
