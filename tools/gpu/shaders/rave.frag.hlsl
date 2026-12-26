// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Fragment shader of the RAVE engine's GPU backend (SheepRazor/src/gpu/gpu_sdl.cpp).
// tools/gpu/mkshaders.py compiles this for each kind of GPU.

Texture2D tex : register(t0, space2);
SamplerState smp : register(s0, space2);
Texture2D tex1 : register(t1, space2);		// Texture unit 1, when b.y says so
SamplerState smp1 : register(s1, space2);
// OpenGL's 3D textures: unit 0's when v.x says so, and unit 1's when v.y does.
// Each is sampled as its unit's 2D texture would be (the same sampler state).
Texture3D vol : register(t2, space2);
SamplerState vsmp : register(s2, space2);
Texture3D vol1 : register(t3, space2);
SamplerState vsmp1 : register(s3, space2);
Texture2D dst : register(t4, space2);		// A copy of the target, where l.z asks for a logic op that reads it
SamplerState dsts : register(s4, space2);
Texture2D img : register(t5, space2);		// A picture laid over the target's pixels, where t.w says so
SamplerState imgs : register(s5, space2);

cbuffer FU : register(b0, space3)
{
	float4 a;		// Textured, texture operation, alpha test, alpha reference
	float4 b;		// x: depth from 1/w instead of z; y: unit 1's environment (gpu_draw.h's ENV1_ values);
					// z, w: the colour goes out times z plus w (1, 0 as drawn; -1, 1 inverted; 0, 1 one)
	float4 e0;		// OpenGL's texture environment colour of unit 0
	float4 e1;		// The same of unit 1
	float4 l;		// x, y: added to the mipmap level of unit 0 and of unit 1;
					// z: OpenGL's logic op, 0 for none, else 1 for GL_CLEAR to 16 for GL_SET;
					// w: 1 where the triangles are drawn by coverage (cov_d, cov_m)
	float4 t;		// x, y: 1/width and 1/height of the target; z: its height;
					// w: gpu_draw.h's IMAGE_ bits, 0 where no picture lies over the pixels
	// Sampling by hand (see sample_by_hand), for unit 0 and unit 1. h: x, y: the size of the base level;
	// z: gpu_draw.h's HAND_ bits, 0 to leave the sampling to the sampler; w: the highest level, counted
	// from the base level, plus 32 times the level of the texture that is the base level.
	// bc: the border colour or, with HAND_TEXELS, 1/width and 1/height (and 1/depth) of the texture.
	float4 h0, bc0;
	float4 h1, bc1;
	// The picture over the pixels (see pixel_picture). im: the target pixel its (0, 0) is at, and
	// what it advances by in one pixel; imf: the fog a picture of colours takes, (1 - f) times the
	// fog colour and f
	float4 im, imf;
	float4 v;		// x, y: unit 0's, unit 1's texture is the 3D one; z, w: the depth of its base level, sampled by hand
	float4 hl;		// Sampled by hand, the level of detail is kept between x and y (unit 0), z and w (unit 1)
#ifdef COMBINERS
	// The combiners of unit 0 and unit 1, where a.y has 64 (see combine_unit). x: the colour's
	// function and arguments; y: alpha's; z, w: what the colour and alpha are multiplied by
	float4 cb0, cb1;
#endif
};

struct FIn
{
	float4 color : TEXCOORD0;
	float2 uv : TEXCOORD1;
	float3 kd : TEXCOORD2;
	float3 ks : TEXCOORD3;
	noperspective float inv_w : TEXCOORD4;
	noperspective float z : TEXCOORD5;
	float rq : TEXCOORD6;		// 0, or 1/q: see the vertex shader
	noperspective float2 uv1 : TEXCOORD7;
	noperspective float g1 : TEXCOORD8;
	float r0 : TEXCOORD9;		// Unit 0's third texture coordinate, as uv
	noperspective float r1 : TEXCOORD10;	// Unit 1's, as uv1
	float3 sum : TEXCOORD11;	// OpenGL's secondary colour
	float3 less : TEXCOORD12;	// How far under 1 the colour sum stops: the fog's share
	noperspective float4 cov_d : TEXCOORD13;
	nointerpolation float4 cov_m : TEXCOORD14;
	float4 pos : SV_Position;
};

struct FOut
{
	float4 color : SV_Target0;
	float depth : SV_Depth;
};

