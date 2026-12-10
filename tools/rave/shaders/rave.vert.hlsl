// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Vertex shader of the RAVE engine's GPU backend (SheepShaver/src/rave/rave_gpu.cpp).
// tools/rave/mkshaders.py compiles this for each kind of GPU.
//
// Positions arrive in pixels of the target. The position goes out
// multiplied by w so that the GPU interpolates colours and texture
// coordinates the way the guest's 1/w asks for.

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
};

struct VOut
{
	float4 color : TEXCOORD0;
	float2 uv : TEXCOORD1;
	float3 kd : TEXCOORD2;
	float3 ks : TEXCOORD3;
	noperspective float inv_w : TEXCOORD4;
	noperspective float z : TEXCOORD5;
	float4 position : SV_Position;
};

VOut main(VIn i)
{
	VOut o;
	float w = i.pos.w > 0.0 ? 1.0 / i.pos.w : 1.0;
	float2 ndc = float2(i.pos.x * inv_size.x * 2.0 - 1.0, 1.0 - i.pos.y * inv_size.y * 2.0);
	float z = clamp(i.pos.z, 0.0, 1.0);
	o.position = float4(ndc * w, z * w, w);
	o.color = i.color;
	o.uv = i.uv * w;
	o.kd = i.kd;
	o.ks = i.ks;
	o.inv_w = i.pos.w;
	o.z = z;
	return o;
}
