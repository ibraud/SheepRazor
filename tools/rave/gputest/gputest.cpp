/*
 *  gputest.cpp - Run the GPU back end (RAVE's and OpenGL's) without the emulator
 *
 *  Builds SheepRazor/src/gpu/gpu_sdl.cpp as it is, draws a few
 *  triangles into a small target and checks the pixels that come back.
 *  It is the way to try a kind of GPU (SDL_GPU_DRIVER=vulkan, direct3d12,
 *  metal) on a host where the emulator itself is not set up.
 *
 *    c++ -std=c++17 -Itools/rave/gputest -ISheepRazor/src/gpu \
 *        tools/rave/gputest/gputest.cpp SheepRazor/src/gpu/gpu_sdl.cpp \
 *        $(pkg-config --cflags --libs sdl3) -o gputest
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 */

#include "sysdeps.h"
#include "gpu.h"

using namespace gpu;

static const int W = 64, H = 64;
static uint32 pixels[W * H];
static int failures = 0;

static Vertex vert(float x, float y, float z, uint32 argb, float u = 0, float v = 0)
{
	Vertex r;
	memset(&r, 0, sizeof(r));
	r.x = x; r.y = y; r.z = z; r.inv_w = 1;
	r.a = (argb >> 24) / 255.0f; r.r = ((argb >> 16) & 0xff) / 255.0f;
	r.g = ((argb >> 8) & 0xff) / 255.0f; r.b = (argb & 0xff) / 255.0f;
	r.u = u; r.v = v;
	r.kr = r.kg = r.kb = 1;
	return r;
}

// A rectangle as two triangles
static void quad(void *target, const State &s, float x0, float y0, float x1, float y1, float z, uint32 argb)
{
	Vertex v[6] = {
		vert(x0, y0, z, argb, 0, 0), vert(x1, y0, z, argb, 1, 0), vert(x1, y1, z, argb, 1, 1),
		vert(x0, y0, z, argb, 0, 0), vert(x1, y1, z, argb, 1, 1), vert(x0, y1, z, argb, 0, 1)
	};
	Draw(target, s, v, 6);
}

static void expect(const char *what, int x, int y, uint32 want)
{
	const uint32 got = pixels[y * W + x];
	bool ok = true;
	for (int shift = 0; shift < 24; shift += 8) {		// Alpha is not compared
		const int d = (int)((got >> shift) & 0xff) - (int)((want >> shift) & 0xff);
		if (d < -3 || d > 3)
			ok = false;
	}
	printf("%s  %-44s at %2d,%2d: %06x%s\n", ok ? "ok  " : "FAIL", what, x, y, got & 0xffffff, ok ? "" : " (wrong)");
	if (!ok) {
		printf("      wanted %06x\n", want & 0xffffff);
		failures++;
	}
}

// The first frame: a quarter of the target for each of plain colour, depth,
// texture and blending, and a shaded triangle over the texture
static void draw_frame(void *target, void *tex, const State &s)
{
	const float black[4] = {1, 0, 0, 0};
	Clear(target, true, true, black);

	// Plain colour, top left quarter
	quad(target, s, 0, 0, 32, 32, 0.5f, 0xffff0000);

	// Depth: green is nearer and drawn first, blue behind it must lose
	quad(target, s, 32, 0, 64, 32, 0.25f, 0xff00ff00);
	quad(target, s, 32, 0, 64, 32, 0.75f, 0xff0000ff);

	// Texture: left half white, right half blue, unfiltered, bottom left quarter
	State t = s;
	t.texture = tex;
	quad(target, t, 0, 32, 32, 64, 0.5f, 0xffffffff);

	// Blending: half-transparent white over red, bottom right quarter
	quad(target, s, 32, 32, 64, 64, 0.5f, 0xffff0000);
	State b = s;
	b.blend = 1;
	b.z_func = 7;
	quad(target, b, 32, 32, 64, 64, 0.5f, 0x80ffffff);

	// Colours across a triangle, over the texture's white half
	State g = s;
	g.z_func = 7;
	Vertex tri[3] = { vert(0, 32, 0, 0xffff0000), vert(16, 32, 0, 0xff0000ff), vert(0, 64, 0, 0xffff0000) };
	Draw(target, g, tri, 3);
}

static void check_frame()
{
	expect("plain colour", 16, 16, 0xff0000);
	expect("top left corner is the top left", 1, 1, 0xff0000);
	expect("depth test keeps the nearer one", 48, 16, 0x00ff00);
	expect("texture, left half", 12, 60, 0xffffff);
	expect("texture, right half", 24, 48, 0x0000ff);
	expect("blending", 48, 48, 0xff8080);
	expect("colour at a corner of a shaded triangle", 1, 34, 0xe70018);
	expect("colour halfway along its top edge", 8, 32, 0x780087);
}

// "gputest forbid": told not to use the GPU before its first use, the back
// end has none and gives the reason as its driver's name
static int forbid_test()
{
	Forbid("told not to");
	const bool ok = !Available() && !strcmp(DriverName(), "told not to") && TargetNew(W, H) == NULL;
	printf("%s forbidden: available %d, driver \"%s\"\n", ok ? "ok  " : "FAIL", (int)Available(), DriverName());
	return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		printf("SDL_Init: %s; trying without a display\n", SDL_GetError());
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		if (!SDL_Init(SDL_INIT_VIDEO)) {
			printf("SDL_Init: %s\n", SDL_GetError());
			return 2;
		}
	}
	if (argc > 1 && !strcmp(argv[1], "forbid"))
		return forbid_test();
	if (!Available()) {
		printf("no GPU: %s\n", DriverName());
		return 2;
	}
	printf("GPU API: %s\n", DriverName());

	void *target = TargetNew(W, H);
	if (!target) {
		printf("no target\n");
		return 2;
	}

	State s;
	memset(&s, 0, sizeof(s));
	s.z_func = 1;		// Nearer (smaller z) wins
	s.z_write = true;
	const uint32 texels[4] = {0xffffffff, 0xff0000ff, 0xffffffff, 0xff0000ff};
	void *tex = TextureNew(2, 2, texels);

	draw_frame(target, tex, s);
	if (!Finish(target, pixels)) {
		printf("FAIL  nothing came back\n");
		return 1;
	}
	check_frame();

	// A second frame must start from the first one's picture
	State g = s;
	g.z_func = 7;
	quad(target, g, 0, 0, 8, 8, 0, 0xffffff00);
	Finish(target, pixels);
	expect("second frame, new", 4, 4, 0xffff00);
	expect("second frame, kept", 16, 16, 0xff0000);

	TextureDelete(tex);
	TargetDelete(target);
	printf(failures ? "%d failed\n" : "all passed\n", failures);
	SDL_Quit();
	return failures ? 1 : 0;
}