// --- Texture sampling by hand ---
//
// OpenGL 1.2.1's 3.8.5 to 3.8.7, texel by texel, where the GPU's samplers
// do not do what it says: GL_CLAMP under a linear filter, which mixes in
// the border at the texture's edges, and textures given with border
// texels. The level of detail, the choice between the magnifying and the
// minifying filter, and the mixing of texels and levels are all done here;
// the sampler only has to give single texels back (it is a nearest one).

static const int HAND_BORDER_S = 1, HAND_BORDER_T = 2, HAND_TEXELS = 4, HAND_1D = 8, HAND_MAG_LINEAR = 16,
	HAND_MIN_LINEAR = 32, HAND_MIP_NEAREST = 64, HAND_MIP_LINEAR = 128, HAND_REPEAT_S = 256, HAND_REPEAT_T = 512,
	HAND_BORDER_R = 1024, HAND_REPEAT_R = 2048;		// And 4096, always set: by hand at all

// Texel p of 'level'. Outside the level on an axis that repeats, it is the
// texel a whole number of widths away; on one clamped to the edge, the
// edge's; on one clamped with a border, the border's. With HAND_TEXELS the
// texture holds every level with its border texels round it, the levels
// side by side in its one image, and the border is read from it; without,
// the border is the colour bc.
float4 hand_texel(Texture2D tx, SamplerState sm, int2 p, int level, float4 info, float4 bc)
{
	const int flags = int(info.z);
	const int2 size0 = int2(info.xy);
	const int2 n = max(size0 >> level, int2(1, 1));
	if (flags & HAND_REPEAT_S)
		p.x = ((p.x % n.x) + n.x) % n.x;
	else if (!(flags & HAND_BORDER_S))
		p.x = clamp(p.x, 0, n.x - 1);
	if (flags & HAND_1D)
		p.y = 0;
	else if (flags & HAND_REPEAT_T)
		p.y = ((p.y % n.y) + n.y) % n.y;
	else if (!(flags & HAND_BORDER_T))
		p.y = clamp(p.y, 0, n.y - 1);
	if (flags & HAND_TEXELS) {
		// Where the level starts: after the levels before it, each two wider than itself
		int x0 = 0;
		for (int k = 0; k < 16; k++) {
			if (k >= level)
				break;
			x0 += max(size0.x >> k, 1) + 2;
		}
		const float2 at = float2(float(x0 + 1 + clamp(p.x, -1, n.x)), (flags & HAND_1D) ? 0.0 : float(1 + clamp(p.y, -1, n.y)));
		return tx.SampleLevel(sm, (at + 0.5) * bc.xy, 0.0);
	}
	if (p.x < 0 || p.x >= n.x || p.y < 0 || p.y >= n.y)
		return bc;
	// 'level' is counted from the base level, which is this level of the texture
	const int base = int(info.w) >> 5;
	return tx.SampleLevel(sm, (float2(p) + 0.5) / float2(n), float(level + base));
}

// One level's sample at st: the nearest texel, or the four round st mixed (two of a 1D texture)
float4 hand_level(Texture2D tx, SamplerState sm, float2 st, int level, bool mixed, float4 info, float4 bc)
{
	const int flags = int(info.z);
	const int2 n = max(int2(info.xy) >> level, int2(1, 1));
	// A clamped coordinate is held to 0..1 first (3.8.4)
	if (!(flags & HAND_REPEAT_S))
		st.x = saturate(st.x);
	if (!(flags & HAND_REPEAT_T))
		st.y = saturate(st.y);
	const float2 at = st * float2(n);
	if (!mixed) {
		// The texel st is in; at 1 on a clamped axis, the last one
		int2 p = int2(floor(at));
		if (!(flags & HAND_REPEAT_S))
			p.x = min(p.x, n.x - 1);
		if (!(flags & HAND_REPEAT_T))
			p.y = min(p.y, n.y - 1);
		return hand_texel(tx, sm, p, level, info, bc);
	}
	const float2 low = floor(at - 0.5), part = at - 0.5 - low;
	const int2 p = int2(low);
	const float4 t00 = hand_texel(tx, sm, p, level, info, bc);
	const float4 t10 = hand_texel(tx, sm, p + int2(1, 0), level, info, bc);
	if (flags & HAND_1D)
		return lerp(t00, t10, part.x);
	const float4 t01 = hand_texel(tx, sm, p + int2(0, 1), level, info, bc);
	const float4 t11 = hand_texel(tx, sm, p + int2(1, 1), level, info, bc);
	return lerp(lerp(t00, t10, part.x), lerp(t01, t11, part.x), part.y);
}

