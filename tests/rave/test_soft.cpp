/*
 *  test_soft.cpp - The RAVE rasteriser (rave_soft.cpp) alone
 *
 *  Small pictures whose every pixel can be said in advance: which pixels a
 *  triangle owns, the depth and alpha tests, the clip, texels, blending,
 *  the colour mask and bitmaps. test_engine.cpp pins the arithmetic of
 *  larger scenes by digest; this says what is right.
 *
 *  Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
 */

#include "sysdeps.h"
#include "rave_soft.h"

#include <memory>

using namespace rave;
using namespace rave_gpu;

static const int W = 8, H = 8;
static int failures = 0, checks = 0;

static void check(bool ok, const char *what, int x = -1, int y = -1, uint32 got = 0)
{
	checks++;
	if (ok)
		return;
	failures++;
	if (x < 0)
		printf("FAIL %s\n", what);
	else
		printf("FAIL %s at %d,%d: %08x\n", what, x, y, got);
}

static Vertex vert(float x, float y, float z, uint32 argb, float u = 0, float v = 0)
{
	Vertex r;
	r.x = x; r.y = y; r.z = z; r.inv_w = 1;
	r.a = (argb >> 24) / 255.0f; r.r = ((argb >> 16) & 255) / 255.0f;
	r.g = ((argb >> 8) & 255) / 255.0f; r.b = (argb & 255) / 255.0f;
	r.u = u; r.v = v;
	r.kr = r.kg = r.kb = 1; r.sr = r.sg = r.sb = 0;
	return r;
}

// A rectangle as two triangles; u and v run 0 to 'repeat' across it
static void quad(Renderer &r, const State &s, float x0, float y0, float x1, float y1, float z, uint32 argb, float repeat = 1)
{
	r.Triangle(s, vert(x0, y0, z, argb, 0, 0), vert(x1, y0, z, argb, repeat, 0), vert(x1, y1, z, argb, repeat, repeat), true);
	r.Triangle(s, vert(x0, y0, z, argb, 0, 0), vert(x1, y1, z, argb, repeat, repeat), vert(x0, y1, z, argb, 0, repeat), true);
}

struct Canvas {
	uint32 pixels[W * H];
	std::unique_ptr<Renderer> r;
	explicit Canvas(const uint8 *clip = NULL)
	{
		for (int i = 0; i < W * H; i++)
			pixels[i] = 0xff000000;
		r.reset(NewSoftRenderer(W, H, pixels, clip));
	}
	// Every pixel is 'inside' within the rectangle and 'outside' elsewhere
	void expect(const char *what, int x0, int y0, int x1, int y1, uint32 inside, uint32 outside = 0xff000000)
	{
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++) {
				const bool in = x >= x0 && x < x1 && y >= y0 && y < y1;
				check(pixels[y * W + x] == (in ? inside : outside), what, x, y, pixels[y * W + x]);
			}
	}
};

static State plain()
{
	State s;
	s.z_func = CMP_LT;
	s.z_write = true;
	return s;
}

static void test_coverage()
{
	// Added to what is there: a pixel drawn twice along the shared edge would be 0x80
	Canvas c;
	State s = plain();
	s.z_func = CMP_NONE;
	s.src_factor = BF_ONE; s.dst_factor = BF_ONE;
	quad(*c.r, s, 1, 1, 7, 6, 0.5f, 0x00404040);
	c.expect("a rectangle's pixels are drawn once each", 1, 1, 7, 6, 0xff404040);

	// Pixel centres are at .5: an edge through them gives the pixel to the top and left sides only
	Canvas d;
	quad(*d.r, plain(), 1.5f, 2.5f, 4.5f, 5.5f, 0.5f, 0xffffffff);
	d.expect("edges through pixel centres", 2, 3, 5, 6, 0xffffffff);

	Canvas e;
	quad(*e.r, plain(), -20, -20, 40, 40, 0.5f, 0xff123456);
	e.expect("a rectangle larger than the picture", 0, 0, W, H, 0xff123456);
	e.r->Triangle(plain(), vert(2, 2, 0.1f, 0xffffffff), vert(6, 6, 0.1f, 0xffffffff), vert(4, 4, 0.1f, 0xffffffff), true);
	e.r->Triangle(plain(), vert(-9, 1, 0.1f, 0xffffffff), vert(-1, 1, 0.1f, 0xffffffff), vert(-5, 7, 0.1f, 0xffffffff), true);
	e.expect("no area, and all outside", 0, 0, W, H, 0xff123456);
}

