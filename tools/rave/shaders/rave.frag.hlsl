// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Fragment shader of the RAVE engine's GPU backend (SheepRazor/src/rave/rave_gpu.cpp).
// tools/rave/mkshaders.py compiles this for each kind of GPU.

Texture2D tex : register(t0, space2);
SamplerState smp : register(s0, space2);
Texture2D tex1 : register(t1, space2);		// Texture unit 1, when b.y says so
SamplerState smp1 : register(s1, space2);

cbuffer FU : register(b0, space3)
{
	float4 a;		// Textured, texture operation, alpha test, alpha reference
	float4 b;		// x: depth from 1/w instead of z; y: unit 1's environment (0 none, 1 modulate, 2 replace, 3 add, 4 decal)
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
};

struct FOut
{
	float4 color : SV_Target0;
	float depth : SV_Depth;
};

FOut main(FIn i)
{
	float4 c = i.color;
	float3 kd = i.kd, ks = i.ks;
	if (i.rq > 0.5) {
		float k = 1.0 / i.rq;
		c *= k;
		kd *= k;
		ks *= k;
	}
	if (a.x > 0.5) {
		float4 t = tex.Sample(smp, i.uv);
		int op = int(a.y);
		float3 rgb = t.rgb;
		float alpha = c.a;
		if (op & 4)
			rgb = t.a * t.rgb + (1.0 - t.a) * c.rgb;	// Decal
		else
			alpha *= t.a;
		if (op & 1)
			rgb *= kd;
		if (op & 2)
			rgb += ks;
		c = float4(rgb, alpha);
	}

	// Texture unit 1 combines with what unit 0 made, as its environment says
	const int env1 = int(b.y);
	if (env1 != 0) {
		const float2 uv1 = abs(i.g1) > 1e-30 ? i.uv1 / i.g1 : float2(0.0, 0.0);
		const float4 t1 = tex1.Sample(smp1, uv1);
		if (env1 == 1)
			c = c * t1;
		else if (env1 == 2)
			c = t1;
		else if (env1 == 3)
			c = float4(c.rgb + t1.rgb, c.a * t1.a);
		else
			c = float4(c.rgb * (1.0 - t1.a) + t1.rgb * t1.a, c.a);
	}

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
	o.color = saturate(c);
	o.depth = b.x > 0.5 ? 1.0 / (1.0 + max(i.inv_w, 0.0)) : i.z;
	return o;
}