// The texture's colour at st. along_x and along_y are how st changes from
// one pixel to the next, across and down, for the level of detail.
// The level of detail is kept between range.x and range.y (OpenGL 1.2.1,
// 3.8.5: GL_TEXTURE_MIN_LOD and GL_TEXTURE_MAX_LOD), and it and the levels
// are counted from the base level, whose size info.xy is.
float4 sample_by_hand(Texture2D tx, SamplerState sm, float2 st, float2 along_x, float2 along_y, float bias, float4 info, float4 bc,
	float2 range)
{
	const int flags = int(info.z);
	const int top = int(info.w) & 31;
	float2 dx = along_x * info.xy, dy = along_y * info.xy;
	if (flags & HAND_1D) {
		dx.y = 0.0;
		dy.y = 0.0;
	}
	const float lambda = clamp(log2(max(max(length(dx), length(dy)), 1e-20)) + bias, range.x, range.y);
	const bool mag_linear = (flags & HAND_MAG_LINEAR) != 0, min_linear = (flags & HAND_MIN_LINEAR) != 0;
	const bool mip_nearest = (flags & HAND_MIP_NEAREST) != 0, mip_linear = (flags & HAND_MIP_LINEAR) != 0;
	// Where magnifying ends (3.8.7)
	const float c = mag_linear && !min_linear && (mip_nearest || mip_linear) ? 0.5 : 0.0;
	if (lambda <= c)
		return hand_level(tx, sm, st, 0, mag_linear, info, bc);
	if (mip_nearest) {
		const int d = lambda <= 0.5 ? 0 : min(int(ceil(lambda + 0.5)) - 1, top);
		return hand_level(tx, sm, st, d, min_linear, info, bc);
	}
	if (mip_linear) {
		const int d1 = min(int(floor(lambda)), top), d2 = min(d1 + 1, top);
		const float4 one = hand_level(tx, sm, st, d1, min_linear, info, bc);
		if (d2 == d1)
			return one;
		return lerp(one, hand_level(tx, sm, st, d2, min_linear, info, bc), frac(lambda));
	}
	return hand_level(tx, sm, st, 0, min_linear, info, bc);
}

// --- 3D textures sampled by hand ---
//
// Only in the shader compiled with VOLUME_BY_HAND (tools/gpu/mkshaders.py's
// fragment_volume), which gpu_sdl.cpp takes for the draws that need it:
// some drivers take long to compile it.
//
// As hand_texel(), hand_level() and sample_by_hand() above, with a third
// axis (OpenGL 1.2.1, 3.8.5 to 3.8.7 for three coordinates): GL_CLAMP under
// a linear filter reaches the border on each of the three axes, and eight
// texels are mixed. The texture starts at the base level. With HAND_TEXELS
// it is one image of every level with its border texels on all six sides,
// the levels side by side along x. 'depth' is the base level's.
//
// The texel fetch is written out twice a level and the level twice a
// unit, and no more: a driver that compiles the whole shader as one piece
// of straight code (Mesa's for the Raspberry Pi) takes minutes over more.
// So sample_by_hand3() settles the two levels and the filter first, and
// the place of a level in the image of border texels is found once a
// level (x0), not once a texel.

#ifdef VOLUME_BY_HAND
float4 hand_texel3(Texture3D tx, SamplerState sm, int3 p, int level, int x0, float4 info, float depth, float4 bc)
{
	const int flags = int(info.z);
	const int3 size0 = int3(int2(info.xy), int(depth));
	const int3 n = max(size0 >> level, int3(1, 1, 1));
	// A 3D texture's sizes are powers of two (3.8.1): repeating is a mask
	if (flags & HAND_REPEAT_S)
		p.x = p.x & (n.x - 1);
	else if (!(flags & HAND_BORDER_S))
		p.x = clamp(p.x, 0, n.x - 1);
	if (flags & HAND_REPEAT_T)
		p.y = p.y & (n.y - 1);
	else if (!(flags & HAND_BORDER_T))
		p.y = clamp(p.y, 0, n.y - 1);
	if (flags & HAND_REPEAT_R)
		p.z = p.z & (n.z - 1);
	else if (!(flags & HAND_BORDER_R))
		p.z = clamp(p.z, 0, n.z - 1);
	if (flags & HAND_TEXELS) {
		const float3 at = float3(float(x0 + 1 + clamp(p.x, -1, n.x)), float(1 + clamp(p.y, -1, n.y)), float(1 + clamp(p.z, -1, n.z)));
		return tx.SampleLevel(sm, (at + 0.5) * bc.xyz, 0.0);
	}
	if (p.x < 0 || p.x >= n.x || p.y < 0 || p.y >= n.y || p.z < 0 || p.z >= n.z)
		return bc;
	return tx.SampleLevel(sm, (float3(p) + 0.5) / float3(n), float(level));
}