static void test_depth()
{
	// What each function does with a farther rectangle (0.75) over a nearer one (0.5)
	static const bool far_wins[9] = { true, false, false, false, true, true, true, true, false };
	for (uint32 func = 0; func <= 8; func++) {
		Canvas c;
		quad(*c.r, plain(), 0, 0, 8, 8, 0.5f, 0xffff0000);
		State s = plain();
		s.z_func = func;
		quad(*c.r, s, 2, 2, 6, 6, 0.75f, 0xff0000ff);
		c.expect("Z function", 2, 2, 6, 6, far_wins[func] ? 0xff0000ff : 0xffff0000, 0xffff0000);
	}
	Canvas c;
	quad(*c.r, plain(), 0, 0, 8, 8, 0.5f, 0xffff0000);
	quad(*c.r, plain(), 0, 0, 8, 8, 0.5f, 0xff00ff00);
	c.expect("equal depth does not pass <", 0, 0, 8, 8, 0xffff0000);
	State nowrite = plain();
	nowrite.z_write = false;
	quad(*c.r, nowrite, 0, 0, 8, 8, 0.25f, 0xff00ff00);
	quad(*c.r, plain(), 0, 0, 4, 8, 0.4f, 0xff0000ff);
	c.expect("a masked Z write leaves the depth", 0, 0, 4, 8, 0xff0000ff, 0xff00ff00);
	c.r->ClearDepth();
	quad(*c.r, plain(), 0, 0, 8, 8, 0.99f, 0xffffffff);
	c.expect("a cleared depth is the farthest", 0, 0, 8, 8, 0xffffffff);

	// Depth from 1/w: the larger 1/w is nearer
	Canvas p;
	State s = plain();
	s.persp_z = true;
	Vertex v[3] = { vert(0, 0, 0.9f, 0xffff0000), vert(16, 0, 0.9f, 0xffff0000), vert(0, 16, 0.9f, 0xffff0000) };
	v[0].inv_w = v[1].inv_w = v[2].inv_w = 0.5f;
	p.r->Triangle(s, v[0], v[1], v[2], true);
	v[0].inv_w = v[1].inv_w = v[2].inv_w = 0.25f;
	v[0].z = v[1].z = v[2].z = 0.1f;
	p.r->Triangle(s, v[0], v[1], v[2], true);
	p.expect("depth from 1/w", 0, 0, 8, 8, 0xffff0000);
}

static void test_clip()
{
	uint8 clip[W * H];
	for (int i = 0; i < W * H; i++)
		clip[i] = (i % W) >= 3 && (i / W) < 5;
	Canvas c(clip);
	quad(*c.r, plain(), 0, 0, 8, 8, 0.5f, 0xffffffff);
	c.expect("only the clip's pixels are drawn", 3, 0, 8, 5, 0xffffffff);
}

static Picture checker()
{
	// 2 by 2: red, green; blue, half-transparent white
	Picture t;
	t.w = t.h = 2;
	t.has_alpha = true;
	t.argb = { 0xffff0000, 0xff00ff00, 0xff0000ff, 0x80ffffff };
	t.gpu = NULL;
	return t;
}

static void test_texture()
{
	const Picture t = checker();
	static const uint32 opaque[4] = { 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff };
	Canvas c;
	State s = plain();
	s.texture = (void *)&t;
	s.tex_op = TEXOP_DECAL;			// The texture's colour where it has alpha, the corner's elsewhere
	quad(*c.r, s, 0, 0, 8, 8, 0.5f, 0xffffffff, 2);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			check(c.pixels[y * W + x] == opaque[((y / 2) & 1) * 2 + ((x / 2) & 1)], "texels repeat, two pixels each", x, y, c.pixels[y * W + x]);

	// Filtered, 8 pixels across a red and a green texel: a texel's colour is
	// at its centre (pixels 2 and 6), and the left edge mixes with the green
	// one that repeats before it
	Picture two;
	two.w = 2; two.h = 1; two.has_alpha = false; two.gpu = NULL;
	two.argb = { 0xffff0000, 0xff00ff00 };
	Canvas f;
	s.texture = (void *)&two;
	s.tex_op = 0;
	s.filter = true;
	quad(*f.r, s, 0, 0, 8, 8, 0.5f, 0xffffffff, 1);
	static const uint32 across[8] = { 0xff9f6000, 0xffdf2000, 0xffdf2000, 0xff9f6000, 0xff609f00, 0xff20df00, 0xff20df00, 0xff609f00 };
	for (int x = 0; x < W; x++)
		check(f.pixels[x] == across[x], "filtered: 5/8 and 7/8 of the nearer texel", x, 0, f.pixels[x]);

	// Modulate scales the texture, highlight adds to it
	Canvas m;
	s.filter = false;
	s.tex_op = TEXOP_MODULATE | TEXOP_HIGHLIGHT;
	Vertex v[3] = { vert(0, 0, 0.5f, 0xffffffff), vert(16, 0, 0.5f, 0xffffffff), vert(0, 16, 0.5f, 0xffffffff) };
	for (int i = 0; i < 3; i++) {
		v[i].kr = 0.5f; v[i].kg = 1; v[i].kb = 1;
		v[i].sr = 0; v[i].sg = 0; v[i].sb = 0.25f;
	}
	m.r->Triangle(s, v[0], v[1], v[2], true);
	m.expect("modulate and highlight", 0, 0, 8, 8, 0xff800040);
}

