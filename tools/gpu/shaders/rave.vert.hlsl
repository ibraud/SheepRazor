// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Vertex shader of the RAVE engine's GPU backend (SheepRazor/src/gpu/gpu_sdl.cpp).
// tools/gpu/mkshaders.py compiles this for each kind of GPU.
//
// Positions arrive in pixels of the target. The position goes out
// multiplied by w so that the GPU interpolates colours and texture
// coordinates the way the guest's 1/w asks for.
//
// OpenGL's texture coordinate q also goes into that 1/w (see projective() in
// SheepRazor/src/opengl/gl_context.cpp), which would weigh the colours by q
// too. Where it does, rq is 1/q, 1 or more, and the colours go out
// multiplied by it; the fragment shader divides them by rq as interpolated,
// which leaves them weighed by 1/w alone. RAVE leaves rq 0.

cbuffer VU : register(b0, space1)
{
	float4 inv_size;		// 1/width, 1/height of the target
};

struct VIn
{
	float4 pos : TEXCOORD0;		// x, y, z, 1/w
	float4 color : TEXCOORD1;
	float2 uv : TEXCOORD2;		// Divided by w
	float3 kd : TEXCOORD3;
	float3 ks : TEXCOORD4;
	float rq : TEXCOORD5;		// 0, or 1/q
	float2 uv1 : TEXCOORD6;		// Texture unit 1: s/w, t/w (see gpu.h)
	float g1 : TEXCOORD7;		// Texture unit 1: q/w, which uv1 is divided by
	// From a second buffer (gpu_draw.h's VertexMore), which is all zeros for
	// the draws that give none; drawn by coverage, from the vertex's Cover
	float2 rr : TEXCOORD8;		// The third texture coordinate: unit 0's as uv, unit 1's as uv1
	float3 sum : TEXCOORD9;		// OpenGL's secondary colour
	float3 less : TEXCOORD10;	// How far under 1 the colour sum stops
	float4 cov_d : TEXCOORD11;	// Drawn by coverage: gpu_draw.h's Cover::d and m. Otherwise
	float4 cov_m : TEXCOORD12;	// whatever is at the vertex's start, and the fragment shader reads neither.
};

struct VOut
{
	float4 color : TEXCOORD0;
	float2 uv : TEXCOORD1;
	float3 kd : TEXCOORD2;
	float3 ks : TEXCOORD3;
	noperspective float inv_w : TEXCOORD4;
	noperspective float z : TEXCOORD5;
	float rq : TEXCOORD6;
	noperspective float2 uv1 : TEXCOORD7;
	noperspective float g1 : TEXCOORD8;
	float r0 : TEXCOORD9;
	noperspective float r1 : TEXCOORD10;
	float3 sum : TEXCOORD11;
	float3 less : TEXCOORD12;
	noperspective float4 cov_d : TEXCOORD13;
	nointerpolation float4 cov_m : TEXCOORD14;
	float4 position : SV_Position;
};

VOut main(VIn i)
{
	VOut o;
	float w = i.pos.w > 0.0 ? 1.0 / i.pos.w : 1.0;
	float2 ndc = float2(i.pos.x * inv_size.x * 2.0 - 1.0, 1.0 - i.pos.y * inv_size.y * 2.0);
	float z = clamp(i.pos.z, 0.0, 1.0);
	o.position = float4(ndc * w, z * w, w);
	float k = i.rq > 0.5 ? i.rq : 1.0;
	o.color = i.color * k;
	o.uv = i.uv * w;
	o.kd = i.kd * k;
	o.ks = i.ks * k;
	o.inv_w = i.pos.w;
	o.z = z;
	o.rq = i.rq;
	o.uv1 = i.uv1;
	o.g1 = i.g1;
	o.r0 = i.rr.x * w;
	o.r1 = i.rr.y;
	o.sum = i.sum * k;
	o.less = i.less * k;
	o.cov_d = i.cov_d;
	o.cov_m = i.cov_m;
	return o;
}