float4 hand_level3(Texture3D tx, SamplerState sm, float3 str, int level, bool mixed, float4 info, float depth, float4 bc)
{
	const int flags = int(info.z);
	const int3 n = max(int3(int2(info.xy), int(depth)) >> level, int3(1, 1, 1));
	if (!(flags & HAND_REPEAT_S))
		str.x = saturate(str.x);
	if (!(flags & HAND_REPEAT_T))
		str.y = saturate(str.y);
	if (!(flags & HAND_REPEAT_R))
		str.z = saturate(str.z);
	const float3 at = str * float3(n);
	int x0 = 0;		// Where the level starts in the image of border texels
	for (int k = 0; k < 8; k++) {
		if (k >= level)
			break;
		x0 += max(int(info.x) >> k, 1) + 2;
	}
	if (!mixed) {
		int3 p = int3(floor(at));
		if (!(flags & HAND_REPEAT_S))
			p.x = min(p.x, n.x - 1);
		if (!(flags & HAND_REPEAT_T))
			p.y = min(p.y, n.y - 1);
		if (!(flags & HAND_REPEAT_R))
			p.z = min(p.z, n.z - 1);
		return hand_texel3(tx, sm, p, level, x0, info, depth, bc);
	}
	const float3 low = floor(at - 0.5), part = at - 0.5 - low;
	const int3 p = int3(low);
	// One texel at a time into the sum, so that few values are kept at once
	float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	for (int corner = 0; corner < 8; corner++) {
		const int3 far = int3(corner & 1, (corner >> 1) & 1, corner >> 2);
		const float3 w = lerp(1.0 - part, part, float3(far));
		sum += hand_texel3(tx, sm, p + far, level, x0, info, depth, bc) * (w.x * w.y * w.z);
	}
	return sum;
}

float4 sample_by_hand3(Texture3D tx, SamplerState sm, float3 str, float3 along_x, float3 along_y, float bias, float4 info, float depth,
	float4 bc, float2 range)
{
	const int flags = int(info.z);
	const int top = int(info.w) & 31;
	const float3 size = float3(info.xy, depth);
	const float lambda = clamp(log2(max(max(length(along_x * size), length(along_y * size)), 1e-20)) + bias, range.x, range.y);
	const bool mag_linear = (flags & HAND_MAG_LINEAR) != 0, min_linear = (flags & HAND_MIN_LINEAR) != 0;
	const bool mip_nearest = (flags & HAND_MIP_NEAREST) != 0, mip_linear = (flags & HAND_MIP_LINEAR) != 0;
	const float c = mag_linear && !min_linear && (mip_nearest || mip_linear) ? 0.5 : 0.0;
	// Magnified: the base level alone. Made smaller: the base level, the
	// level nearest (3.8.5's d), or two levels mixed (d1 and d2).
	const bool smaller = lambda > c;
	const bool mixed = smaller ? min_linear : mag_linear;
	int d1 = 0, d2 = 0;
	if (smaller && mip_nearest)
		d1 = d2 = lambda <= 0.5 ? 0 : min(int(ceil(lambda + 0.5)) - 1, top);
	else if (smaller && mip_linear) {
		d1 = min(int(floor(lambda)), top);
		d2 = min(d1 + 1, top);
	}
	float4 texel = hand_level3(tx, sm, str, d1, mixed, info, depth, bc);
	if (d2 != d1)
		texel = lerp(texel, hand_level3(tx, sm, str, d2, mixed, info, depth, bc), frac(lambda));
	return texel;
}
#endif

// --- Pictures over the target's pixels ---
//
// OpenGL's polygon stipple, and the pixels of glBitmap and glDrawPixels
// (OpenGL 1.2.1, 3.5.2, 3.6.4 and 3.7). The picture lies over the pixels of
// the target, not over the triangles drawn, which only say where. A mask
// leaves fragments where its alpha is set and takes the rest away. A
// picture of colours gives each fragment its colour, and that colour then
// goes through texturing and fog like a vertex's: c, kd and ks become what
// the vertices of a triangle of that colour would have brought.