static void test_blending()
{
	Canvas c;
	State s = plain();
	s.z_func = CMP_ALWAYS;
	s.blend = BLEND_INTERPOLATE;
	quad(*c.r, s, 0, 0, 8, 8, 0.5f, 0x80ffffff);
	c.expect("half white over black, by alpha", 0, 0, 8, 8, 0xff808080);
	s.blend = BLEND_PREMULTIPLY;
	quad(*c.r, s, 0, 0, 8, 8, 0.5f, 0x80202020);
	c.expect("colours that hold their alpha are added", 0, 0, 8, 8, 0xff606060);

	Canvas g;
	s.src_factor = BF_DST_COLOR; s.dst_factor = BF_ZERO;
	quad(*g.r, plain(), 0, 0, 8, 8, 0.5f, 0xff8040ff);
	quad(*g.r, s, 0, 0, 8, 8, 0.5f, 0xff80ff40);
	g.expect("OpenGL's factors: source times destination", 0, 0, 8, 8, 0xff404040);

	Canvas a;
	s = plain();
	s.alpha_func = CMP_GE;
	s.alpha_ref = 0.5f;
	Vertex v[3] = { vert(0, 0, 0.5f, 0x00ffffff), vert(16, 0, 0.5f, 0xffffffff), vert(0, 16, 0.5f, 0x00ffffff) };
	a.r->Triangle(s, v[0], v[1], v[2], true);
	// Alpha rises with x; the centre of pixel 7 is the first at a half or more... 7.5 / 16 < 0.5: none pass
	a.expect("alpha test: below the reference everywhere", 0, 0, 0, 0, 0);
	v[1].x = 8;
	a.r->Triangle(s, v[0], v[1], v[2], true);
	for (int x = 0; x < W; x++)
		check((a.pixels[x] != 0xff000000) == (x >= 4), "alpha test: the pixels at a half or more", x, 0, a.pixels[x]);

	Canvas k;
	quad(*k.r, plain(), 0, 0, 8, 8, 0.5f, 0xff112233);
	s = plain();
	s.color_mask_off = 1 | 4;		// Neither red nor blue
	quad(*k.r, s, 0, 0, 8, 8, 0.25f, 0xffffffff);
	k.expect("colours not written stay", 0, 0, 8, 8, 0xff11ff33);
}

static void test_bitmap_and_clear()
{
	Canvas c;
	const float bg[4] = { 1, 0.5f, 0.25f, 2.0f };	// a r g b; beyond 1 is 1
	c.r->ClearColor(bg);
	c.expect("clear colour, rounded to the nearest", 0, 0, 8, 8, 0xff8040ff);
	const Picture t = checker();
	c.r->Bitmap(t, 7, 7);
	c.r->Bitmap(t, -1, -1);
	check(c.pixels[7 * W + 7] == 0xffff0000, "a bitmap over the far corner", 7, 7, c.pixels[7 * W + 7]);
	check(c.pixels[0] == 0x80ffffff, "a bitmap over the near corner: alpha of a half is drawn", 0, 0, c.pixels[0]);
	Picture faint = checker();
	faint.argb[0] = 0x7f123456;
	c.r->Bitmap(faint, 3, 3);
	check(c.pixels[3 * W + 3] == 0xff8040ff, "a bitmap's pixel under a half is not drawn", 3, 3, c.pixels[3 * W + 3]);
	check(c.pixels[3 * W + 4] == 0xff00ff00, "and the one beside it is", 4, 3, c.pixels[3 * W + 4]);
	check(c.r->Finish(), "the picture is always up to date");
}

int main()
{
	test_coverage();
	test_depth();
	test_clip();
	test_texture();
	test_blending();
	test_bitmap_and_clear();
	printf("rasteriser: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
