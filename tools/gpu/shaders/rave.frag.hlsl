// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Fragment shader of the RAVE engine's GPU backend (SheepRazor/src/gpu/gpu_sdl.cpp).
// tools/gpu/mkshaders.py compiles this for each kind of GPU.

Texture2D tex : register(t0, space2);
SamplerState smp : register(s0, space2);
Texture2D tex1 : register(t1, space2);		// Texture unit 1, when b.y says so
SamplerState smp1 : register(s1, space2);
// OpenGL's 3D textures: unit 0's when l.z says so, and unit 1's when l.w does.
// Each is sampled as its unit's 2D texture would be (the same sampler state).
Texture3D vol : register(t2, space2);
SamplerState vsmp : register(s2, space2);
Texture3D vol1 : register(t3, space2);
SamplerState vsmp1 : register(s3, space2);

cbuffer FU : register(b0, space3)
{
	float4 a;		// Textured, texture operation, alpha test, alpha reference
	float4 b;		// x: depth from 1/w instead of z; y: unit 1's environment (gpu_draw.h's ENV1_ values);
					// z, w: the colour goes out times z plus w (1, 0 as drawn; -1, 1 inverted; 0, 1 one)
	float4 e0;		// OpenGL's texture environment colour of unit 0
	float4 e1;		// The same of unit 1
	float4 l;		// x, y: added to the mipmap level of unit 0 and of unit 1;
					// z, w: unit 0's, unit 1's texture is the 3D one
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
};

struct FOut
{
	float4 color : SV_Target0;
	float depth : SV_Depth;
};

// --- The texel of each unit: its 2D texture's, or its 3D texture's ---

float4 texel0(FIn i)
{
	if (l.z > 0.5)
		return vol.SampleBias(vsmp, float3(i.uv, i.r0), l.x);
	return tex.SampleBias(smp, i.uv, l.x);
}

float4 texel1(FIn i)
{
	const bool q = abs(i.g1) > 1e-30;
	if (l.w > 0.5)
		return vol1.SampleBias(vsmp1, q ? float3(i.uv1, i.r1) / i.g1 : float3(0.0, 0.0, 0.0), l.y);
	return tex1.SampleBias(smp1, q ? i.uv1 / i.g1 : float2(0.0, 0.0), l.y);
}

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

	// OpenGL's colour sum: the secondary colour, once texturing is done,
	// clamped to 1 as it would be before the fog, which kd and ks have in
	// them already. Without a sum both are 0, and this changes nothing
	// that saturate() below would not.
	c.rgb = min(c.rgb + sum, 1.0 - less);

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
	o.depth = b.x > 0.5 ? 1.0 / (1.0 + max(i.inv_w, 0.0)) : i.z;
	return o;
}