static const int IMAGE_MASK = 1, IMAGE_COLOR = 2, IMAGE_KD = 8, IMAGE_KS = 16, IMAGE_ALPHA_ONE = 32, IMAGE_FOG = 64;

// False where the fragment is no part of the picture
bool pixel_picture(float2 at, bool textured, inout float4 c, inout float3 kd, inout float3 ks)
{
	const int mode = int(t.w);
	const float4 p = img.SampleLevel(imgs, (at - im.xy) * im.zw, 0.0);
	if (mode & IMAGE_MASK)
		return p.a >= 0.5;
	c = (mode & IMAGE_ALPHA_ONE) ? float4(p.rgb, 1.0) : p;
	kd = (mode & IMAGE_KD) ? p.rgb : float3(1.0, 1.0, 1.0);
	ks = (mode & IMAGE_KS) ? p.rgb : float3(0.0, 0.0, 0.0);
	if (mode & IMAGE_FOG) {
		// As gl_primitive.cpp's emit() has it for a vertex
		if (textured) {
			kd *= imf.a;
			ks = ks * imf.a + imf.rgb;
		} else
			c.rgb = c.rgb * imf.a + imf.rgb;
	}
	return true;
}

// OpenGL's logic ops (OpenGL 1.2.1, 4.1.9): the fragment's colour c and the
// target's, both as the 8-bit numbers the target keeps, bit by bit. 'at' is
// the fragment's place in the target, in pixels.
float4 logic_op(float4 c, float2 at, int op)
{
	const uint4 s = uint4(saturate(c) * 255.0 + 0.5);
	const uint4 d = uint4(dst.SampleLevel(dsts, at * t.xy, 0.0) * 255.0 + 0.5);
	uint4 r = s;
	if (op == 1) r = uint4(0, 0, 0, 0);
	else if (op == 2) r = s & d;
	else if (op == 3) r = s & ~d;
	else if (op == 5) r = ~s & d;
	else if (op == 6) r = d;
	else if (op == 7) r = s ^ d;
	else if (op == 8) r = s | d;
	else if (op == 9) r = ~(s | d);
	else if (op == 10) r = ~(s ^ d);
	else if (op == 11) r = ~d;
	else if (op == 12) r = s | ~d;
	else if (op == 13) r = ~s;
	else if (op == 14) r = ~s | d;
	else if (op == 15) r = ~(s & d);
	else if (op == 16) r = uint4(255, 255, 255, 255);
	return float4(r & 255) / 255.0;
}

// Antialiasing by coverage (OpenGL 1.2.1, 3.2 and 3.11): the part of the
// fragment's pixel, a square of side one, that the shape covers. See
// gpu_draw.h's Cover for what d and m hold.

// The part of the pixel centred at p inside a disc of radius r at the
// origin: the lengths the disc covers of 32 slices of the pixel
float disc_cover(float2 p, float r)
{
	float sum = 0.0;
	for (int k = 0; k < 32; k++) {
		const float x = p.x - 0.5 + (float(k) + 0.5) / 32.0;
		const float h2 = r * r - x * x;
		if (h2 > 0.0) {
			const float h = sqrt(h2);
			sum += max(min(p.y + 0.5, h) - max(p.y - 0.5, -h), 0.0);
		}
	}
	return sum / 32.0;
}

// The part of the pixel inside all of up to four straight edges: the
// pixel's square is cut by each edge in turn, and what is left is measured.
// d is the centre's distance inside each edge and m the direction of each
// one's normal, or less than 0 for no edge.
float edges_cover(float4 d, float4 m)
{
	const float4 in_edge = float4(m.x < 0.0 ? 1.0 : d.x, m.y < 0.0 ? 1.0 : d.y, m.z < 0.0 ? 1.0 : d.z, m.w < 0.0 ? 1.0 : d.w);
	const float least = min(min(in_edge.x, in_edge.y), min(in_edge.z, in_edge.w));
	// No corner of the pixel is further from its centre than 0.7072
	if (least >= 0.7072)
		return 1.0;
	if (least <= -0.7072)
		return 0.0;
	float2 p[8], q[8];
	p[0] = float2(-0.5, -0.5);
	p[1] = float2(0.5, -0.5);
	p[2] = float2(0.5, 0.5);
	p[3] = float2(-0.5, 0.5);
	p[4] = p[5] = p[6] = p[7] = float2(0.0, 0.0);
	int n = 4;
	for (int e = 0; e < 4; e++) {
		if (m[e] < 0.0)
			continue;
		const float2 normal = float2(cos(m[e]), sin(m[e]));
		int k = 0;
		for (int j = 0; j < 8; j++) {
			if (j >= n)
				break;
			const float2 a = p[j];
			float2 b = p[0];
			if (j + 1 < n)
				b = p[min(j + 1, 7)];
			const float da = d[e] + dot(normal, a), db = d[e] + dot(normal, b);
			if (da >= 0.0 && k < 8) {
				q[k] = a;
				k++;
			}
			if ((da >= 0.0) != (db >= 0.0) && k < 8) {
				q[k] = a + (b - a) * (da / (da - db));
				k++;
			}
		}
		if (k < 3)
			return 0.0;
		n = k;
		for (int c = 0; c < 8; c++)
			p[c] = q[c];
	}
	float twice = 0.0;
	for (int j = 0; j < 8; j++) {
		if (j >= n)
			break;
		const float2 a = p[j];
		float2 b = p[0];
		if (j + 1 < n)
			b = p[min(j + 1, 7)];
		twice += a.x * b.y - b.x * a.y;
	}
	return saturate(0.5 * abs(twice));
}

float coverage(float4 d, float4 m)
{
	if (m.x < -1.5)
		return disc_cover(d.xy, d.z);
	return edges_cover(d, m);
}

// --- The texel of each unit: its 3D texture's, or its 2D texture's, by hand or from the sampler ---

//
// With LEAN defined (see main) a unit has its 2D texture and the sampler
// does all the sampling. With SAMPLERS_ONLY defined the sampler does it
// too, for either kind of texture.
float4 texel0(FIn i)
{
#ifdef LEAN
	return tex.SampleBias(smp, i.uv, l.x);
#else
	if (v.x > 0.5) {
		const float3 str = float3(i.uv, i.r0);
#ifdef VOLUME_BY_HAND
		if (h0.z > 0.5)
			return sample_by_hand3(vol, vsmp, str, ddx(str), ddy(str), l.x, h0, v.z, bc0, hl.xy);
#endif
		return vol.SampleBias(vsmp, str, l.x);
	}
#ifndef SAMPLERS_ONLY
	if (h0.z > 0.5)
		return sample_by_hand(tex, smp, i.uv, ddx(i.uv), ddy(i.uv), l.x, h0, bc0, hl.xy);
#endif
	return tex.SampleBias(smp, i.uv, l.x);
#endif
}

float4 texel1(FIn i)
{
	const bool q = abs(i.g1) > 1e-30;
#ifndef LEAN
	if (v.y > 0.5) {
		const float3 str1 = q ? float3(i.uv1, i.r1) / i.g1 : float3(0.0, 0.0, 0.0);
#ifdef VOLUME_BY_HAND
		if (h1.z > 0.5)
			return sample_by_hand3(vol1, vsmp1, str1, ddx(str1), ddy(str1), l.y, h1, v.w, bc1, hl.zw);
#endif
		return vol1.SampleBias(vsmp1, str1, l.y);
	}
#endif
	const float2 uv1 = q ? i.uv1 / i.g1 : float2(0.0, 0.0);
#if !defined(LEAN) && !defined(SAMPLERS_ONLY)
	if (h1.z > 0.5)
		return sample_by_hand(tex1, smp1, uv1, ddx(uv1), ddy(uv1), l.y, h1, bc1, hl.zw);
#endif
	return tex1.SampleBias(smp1, uv1, l.y);
}

// --- The texture environment as a combiner ---
//
// This file is compiled twice: as it is, and with COMBINERS defined, for
// the draws whose units are combiners (a.y has 64). Those are few, and the
// shader without them is the smaller and the one every other draw uses.
//
// OpenGL's GL_COMBINE (EXT_texture_env_combine and ARB_texture_env_combine,
// with the dot products of the two texture_env_dot3 extensions): a unit's
// colour and its alpha are each a function of up to three arguments, and
// each argument is a source seen through an operand. gpu_draw.h's Combine
// says how the numbers are packed. A source may be the other unit's
// texture (ARB_texture_env_crossbar). OpenGL's older environments come here
// as combiners too, where the other unit is one or fog follows two units.

#ifdef COMBINERS
// A source: the unit's texel, its environment colour, the fragment's colour
// before any texture, or what the unit before left
float4 combine_source(int source, float4 texel, float4 constant, float4 primary, float4 previous)
{
	if (source == 0)
		return texel;
	if (source == 1)
		return constant;
	if (source == 2)
		return primary;
	return previous;
}

// The n-th argument: its colour from the bits of 'rgb' (source, 4 for one
// minus, 8 for the alpha in place of the colour), its alpha from those of
// 'alpha' (source, 4 for one minus). The texture is the unit's own texel,
// or the other unit's where the argument's bit says so (0x10000 << n in
// 'rgb' for the colour, 0x1000 << n in 'alpha' for alpha).
float4 combine_argument(int rgb, int alpha, int n, float4 texel, float4 other, float4 constant, float4 primary, float4 previous)
{
	const int c = (rgb >> (3 + 4 * n)) & 15, al = (alpha >> (3 + 3 * n)) & 7;
	const float4 from = combine_source(c & 3, ((rgb >> (16 + n)) & 1) ? other : texel, constant, primary, previous);
	float3 colour = (c & 8) ? from.aaa : from.rgb;
	if (c & 4)
		colour = 1.0 - colour;
	float av = combine_source(al & 3, ((alpha >> (12 + n)) & 1) ? other : texel, constant, primary, previous).a;
	if (al & 4)
		av = 1.0 - av;
	return float4(colour, av);
}

// A function of the arguments, channel by channel; the dot products (6 and
// 7) are of the colours, and the same in every channel
float4 combine_function(int f, float4 a0, float4 a1, float4 a2)
{
	if (f == 0)
		return a0;
	if (f == 1)
		return a0 * a1;
	if (f == 2)
		return a0 + a1;
	if (f == 3)
		return a0 + a1 - 0.5;
	if (f == 4)
		return a0 * a2 + a1 * (1.0 - a2);
	if (f == 5)
		return a0 - a1;
	const float d = 4.0 * dot(a0.rgb - 0.5, a1.rgb - 0.5);
	return float4(d, d, d, d);
}

// What a unit leaves, by its combiner cb, from its own texel and the other unit's
float4 combine_unit(float4 cb, float4 texel, float4 other, float4 constant, float4 primary, float4 previous)
{
	const int rgb = int(cb.x), alpha = int(cb.y);
	if (rgb & 0x8000)
		texel.rgb = float3(0.0, 0.0, 0.0);		// A texture without colour of its own
	if (rgb & 0x80000)
		other.rgb = float3(0.0, 0.0, 0.0);
	const float4 a0 = combine_argument(rgb, alpha, 0, texel, other, constant, primary, previous);
	const float4 a1 = combine_argument(rgb, alpha, 1, texel, other, constant, primary, previous);
	const float4 a2 = combine_argument(rgb, alpha, 2, texel, other, constant, primary, previous);
	const int f = rgb & 7;
	float4 r = float4(combine_function(f, a0, a1, a2).rgb, combine_function(alpha & 7, a0, a1, a2).a);
	r = saturate(r * cb.zzzw);
	if (f == 7)
		r.a = r.r;		// GL_DOT3_RGBA: the dot product is the alpha too
	return r;
}

// Both units as combiners, from the fragment's colour and the units'
// texels t0 and t1; then OpenGL's fog, which the vertices bring as a scale
// (kd, where op has 1) and a colour to add (ks, where it has 2)
float4 combined(float4 t0, float4 t1, float4 primary, float3 kd, float3 ks, int op, int env1)
{
	float4 c = primary;
	if (a.x > 0.5)
		c = combine_unit(cb0, t0, t1, e0, primary, c);
	if (env1 != 0)
		c = combine_unit(cb1, t1, t0, e1, primary, c);
	if (op & 1)
		c.rgb *= kd;
	if (op & 2)
		c.rgb += ks;
	return c;
}
#endif

//
// This file is also compiled with LEAN defined, for the draws that need
// none of: a picture over the pixels, sampling by hand, a 3D texture, the
// colour sum, coverage, a logic op (gpu_sdl.cpp's lean_draw() says which).
// Those parts are left out there, and what is left gives such a draw the
// same colour: each part does nothing when its uniform is 0 (and the sum,
// of zeros, only clamps what saturate() clamps below). Most draws are of
// that kind, and with every part in one shader each fragment paid for
// them: a filled pixel cost twice as much on Apple's GPUs and eight times
// on the Raspberry Pi's.
//
// And it is compiled with SAMPLERS_ONLY, alone and with COMBINERS, for the
// draws that need some of those parts but sample no unit by hand (see
// texel0): sampling by hand is the largest part of the shader.
FOut main(FIn i)
{
	float4 c = i.color;
	float3 kd = i.kd, ks = i.ks, sum = i.sum, less = i.less;
	if (i.rq > 0.5) {
		float k = 1.0 / i.rq;
		c *= k;
		kd *= k;
		ks *= k;
		sum *= k;
		less *= k;
	}
#ifdef COMBINERS
	// Every draw this shader is used for has its units as combiners
	const int cop = int(a.y), env1 = int(b.y);
	if (t.w > 0.5) {
		if (!pixel_picture(i.pos.xy, true, c, kd, ks))
			discard;
	}
	float4 tx0 = float4(1.0, 1.0, 1.0, 1.0), tx1 = float4(1.0, 1.0, 1.0, 1.0);
	if (a.x > 0.5)
		tx0 = texel0(i);
	if (env1 != 0)
		tx1 = texel1(i);
	c = combined(tx0, tx1, saturate(c), kd, ks, cop, env1);
#else
#ifndef LEAN
	if (t.w > 0.5) {
		if (!pixel_picture(i.pos.xy, a.x > 0.5, c, kd, ks))
			discard;
	}
#endif
	if (a.x > 0.5) {
		float4 t = texel0(i);
		int op = int(a.y);
		float3 rgb = t.rgb;
		float alpha = c.a;
		if (op & 4)
			rgb = t.a * t.rgb + (1.0 - t.a) * c.rgb;	// Decal
		else if (op & 32)
			alpha += t.a * (e0.a - alpha);				// OpenGL's GL_BLEND on an intensity texture
		else if (op & 16)
			alpha += t.a;								// GL_ADD on one
		else
			alpha *= t.a;
		if (op & 8)
			rgb = c.rgb + t.rgb * (e0.rgb - c.rgb);		// GL_BLEND
		if (op & 1)
			rgb *= kd;
		if (op & 2)
			rgb += ks;
		c = float4(rgb, alpha);
	}

	// Texture unit 1 combines with what unit 0 made, as its environment says
	const int env1 = int(b.y);
	if (env1 != 0) {
		const float4 t1 = texel1(i);
		c = saturate(c);		// Each unit's result is clamped before the next takes it
		if (env1 == 1)
			c = c * t1;
		else if (env1 == 2)
			c = t1;
		else if (env1 == 3)
			c = float4(c.rgb + t1.rgb, c.a * t1.a);
		else if (env1 == 4)
			c = float4(c.rgb * (1.0 - t1.a) + t1.rgb * t1.a, c.a);
		else if (env1 == 5)
			c = float4(c.rgb + t1.rgb * (e1.rgb - c.rgb), c.a * t1.a);
		else if (env1 == 6)
			c = float4(t1.rgb, c.a);
		else if (env1 == 7)
			c = float4(c.rgb, t1.a);
		else if (env1 == 8)
			c = c + t1;
		else
			c = c + t1 * (e1 - c);
	}
#endif

	// OpenGL's colour sum: the secondary colour, once texturing is done,
	// clamped to 1 as it would be before the fog, which kd and ks have in
	// them already. Without a sum both are 0, and this changes nothing
	// that saturate() below would not.
#ifndef LEAN
	c.rgb = min(c.rgb + sum, 1.0 - less);

	// Coverage is applied last of what makes the fragment, before the tests
	if (l.w > 0.5) {
		const float part = coverage(i.cov_d, i.cov_m);
		if (part <= 0.0)
			discard;			// A pixel the shape is not in has no fragment
		c.a = saturate(c.a) * part;
	}
#endif

	int f = int(a.z);
	float r = a.w;
	bool pass = true;
	if (f == 1) pass = c.a < r;
	else if (f == 2) pass = c.a == r;
	else if (f == 3) pass = c.a <= r;
	else if (f == 4) pass = c.a > r;
	else if (f == 5) pass = c.a != r;
	else if (f == 6) pass = c.a >= r;
	if (!pass)
		discard;

	FOut o;
	o.color = saturate(c) * b.z + b.w;
#ifndef LEAN
	if (l.z > 0.5)
		o.color = logic_op(c, i.pos.xy, int(l.z));
#endif
	o.depth = b.x > 0.5 ? 1.0 / (1.0 + max(i.inv_w, 0.0)) : i.z;
	return o;
}
