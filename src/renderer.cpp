#include "renderer.h"
#include "applog.h"

#include <d3d10.h>
#include <d3dcompiler.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixfmt.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#define SAFE_RELEASE(p) do { if(p) { (p)->Release(); (p) = nullptr; } } while(0)

namespace fp {

static const char *kVS = R"(
float4 main(uint id : SV_VertexID) : SV_Position
{
	float2 uv = float2((id << 1) & 2, id & 2);
	return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
)";

#define PQ_FUNCS R"(
static const float3x3 M709to2020 = { 0.6274, 0.3293, 0.0433,  0.0691, 0.9195, 0.0114,  0.0164, 0.0880, 0.8956 };
static const float3x3 M2020to709 = { 1.6605, -0.5876, -0.0728,  -0.1246, 1.1329, -0.0083,  -0.0182, -0.1006, 1.1187 };
float3 PQ(float3 L)   // linear (1.0 = 10000 nits) -> PQ
{
	const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
	float3 p = pow(max(L, 0), m1);
	return pow((c1 + c2 * p) / (1 + c3 * p), m2);
}
float3 PQinv(float3 E) // PQ -> linear (1.0 = 10000 nits)
{
	const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
	float3 p = pow(max(E, 0), 1 / m2);
	return pow(max(p - c1, 0) / (c2 - c3 * p), 1 / m1);
}
)"

static const char *kPS = R"(
cbuffer P : register(b0)
{
	float2 tex_size;     // decoder texture size (luma, may be padded)
	float2 frame_size;   // visible picture size
	float2 dst_origin;   // video rectangle in the window (pixels)
	float2 dst_size;
	float4 row_r;        // YUV -> RGB rows, w = offset
	float4 row_g;
	float4 row_b;
	float sharpen;
	float mode;          // 0 SDR->SDR, 1 PQ->PQ (passthrough), 2 SDR->PQ, 3 PQ->SDR (tone map)
	float white;         // SDR white in PQ mode, nits
	float pad;
};
Texture2DArray<float>  ty  : register(t0);
Texture2DArray<float2> tuv : register(t1);
SamplerState s : register(s0);
)" PQ_FUNCS R"(
float L(float2 p)
{
	p = clamp(p, 0.5, frame_size - 0.5);
	return ty.SampleLevel(s, float3(p / tex_size, 0), 0);
}

float4 main(float4 pos : SV_Position) : SV_Target
{
	float2 rel = (pos.xy - dst_origin) / dst_size;
	if(rel.x < 0 || rel.y < 0 || rel.x > 1 || rel.y > 1)
		return float4(0, 0, 0, 1);
	float2 p = rel * frame_size;          // luma position; at 1:1 this is exactly a texel centre
	float y = L(p);
	if(sharpen > 0)
	{
		// contrast-adaptive sharpening (after AMD FidelityFX CAS), luma only
		float a = L(p + float2(0, -1)), b = L(p + float2(-1, 0)), c = L(p + float2(1, 0)), d = L(p + float2(0, 1));
		float mn = min(y, min(min(a, b), min(c, d)));
		float mx = max(y, max(max(a, b), max(c, d)));
		float amp = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1e-4)));
		float w = -amp / lerp(8.0, 5.0, sharpen);
		y = saturate((y + w * (a + b + c + d)) / (1.0 + 4.0 * w));
	}
	// 4:2:0 chroma is left-sited horizontally, centred vertically
	float2 half_frame = frame_size * 0.5;
	float2 cpos = clamp(float2(p.x * 0.5 + 0.25, p.y * 0.5), 0.5, half_frame - 0.5);
	float2 uv = tuv.SampleLevel(s, float3(cpos / (tex_size * 0.5), 0), 0);
	float3 yuv = float3(y, uv);
	float3 rgb = saturate(float3(dot(row_r.xyz, yuv) + row_r.w, dot(row_g.xyz, yuv) + row_g.w, dot(row_b.xyz, yuv) + row_b.w));
	if(mode == 2)
	{
		float3 lin = pow(rgb, 2.4);                       // BT.1886 display gamma
		return float4(PQ(mul(M709to2020, lin) * (white / 10000.0)), 1);
	}
	if(mode == 3)
	{
		float3 nits = mul(M2020to709, PQinv(rgb) * 10000.0);
		float3 c = max(nits / 203.0, 0);                  // 1.0 = SDR white
		c = c * (1 + c / 16.0) / (1 + c);                 // extended Reinhard, white point 4x
		return float4(pow(saturate(c), 1 / 2.2), 1);
	}
	return float4(rgb, 1);
}
)";

// UI layer (premultiplied sRGB, 8-bit) -> PQ BT.2020 at Windows' SDR white level
static const char *kPSUi = R"(
cbuffer U : register(b0) { float white; float3 pad; };
Texture2D<float4> ui : register(t0);
SamplerState s : register(s0);
)" PQ_FUNCS R"(
float4 main(float4 pos : SV_Position) : SV_Target
{
	float4 c = ui.Load(int3(pos.xy, 0));
	if(c.a <= 0.0)
		return float4(0, 0, 0, 0);
	float3 srgb = saturate(c.rgb / c.a);
	float3 lin = srgb <= 0.04045 ? srgb / 12.92 : pow((srgb + 0.055) / 1.055, 2.4);
	float3 pq = PQ(mul(M709to2020, lin) * (white / 10000.0));
	return float4(pq * c.a, c.a);
}
)";


// ---------------------------------------------------------------- smooth motion (frame generation)
// Each decoded frame is converted once into an RGB texture at its own size (in the output's encoding).
// Motion between the last two frames is found by block matching on a small luma copy, searched
// symmetrically around the halfway point (prev(p - d) vs cur(p + d)), so the in-between frame has
// no holes. Coarse search at 1/4 size, refined at 1/2 size, then every output pixel picks the best of
// its four nearest block vectors (clean object edges) and averages the two motion-compensated samples.

// rgb (full size) -> luma at half size
static const char *kCSDown = R"(
Texture2D<float4> src : register(t0);
RWTexture2D<float> dst : register(u0);
cbuffer C : register(b0) { int2 size; int2 pad; };
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	if(any(int2(id.xy) >= size))
		return;
	int2 p = int2(id.xy) * 2;
	float3 w = float3(0.299, 0.587, 0.114);
	float l = dot(src[p].rgb, w) + dot(src[p + int2(1, 0)].rgb, w) + dot(src[p + int2(0, 1)].rgb, w) + dot(src[p + int2(1, 1)].rgb, w);
	dst[id.xy] = l * 0.25;
}
)";

// luma half -> quarter
static const char *kCSDown2 = R"(
Texture2D<float> src : register(t0);
RWTexture2D<float> dst : register(u0);
cbuffer C : register(b0) { int2 size; int2 pad; };
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	if(any(int2(id.xy) >= size))
		return;
	int2 p = int2(id.xy) * 2;
	dst[id.xy] = (src[p] + src[p + int2(1, 0)] + src[p + int2(0, 1)] + src[p + int2(1, 1)]) * 0.25;
}
)";

// Block search. One 8x8 thread group per 8x8 block; each thread tries a share of the candidates.
// COARSE: full search +-R around 0.  FINE: +-2 around the 5 coarse vectors nearby (scaled x2).
#define SEARCH_COMMON R"(
Texture2D<float> lp : register(t0);
Texture2D<float> lc : register(t1);
Texture2D<float2> coarse : register(t2);
RWTexture2D<float2> mv : register(u0);
cbuffer C : register(b0) { int2 size; int2 grid; int2 cgrid; int2 pad; };
groupshared float best_cost[64];
groupshared float2 best_d[64];
float Cost(int2 b0, int2 d)
{
	float s = 0;
	[unroll] for(int y = 0; y < 8; y++)
		[unroll] for(int x = 0; x < 8; x++)
		{
			int2 p = b0 + int2(x, y);
			int2 a = clamp(p - d, 0, size - 1), c = clamp(p + d, 0, size - 1);
			s += abs(lp[a] - lc[c]);
		}
	return s / 64 + 0.0004 * length(float2(d));   // slight preference for small motion (flat areas stay still)
}
void Reduce(uint t)
{
	GroupMemoryBarrierWithGroupSync();
	[unroll] for(uint k = 32; k > 0; k >>= 1)
	{
		if(t < k && best_cost[t + k] < best_cost[t])
		{
			best_cost[t] = best_cost[t + k];
			best_d[t] = best_d[t + k];
		}
		GroupMemoryBarrierWithGroupSync();
	}
}
SamplerState sl : register(s0);
float CostF(int2 b0, float2 d)
{
	float s = 0;
	float2 inv = 1.0 / float2(size);
	[unroll] for(int y = 0; y < 8; y++)
		[unroll] for(int x = 0; x < 8; x++)
		{
			float2 p = float2(b0 + int2(x, y)) + 0.5;
			s += abs(lp.SampleLevel(sl, (p - d) * inv, 0) - lc.SampleLevel(sl, (p + d) * inv, 0));
		}
	return s / 64 + 0.0004 * length(d);
}
)"

static const char *kCSCoarse = SEARCH_COMMON R"(
[numthreads(64, 1, 1)]
void main(uint3 gid : SV_GroupID, uint t : SV_GroupIndex)
{
	int2 b0 = int2(gid.xy) * 8;
	const int R = 10, W = 2 * R + 1;
	float bc = 1e9;
	int2 bd = 0;
	for(int i = (int)t; i < W * W; i += 64)
	{
		int2 d = int2(i % W, i / W) - R;
		float c = Cost(b0, d);
		if(c < bc) { bc = c; bd = d; }
	}
	best_cost[t] = bc;
	best_d[t] = float2(bd);
	Reduce(t);
	if(t == 0)
		mv[gid.xy] = best_d[0];
}
)";

static const char *kCSFine = SEARCH_COMMON R"(
[numthreads(64, 1, 1)]
void main(uint3 gid : SV_GroupID, uint t : SV_GroupIndex)
{
	int2 b0 = int2(gid.xy) * 8;
	int2 cb = clamp(int2(gid.xy) / 2, 0, cgrid - 1);
	int2 pred[6] = { int2(coarse[cb] * 2), int2(coarse[clamp(cb + int2(1, 0), 0, cgrid - 1)] * 2),
		int2(coarse[clamp(cb - int2(1, 0), 0, cgrid - 1)] * 2), int2(coarse[clamp(cb + int2(0, 1), 0, cgrid - 1)] * 2),
		int2(coarse[clamp(cb - int2(0, 1), 0, cgrid - 1)] * 2), int2(0, 0) };
	float bc = 1e9;
	int2 bd = 0;
	for(int i = (int)t; i < 6 * 25; i += 64)
	{
		int2 d = pred[i / 25] + int2(i % 5, (i % 25) / 5) - 2;
		float c = Cost(b0, d);
		if(c < bc) { bc = c; bd = d; }
	}
	best_cost[t] = bc;
	best_d[t] = float2(bd);
	Reduce(t);
	// sub-pixel: quarter-pixel steps around the best whole-pixel vector (bilinear samples)
	float2 base = best_d[0];
	float sc = best_cost[0];
	GroupMemoryBarrierWithGroupSync();
	if(t < 49)
	{
		float2 d = base + (float2(t % 7, t / 7) - 3) * 0.25;
		best_cost[t] = t == 24 ? sc : CostF(b0, d);
		best_d[t] = d;
	}
	else
	{
		best_cost[t] = 1e9;
		best_d[t] = base;
	}
	Reduce(t);
	if(t == 0)
		mv[gid.xy] = best_d[0];
}
)";

// Vector median over 3x3 blocks: a lone wrong vector (common in flat areas) is replaced by its neighbours'
static const char *kCSMedian = R"(
Texture2D<float2> src : register(t0);
RWTexture2D<float2> dst : register(u0);
cbuffer C : register(b0) { int2 grid; int2 pad; };
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	int2 g = int2(id.xy);
	if(any(g >= grid))
		return;
	float2 v[9];
	[unroll] for(int i = 0; i < 9; i++)
		v[i] = src[clamp(g + int2(i % 3 - 1, i / 3 - 1), 0, grid - 1)];
	float best = 1e9;
	float2 r = v[4];
	[unroll] for(int a = 0; a < 9; a++)
	{
		float s = 0;
		[unroll] for(int b = 0; b < 9; b++)
			s += length(v[a] - v[b]);
		if(s < best) { best = s; r = v[a]; }
	}
	dst[g] = r;
}
)";

// Final picture: letterboxed like the normal video pass. mid = 0 shows the current frame as is.
static const char *kPSSmooth = R"(
cbuffer P : register(b0)
{
	float2 frame_size;
	float2 dst_origin;
	float2 dst_size;
	float2 half_size;
	int2 grid;
	float mid;
	float pad;
};
Texture2D<float4> rp : register(t0);
Texture2D<float4> rc : register(t1);
Texture2D<float> lp : register(t2);
Texture2D<float> lc : register(t3);
Texture2D<float2> mv : register(t4);
SamplerState s : register(s0);
static const float kStatic = 0.09;
// brightness difference: colour is stored at half resolution, so thin lines' colour edges wobble
float Diff(float3 x, float3 y)
{
	return abs(dot(x - y, float3(0.299, 0.587, 0.114)));
}
bool Same(int2 i)
{
	i = clamp(i, 0, int2(frame_size) - 1);
	float3 x = rp.Load(int3(i, 0)).rgb, y = rc.Load(int3(i, 0)).rgb, e = abs(x - y);
	// brightness strictly, colour loosely (half-resolution colour blurs thin lines a little)
	return Diff(x, y) < kStatic && max(e.r, max(e.g, e.b)) < 0.2;
}
// unchanged here and along a short line through it (a lone match inside moving texture is chance)
bool Static(float2 q)
{
	int2 i = int2(q);
	return Same(i) && ((Same(i + int2(1, 0)) && Same(i - int2(1, 0))) || (Same(i + int2(0, 1)) && Same(i - int2(0, 1))));
}
// how well the two frames agree along motion d (full-size pixels), judged on a small cross of
// full-resolution samples, so thin static things like a crosshair are seen
float Err(float2 p, float2 d)
{
	const float3 w = float3(0.299, 0.587, 0.114);
	float e = 0;
	[unroll] for(int i = 0; i < 5; i++)
	{
		float2 o = i == 0 ? float2(0, 0) : (i == 1 ? float2(2, 0) : (i == 2 ? float2(-2, 0) : (i == 3 ? float2(0, 2) : float2(0, -2))));
		e += abs(dot(rp.SampleLevel(s, (p + o - d) / frame_size, 0).rgb, w) - dot(rc.SampleLevel(s, (p + o + d) / frame_size, 0).rgb, w));
	}
	return e;
}
float4 main(float4 pos : SV_Position) : SV_Target
{
	float2 rel = (pos.xy - dst_origin) / dst_size;
	if(rel.x < 0 || rel.y < 0 || rel.x > 1 || rel.y > 1)
		return float4(0, 0, 0, 1);
	float2 p = rel * frame_size;
	if(mid == 0)
		return float4(rc.SampleLevel(s, p / frame_size, 0).rgb, 1);
	float2 h = p * 0.5;
	float2 bc = h / 8 - 0.5;
	int2 i0 = (int2)floor(bc);
	float2 f = bc - i0;
	float2 v00 = mv[clamp(i0, 0, grid - 1)], v10 = mv[clamp(i0 + int2(1, 0), 0, grid - 1)];
	float2 v01 = mv[clamp(i0 + int2(0, 1), 0, grid - 1)], v11 = mv[clamp(i0 + int2(1, 1), 0, grid - 1)];
	float2 vb = lerp(lerp(v00, v10, f.x), lerp(v01, v11, f.x), f.y);
	// candidates (full-size pixels): the smooth field, the four nearest block vectors, and "not moving"
	// (HUD, crosshair, score: drawn on top of a moving picture, they must stay where they are)
	float2 c[6] = { vb * 2, v00 * 2, v10 * 2, v01 * 2, v11 * 2, float2(0, 0) };
	float be = 1e9;
	float2 d = 0;
	[unroll] for(int k = 0; k < 6; k++)
	{
		float e = Err(p, c[k]) + (k == 0 ? 0 : 0.01);   // the smooth field wins ties
		if(e < be) { be = e; d = c[k]; }
	}
	// fixed on-screen things (crosshair, HUD): the same in both frames at the same spot
	float3 p0 = rp.Load(int3(p, 0)).rgb, c0 = rc.Load(int3(p, 0)).rgb;
	float3 a = rp.SampleLevel(s, (p - d) / frame_size, 0).rgb;
	float3 b = rc.SampleLevel(s, (p + d) / frame_size, 0).rgb;
	float moved_err = Diff(a, b);
	if(Static(p) && Diff((p0 + c0) * 0.5, (a + b) * 0.5) > kStatic)
		return float4((p0 + c0) * 0.5, 1);   // stays put: it doesn't follow the picture behind it
	if(any(d != 0) && moved_err > kStatic)
	{
		// a moving pixel must not borrow colour from a fixed spot (that's what copies a crosshair around)
		bool sa = Static(p - d), sb = Static(p + d);
		if(sa && !sb)
			return float4(b, 1);
		if(sb && !sa)
			return float4(a, 1);
	}
	return float4((a + b) * 0.5, 1);
}
)";

struct alignas(16) SmoothCB
{
	float frame_size[2], dst_origin[2], dst_size[2], half_size[2];
	int grid[2];
	float mid, pad;
};

struct alignas(16) CsCB
{
	int a[2], b[2], c[2], d[2];
};

struct alignas(16) VideoCB
{
	float tex_size[2], frame_size[2], dst_origin[2], dst_size[2];
	float row_r[4], row_g[4], row_b[4];
	float sharpen, mode, white, pad;
};

struct alignas(16) UiCB
{
	float white, pad[3];
};

bool Renderer::Init(HWND h)
{
	hwnd = h;
	UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
	D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2,
		D3D11_SDK_VERSION, &device, nullptr, &context);
	if(FAILED(hr))
	{
		Log("D3D11CreateDevice failed: 0x%08lx", hr);
		return false;
	}
	// the decoder thread uses the same device
	ID3D10Multithread *mt = nullptr;
	if(SUCCEEDED(device->QueryInterface(__uuidof(ID3D10Multithread), (void **)&mt)))
	{
		mt->SetMultithreadProtected(TRUE);
		mt->Release();
	}
	IDXGIDevice1 *dxgi_device = nullptr;
	IDXGIAdapter *adapter = nullptr;
	IDXGIFactory2 *factory = nullptr;
	device->QueryInterface(__uuidof(IDXGIDevice1), (void **)&dxgi_device);
	dxgi_device->SetMaximumFrameLatency(1);
	dxgi_device->GetAdapter(&adapter);
	adapter->GetParent(__uuidof(IDXGIFactory2), (void **)&factory);
	DXGI_ADAPTER_DESC ad;
	adapter->GetDesc(&ad);
	Log("GPU: %s", Utf8(ad.Description).c_str());

	IDXGIFactory5 *f5 = nullptr;
	if(SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory5), (void **)&f5)))
	{
		BOOL allow = FALSE;
		if(SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
			tearing_supported = allow;
		f5->Release();
	}

	DXGI_SWAP_CHAIN_DESC1 sd = {};
	sd.Format = DXGI_FORMAT_R10G10B10A2_UNORM;   // 10-bit output: no extra banding from the YUV -> RGB step
	sd.SampleDesc.Count = 1;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.BufferCount = 2;
	sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	sd.Scaling = DXGI_SCALING_NONE;
	sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
	sd.Flags = tearing_supported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
	hr = factory->CreateSwapChainForHwnd(device, hwnd, &sd, nullptr, nullptr, &swapchain);
	if(FAILED(hr))
	{
		Log("10-bit swapchain failed (0x%08lx), using 8-bit", hr);
		sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		hr = factory->CreateSwapChainForHwnd(device, hwnd, &sd, nullptr, nullptr, &swapchain);
	}
	if(SUCCEEDED(hr))
		factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
	factory->Release();
	adapter->Release();
	dxgi_device->Release();
	if(FAILED(hr))
	{
		Log("CreateSwapChainForHwnd failed: 0x%08lx", hr);
		return false;
	}
	ten_bit = sd.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
	Log("Swapchain: flip-discard, %s, tearing %s", sd.Format == DXGI_FORMAT_R10G10B10A2_UNORM ? "10-bit" : "8-bit",
		tearing_supported ? "supported" : "not supported");
	return CreateTarget() && CreatePipeline();
}

bool Renderer::CreateTarget()
{
	ID3D11Texture2D *back = nullptr;
	if(FAILED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&back)))
		return false;
	D3D11_TEXTURE2D_DESC td;
	back->GetDesc(&td);
	width = (int)td.Width;
	height = (int)td.Height;
	HRESULT hr = device->CreateRenderTargetView(back, nullptr, &rtv);
	back->Release();
	return SUCCEEDED(hr);
}

static ID3DBlob *Compile(const char *src, const char *target)
{
	ID3DBlob *blob = nullptr, *err = nullptr;
	HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "main", target,
		D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
	if(FAILED(hr))
	{
		Log("Shader compile failed: %s", err ? (const char *)err->GetBufferPointer() : "?");
		SAFE_RELEASE(err);
		return nullptr;
	}
	SAFE_RELEASE(err);
	return blob;
}

bool Renderer::CreatePipeline()
{
	ID3DBlob *vsb = Compile(kVS, "vs_5_0");
	ID3DBlob *psb = Compile(kPS, "ps_5_0");
	ID3DBlob *pub = Compile(kPSUi, "ps_5_0");
	if(!vsb || !psb || !pub)
		return false;
	device->CreatePixelShader(pub->GetBufferPointer(), pub->GetBufferSize(), nullptr, &ps_ui);
	pub->Release();
	device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
	device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
	vsb->Release();
	psb->Release();

	D3D11_BUFFER_DESC bd = {};
	bd.ByteWidth = sizeof(VideoCB);
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	device->CreateBuffer(&bd, nullptr, &cb);
	bd.ByteWidth = sizeof(UiCB);
	device->CreateBuffer(&bd, nullptr, &cb_ui);

	D3D11_SAMPLER_DESC smp = {};
	smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	smp.MaxLOD = D3D11_FLOAT32_MAX;
	device->CreateSamplerState(&smp, &sampler);

	D3D11_RASTERIZER_DESC rd = {};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	device->CreateRasterizerState(&rd, &raster);

	D3D11_BLEND_DESC bld = {};
	bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	device->CreateBlendState(&bld, &blend);
	D3D11_BLEND_DESC pm = {};
	auto &rt = pm.RenderTarget[0];
	rt.BlendEnable = TRUE;
	rt.SrcBlend = D3D11_BLEND_ONE;
	rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	rt.BlendOp = D3D11_BLEND_OP_ADD;
	rt.SrcBlendAlpha = D3D11_BLEND_ONE;
	rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
	rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	device->CreateBlendState(&pm, &blend_premul);
	return vs && ps && ps_ui && cb && cb_ui && sampler && blend_premul;
}

void Renderer::Resize()
{
	if(!swapchain)
		return;
	std::lock_guard<std::recursive_mutex> g(lock);
	context->OMSetRenderTargets(0, nullptr, nullptr);
	SAFE_RELEASE(rtv);
	context->Flush();
	HRESULT hr = swapchain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN,
		tearing_supported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
	if(FAILED(hr))
		Log("ResizeBuffers failed: 0x%08lx", hr);
	CreateTarget();
	ReleaseUiLayer();
}

void Renderer::Shutdown()
{
	ReleaseUiLayer();
	SmoothRelease();
	SAFE_RELEASE(sm_down); SAFE_RELEASE(sm_down2); SAFE_RELEASE(sm_coarse); SAFE_RELEASE(sm_fine);
	SAFE_RELEASE(sm_ps); SAFE_RELEASE(sm_cb); SAFE_RELEASE(sm_cscb); SAFE_RELEASE(sm_median);
	SAFE_RELEASE(blend_premul);
	SAFE_RELEASE(cb_ui);
	SAFE_RELEASE(ps_ui);
	SAFE_RELEASE(blend);
	SAFE_RELEASE(raster);
	SAFE_RELEASE(sampler);
	SAFE_RELEASE(cb);
	SAFE_RELEASE(ps);
	SAFE_RELEASE(vs);
	SAFE_RELEASE(rtv);
	SAFE_RELEASE(swapchain);
	SAFE_RELEASE(context);
	SAFE_RELEASE(device);
}

void Renderer::BeginFrame(float r, float g, float b)
{
	std::lock_guard<std::recursive_mutex> gl(lock);
	float c[4] = { r, g, b, 1 };
	context->OMSetRenderTargets(1, &rtv, nullptr);
	context->ClearRenderTargetView(rtv, c);
	D3D11_VIEWPORT vp = { 0, 0, (float)width, (float)height, 0, 1 };
	context->RSSetViewports(1, &vp);
}

// YUV -> RGB rows for the frame's matrix and range (normalised texture values in, 0..1 RGB out)
static void ColorRows(const AVFrame *f, bool ten_bit, float r[4], float g[4], float b[4])
{
	double kr = 0.2126, kb = 0.0722; // BT.709 (PS5 SDR default)
	switch(f->colorspace)
	{
		case AVCOL_SPC_BT470BG:
		case AVCOL_SPC_SMPTE170M: kr = 0.299; kb = 0.114; break;
		case AVCOL_SPC_BT2020_NCL:
		case AVCOL_SPC_BT2020_CL: kr = 0.2627; kb = 0.0593; break;
		default: break;
	}
	double kg = 1.0 - kr - kb;
	// texture value n (0..1) -> code value
	double maxcode = ten_bit ? 65535.0 / 64.0 : 255.0;
	double bits_scale = ten_bit ? 4.0 : 1.0;
	double sy, oy, sc, oc;
	if(f->color_range == AVCOL_RANGE_JPEG)
	{
		double full = ten_bit ? 1023.0 : 255.0;
		sy = maxcode / full; oy = 0;
		sc = maxcode / full; oc = -(128.0 * bits_scale) / full;
	}
	else
	{
		sy = maxcode / (219.0 * bits_scale); oy = -(16.0 * bits_scale) / (219.0 * bits_scale);
		sc = maxcode / (224.0 * bits_scale); oc = -(128.0 * bits_scale) / (224.0 * bits_scale);
	}
	double cr_r = 2.0 * (1.0 - kr);
	double cb_g = -2.0 * kb * (1.0 - kb) / kg, cr_g = -2.0 * kr * (1.0 - kr) / kg;
	double cb_b = 2.0 * (1.0 - kb);
	r[0] = (float)sy; r[1] = 0;                  r[2] = (float)(cr_r * sc);
	r[3] = (float)(oy + cr_r * oc);
	g[0] = (float)sy; g[1] = (float)(cb_g * sc); g[2] = (float)(cr_g * sc);
	g[3] = (float)(oy + (cb_g + cr_g) * oc);
	b[0] = (float)sy; b[1] = (float)(cb_b * sc); b[2] = 0;
	b[3] = (float)(oy + cb_b * oc);
}

bool Renderer::DrawVideo(AVFrame *frame, float sharpen)
{
	return DrawVideoTo(frame, sharpen, rtv, width, height, false);
}

bool Renderer::DrawVideoTo(AVFrame *frame, float sharpen, ID3D11RenderTargetView *target, int tw, int th, bool sdr_capture)
{
	if(!frame || frame->format != AV_PIX_FMT_D3D11)
		return false;
	auto *tex = (ID3D11Texture2D *)frame->data[0];
	UINT index = (UINT)(intptr_t)frame->data[1];
	D3D11_TEXTURE2D_DESC td;
	tex->GetDesc(&td);
	bool ten = td.Format == DXGI_FORMAT_P010;
	if(td.Format != DXGI_FORMAT_NV12 && !ten)
		return false;

	std::lock_guard<std::recursive_mutex> gl(lock);
	ID3D11ShaderResourceView *srv[2] = {};
	D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
	sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	sd.Texture2DArray.MipLevels = 1;
	sd.Texture2DArray.FirstArraySlice = index;
	sd.Texture2DArray.ArraySize = 1;
	sd.Format = ten ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
	if(FAILED(device->CreateShaderResourceView(tex, &sd, &srv[0])))
		return false;
	sd.Format = ten ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
	if(FAILED(device->CreateShaderResourceView(tex, &sd, &srv[1])))
	{
		srv[0]->Release();
		return false;
	}

	// aspect-correct fit; exact 1:1 when the window matches the stream (1080p on a 1080p screen)
	double fw = frame->width, fh = frame->height;
	double scale = std::min(tw / fw, th / fh);
	double dw = std::round(fw * scale), dh = std::round(fh * scale);
	double ox = std::floor((tw - dw) / 2), oy = std::floor((th - dh) / 2);

	VideoCB c = {};
	c.tex_size[0] = (float)td.Width; c.tex_size[1] = (float)td.Height;
	c.frame_size[0] = (float)fw; c.frame_size[1] = (float)fh;
	c.dst_origin[0] = (float)ox; c.dst_origin[1] = (float)oy;
	c.dst_size[0] = (float)dw; c.dst_size[1] = (float)dh;
	ColorRows(frame, ten, c.row_r, c.row_g, c.row_b);
	c.sharpen = sharpen;
	// PQ if tagged so; a 10-bit BT.2020 frame with no transfer tag is HDR10 too (PS5 HDR streams)
	bool pq = frame->color_trc == AVCOL_TRC_SMPTE2084
		|| (ten && frame->color_trc == AVCOL_TRC_UNSPECIFIED
			&& (frame->color_primaries == AVCOL_PRI_BT2020 || frame->colorspace == AVCOL_SPC_BT2020_NCL));
	if(!sdr_capture)
		last_frame_pq = pq;
	int tag = (int)frame->color_trc * 10000 + (int)frame->color_primaries * 100 + (int)frame->colorspace + (ten ? 1000000 : 0);
	if(tag != last_tags && !sdr_capture)
	{
		last_tags = tag;
		Log("Video: %s, transfer %s, primaries %s, matrix %s, %s range -> %s", ten ? "10-bit" : "8-bit",
			av_color_transfer_name(frame->color_trc), av_color_primaries_name(frame->color_primaries),
			av_color_space_name(frame->colorspace), frame->color_range == AVCOL_RANGE_JPEG ? "full" : "limited",
			pq ? (hdr_out ? "HDR10 passthrough" : "tone-mapped to SDR") : (hdr_out ? "SDR inside HDR output" : "SDR"));
	}
	c.mode = pq ? (hdr_out && !sdr_capture ? 1.0f : 3.0f) : (hdr_out && !sdr_capture ? 2.0f : 0.0f);
	c.white = sdr_white;
	D3D11_MAPPED_SUBRESOURCE m;
	if(SUCCEEDED(context->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
	{
		memcpy(m.pData, &c, sizeof(c));
		context->Unmap(cb, 0);
	}

	context->OMSetRenderTargets(1, &target, nullptr);
	D3D11_VIEWPORT vp = { 0, 0, (float)tw, (float)th, 0, 1 };
	context->RSSetViewports(1, &vp);
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(vs, nullptr, 0);
	context->PSSetShader(ps, nullptr, 0);
	context->PSSetConstantBuffers(0, 1, &cb);
	context->PSSetShaderResources(0, 2, srv);
	context->PSSetSamplers(0, 1, &sampler);
	context->RSSetState(raster);
	context->OMSetBlendState(blend, nullptr, 0xffffffff);
	context->Draw(3, 0);
	ID3D11ShaderResourceView *none[2] = {};
	context->PSSetShaderResources(0, 2, none);
	srv[0]->Release();
	srv[1]->Release();
	return true;
}

// Screenshot: the frame at its own resolution, no UI, as 8-bit BGRA (HDR frames tone-mapped like on an SDR screen)
bool Renderer::CaptureFrame(AVFrame *frame, std::vector<uint8_t> *bgra, int *w, int *h)
{
	if(!frame)
		return false;
	std::lock_guard<std::recursive_mutex> gl(lock);
	int fw = frame->width, fh = frame->height;
	D3D11_TEXTURE2D_DESC td = {};
	td.Width = fw;
	td.Height = fh;
	td.MipLevels = td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET;
	ID3D11Texture2D *tex = nullptr, *staging = nullptr;
	ID3D11RenderTargetView *trt = nullptr;
	bool ok = SUCCEEDED(device->CreateTexture2D(&td, nullptr, &tex)) && SUCCEEDED(device->CreateRenderTargetView(tex, nullptr, &trt));
	if(ok)
	{
		float black[4] = { 0, 0, 0, 1 };
		context->ClearRenderTargetView(trt, black);
		ok = DrawVideoTo(frame, 0.0f, trt, fw, fh, true);
	}
	if(ok)
	{
		td.Usage = D3D11_USAGE_STAGING;
		td.BindFlags = 0;
		td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ok = SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging));
	}
	if(ok)
	{
		context->CopyResource(staging, tex);
		D3D11_MAPPED_SUBRESOURCE m;
		ok = SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &m));
		if(ok)
		{
			bgra->resize((size_t)fw * fh * 4);
			for(int y = 0; y < fh; y++)
				memcpy(bgra->data() + (size_t)y * fw * 4, (uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)fw * 4);
			context->Unmap(staging, 0);
			*w = fw;
			*h = fh;
		}
	}
	// the next DrawVideo/UI pass rebinds the backbuffer itself
	context->OMSetRenderTargets(1, &rtv, nullptr);
	if(staging) staging->Release();
	if(trt) trt->Release();
	if(tex) tex->Release();
	return ok;
}

// ---------------------------------------------------------------- HDR

DisplayInfo Renderer::QueryDisplay()
{
	DisplayInfo info;
	HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
	// a new factory: an old one caches output state from before Windows HDR was toggled
	IDXGIFactory1 *factory = nullptr;
	if(FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)))
		return info;
	IDXGIAdapter1 *adapter = nullptr;
	for(UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; a++)
	{
		IDXGIOutput *out = nullptr;
		for(UINT o = 0; adapter->EnumOutputs(o, &out) != DXGI_ERROR_NOT_FOUND; o++)
		{
			IDXGIOutput6 *o6 = nullptr;
			DXGI_OUTPUT_DESC1 d;
			if(SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput6), (void **)&o6)) && SUCCEEDED(o6->GetDesc1(&d))
				&& d.Monitor == mon)
			{
				info.hdr = d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
				info.max_nits = d.MaxLuminance;
				info.name = Utf8(d.DeviceName);
			}
			if(o6)
				o6->Release();
			out->Release();
		}
		adapter->Release();
	}
	factory->Release();

	// Windows' "SDR content brightness" for this monitor (SDRWhiteLevel: 1000 = 80 nits)
	MONITORINFOEXW mi = {};
	mi.cbSize = sizeof(mi);
	GetMonitorInfoW(mon, &mi);
	UINT32 np = 0, nm = 0;
	if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS)
	{
		std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
		std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
		if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS)
		{
			for(UINT32 i = 0; i < np; i++)
			{
				DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {};
				src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				src.header.size = sizeof(src);
				src.header.adapterId = paths[i].sourceInfo.adapterId;
				src.header.id = paths[i].sourceInfo.id;
				if(DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || wcscmp(src.viewGdiDeviceName, mi.szDevice) != 0)
					continue;
				DISPLAYCONFIG_SDR_WHITE_LEVEL wl = {};
				wl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
				wl.header.size = sizeof(wl);
				wl.header.adapterId = paths[i].targetInfo.adapterId;
				wl.header.id = paths[i].targetInfo.id;
				if(DisplayConfigGetDeviceInfo(&wl.header) == ERROR_SUCCESS && wl.SDRWhiteLevel > 0)
					info.sdr_white_nits = wl.SDRWhiteLevel / 1000.0f * 80.0f;
			}
		}
	}
	return info;
}

bool Renderer::SetHdrOutput(bool on)
{
	if(on == hdr_out)
		return true;
	IDXGISwapChain3 *sc3 = nullptr;
	if(FAILED(swapchain->QueryInterface(__uuidof(IDXGISwapChain3), (void **)&sc3)))
		return false;
	DXGI_COLOR_SPACE_TYPE cs = on ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
	UINT support = 0;
	bool ok = ten_bit && SUCCEEDED(sc3->CheckColorSpaceSupport(cs, &support))
		&& (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) && SUCCEEDED(sc3->SetColorSpace1(cs));
	sc3->Release();
	if(ok)
	{
		hdr_out = on;
		if(on)
			sdr_white = QueryDisplay().sdr_white_nits;
		Log("Output colour space: %s%s", on ? "HDR10 (PQ, BT.2020)" : "SDR (sRGB)",
			on ? (", UI/SDR white " + std::to_string((int)sdr_white) + " nits").c_str() : "");
	}
	else
		Log("Output colour space %s not supported here", on ? "HDR10" : "SDR");
	if(!on)
		ReleaseUiLayer();
	return ok;
}

bool Renderer::EnsureUiLayer()
{
	if(ui_tex && ui_w == width && ui_h == height)
		return true;
	ReleaseUiLayer();
	D3D11_TEXTURE2D_DESC td = {};
	td.Width = (UINT)width;
	td.Height = (UINT)height;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	if(FAILED(device->CreateTexture2D(&td, nullptr, &ui_tex)))
		return false;
	device->CreateRenderTargetView(ui_tex, nullptr, &ui_rtv);
	device->CreateShaderResourceView(ui_tex, nullptr, &ui_srv);
	ui_w = width;
	ui_h = height;
	return ui_rtv && ui_srv;
}

void Renderer::ReleaseUiLayer()
{
	SAFE_RELEASE(ui_srv);
	SAFE_RELEASE(ui_rtv);
	SAFE_RELEASE(ui_tex);
	ui_w = ui_h = 0;
}

ID3D11RenderTargetView *Renderer::UiTarget()
{
	if(!hdr_out || !EnsureUiLayer())
		return rtv;
	float clear[4] = { 0, 0, 0, 0 };
	context->ClearRenderTargetView(ui_rtv, clear);
	return ui_rtv;
}

void Renderer::CompositeUi()
{
	if(!hdr_out || !ui_srv)
		return;
	std::lock_guard<std::recursive_mutex> gl(lock);
	UiCB u = {};
	u.white = sdr_white;
	D3D11_MAPPED_SUBRESOURCE m;
	if(SUCCEEDED(context->Map(cb_ui, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
	{
		memcpy(m.pData, &u, sizeof(u));
		context->Unmap(cb_ui, 0);
	}
	context->OMSetRenderTargets(1, &rtv, nullptr);
	D3D11_VIEWPORT vp = { 0, 0, (float)width, (float)height, 0, 1 };
	context->RSSetViewports(1, &vp);
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(vs, nullptr, 0);
	context->PSSetShader(ps_ui, nullptr, 0);
	context->PSSetConstantBuffers(0, 1, &cb_ui);
	context->PSSetShaderResources(0, 1, &ui_srv);
	context->RSSetState(raster);
	context->OMSetBlendState(blend_premul, nullptr, 0xffffffff);
	context->Draw(3, 0);
	ID3D11ShaderResourceView *none = nullptr;
	context->PSSetShaderResources(0, 1, &none);
}

void Renderer::Present(bool vsync)
{
	UINT flags = (!vsync && tearing_supported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
	HRESULT hr = swapchain->Present(vsync ? 1 : 0, flags);
	if(hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
		Log("GPU device lost (0x%08lx)", device->GetDeviceRemovedReason());
}

uint32_t Renderer::LastPresentId()
{
	UINT id = 0;
	swapchain->GetLastPresentCount(&id);
	return id;
}

bool Renderer::LastDisplayed(uint32_t *present_id, double *vblank_ms)
{
	DXGI_FRAME_STATISTICS fs = {};
	if(FAILED(swapchain->GetFrameStatistics(&fs)) || fs.PresentCount == 0)
		return false;
	static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
	*present_id = fs.PresentCount;
	*vblank_ms = (double)fs.SyncQPCTime.QuadPart * 1000.0 / (double)freq.QuadPart;
	return true;
}

bool Renderer::FullscreenOptimized()
{
	IDXGISwapChainMedia *media = nullptr;
	if(FAILED(swapchain->QueryInterface(__uuidof(IDXGISwapChainMedia), (void **)&media)))
		return false;
	DXGI_FRAME_STATISTICS_MEDIA st = {};
	bool r = SUCCEEDED(media->GetFrameStatisticsMedia(&st)) && st.CompositionMode != DXGI_FRAME_PRESENTATION_MODE_COMPOSED;
	media->Release();
	return r;
}

// ---------------------------------------------------------------- smooth motion

bool Renderer::SmoothPipeline()
{
	if(sm_ps)
		return true;
	ID3DBlob *b[6] = { Compile(kCSDown, "cs_5_0"), Compile(kCSDown2, "cs_5_0"), Compile(kCSCoarse, "cs_5_0"),
		Compile(kCSFine, "cs_5_0"), Compile(kPSSmooth, "ps_5_0"), Compile(kCSMedian, "cs_5_0") };
	bool ok = b[0] && b[1] && b[2] && b[3] && b[4] && b[5];
	if(ok)
	{
		device->CreateComputeShader(b[0]->GetBufferPointer(), b[0]->GetBufferSize(), nullptr, &sm_down);
		device->CreateComputeShader(b[1]->GetBufferPointer(), b[1]->GetBufferSize(), nullptr, &sm_down2);
		device->CreateComputeShader(b[2]->GetBufferPointer(), b[2]->GetBufferSize(), nullptr, &sm_coarse);
		device->CreateComputeShader(b[3]->GetBufferPointer(), b[3]->GetBufferSize(), nullptr, &sm_fine);
		device->CreatePixelShader(b[4]->GetBufferPointer(), b[4]->GetBufferSize(), nullptr, &sm_ps);
		device->CreateComputeShader(b[5]->GetBufferPointer(), b[5]->GetBufferSize(), nullptr, &sm_median);
		D3D11_BUFFER_DESC bd = {};
		bd.ByteWidth = sizeof(SmoothCB);
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		device->CreateBuffer(&bd, nullptr, &sm_cb);
		bd.ByteWidth = sizeof(CsCB);
		device->CreateBuffer(&bd, nullptr, &sm_cscb);
	}
	for(auto *x : b)
		if(x)
			x->Release();
	return ok && sm_down && sm_down2 && sm_coarse && sm_fine && sm_ps && sm_median && sm_cb && sm_cscb;
}

static bool MakeTex(ID3D11Device *dev, int w, int h, DXGI_FORMAT fmt, UINT bind, ID3D11Texture2D **t,
	ID3D11ShaderResourceView **srv, ID3D11RenderTargetView **rtv, ID3D11UnorderedAccessView **uav)
{
	D3D11_TEXTURE2D_DESC td = {};
	td.Width = (UINT)w;
	td.Height = (UINT)h;
	td.MipLevels = td.ArraySize = 1;
	td.Format = fmt;
	td.SampleDesc.Count = 1;
	td.BindFlags = bind;
	if(FAILED(dev->CreateTexture2D(&td, nullptr, t)))
		return false;
	if(srv && FAILED(dev->CreateShaderResourceView(*t, nullptr, srv)))
		return false;
	if(rtv && FAILED(dev->CreateRenderTargetView(*t, nullptr, rtv)))
		return false;
	if(uav && FAILED(dev->CreateUnorderedAccessView(*t, nullptr, uav)))
		return false;
	return true;
}

void Renderer::SmoothRelease()
{
	for(int i = 0; i < 2; i++)
	{
		SAFE_RELEASE(sm_rgb_srv[i]); SAFE_RELEASE(sm_rgb_rtv[i]); SAFE_RELEASE(sm_rgb[i]);
		SAFE_RELEASE(sm_lh_srv[i]); SAFE_RELEASE(sm_lh_uav[i]); SAFE_RELEASE(sm_lh[i]);
		SAFE_RELEASE(sm_lq_srv[i]); SAFE_RELEASE(sm_lq_uav[i]); SAFE_RELEASE(sm_lq[i]);
	}
	SAFE_RELEASE(sm_mvq_srv); SAFE_RELEASE(sm_mvq_uav); SAFE_RELEASE(sm_mvq);
	SAFE_RELEASE(sm_mv_srv); SAFE_RELEASE(sm_mv_uav); SAFE_RELEASE(sm_mv);
	SAFE_RELEASE(sm_mvq2_srv); SAFE_RELEASE(sm_mvq2_uav); SAFE_RELEASE(sm_mvq2);
	SAFE_RELEASE(sm_mv2_srv); SAFE_RELEASE(sm_mv2_uav); SAFE_RELEASE(sm_mv2);
	sm_w = sm_h = 0;
	sm_frames = 0;
}

bool Renderer::SmoothResources(int w, int h)
{
	if(sm_rgb[0] && sm_w == w && sm_h == h)
		return true;
	SmoothRelease();
	int hw = w / 2, hh = h / 2, qw = hw / 2, qh = hh / 2;
	bool ok = true;
	for(int i = 0; i < 2 && ok; i++)
	{
		ok = MakeTex(device, w, h, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, &sm_rgb[i], &sm_rgb_srv[i], &sm_rgb_rtv[i], nullptr)
			&& MakeTex(device, hw, hh, DXGI_FORMAT_R16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &sm_lh[i], &sm_lh_srv[i], nullptr, &sm_lh_uav[i])
			&& MakeTex(device, qw, qh, DXGI_FORMAT_R16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &sm_lq[i], &sm_lq_srv[i], nullptr, &sm_lq_uav[i]);
	}
	sm_grid[0] = (hw + 7) / 8; sm_grid[1] = (hh + 7) / 8;
	sm_cgrid[0] = (qw + 7) / 8; sm_cgrid[1] = (qh + 7) / 8;
	ok = ok && MakeTex(device, sm_cgrid[0], sm_cgrid[1], DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &sm_mvq, &sm_mvq_srv, nullptr, &sm_mvq_uav)
		&& MakeTex(device, sm_cgrid[0], sm_cgrid[1], DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &sm_mvq2, &sm_mvq2_srv, nullptr, &sm_mvq2_uav)
		&& MakeTex(device, sm_grid[0], sm_grid[1], DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &sm_mv2, &sm_mv2_srv, nullptr, &sm_mv2_uav)
		&& MakeTex(device, sm_grid[0], sm_grid[1], DXGI_FORMAT_R16G16_FLOAT, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &sm_mv, &sm_mv_srv, nullptr, &sm_mv_uav);
	if(!ok)
	{
		Log("Smooth motion: couldn't create its textures");
		SmoothRelease();
		return false;
	}
	sm_w = w;
	sm_h = h;
	Log("Smooth motion: ready for %dx%d (motion grid %dx%d)", w, h, sm_grid[0], sm_grid[1]);
	return true;
}

static void SetCs(ID3D11DeviceContext *ctx, ID3D11Buffer *cb, const CsCB &c)
{
	D3D11_MAPPED_SUBRESOURCE m;
	if(SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
	{
		memcpy(m.pData, &c, sizeof(c));
		ctx->Unmap(cb, 0);
	}
	ctx->CSSetConstantBuffers(0, 1, &cb);
}

bool Renderer::SmoothPush(AVFrame *frame, float sharpen)
{
	if(!frame)
		return false;
	std::lock_guard<std::recursive_mutex> gl(lock);
	if(!SmoothPipeline() || !SmoothResources(frame->width & ~3, frame->height & ~3))
		return false;
	if(sm_hdr != hdr_out)
	{
		sm_hdr = hdr_out;   // frames encoded for a different output can't be mixed
		sm_frames = 0;
	}
	sm_cur ^= 1;
	int c = sm_cur, p = c ^ 1;
	if(!DrawVideoTo(frame, sharpen, sm_rgb_rtv[c], sm_w, sm_h, false))
		return false;
	ID3D11RenderTargetView *nortv = nullptr;
	context->OMSetRenderTargets(1, &nortv, nullptr);
	ID3D11ShaderResourceView *nosrv[3] = {};
	ID3D11UnorderedAccessView *nouav = nullptr;
	int hw = sm_w / 2, hh = sm_h / 2, qw = hw / 2, qh = hh / 2;
	CsCB cc = {};
	// luma pyramid of the new frame
	cc.a[0] = hw; cc.a[1] = hh;
	SetCs(context, sm_cscb, cc);
	context->CSSetShader(sm_down, nullptr, 0);
	context->CSSetShaderResources(0, 1, &sm_rgb_srv[c]);
	context->CSSetUnorderedAccessViews(0, 1, &sm_lh_uav[c], nullptr);
	context->Dispatch((hw + 7) / 8, (hh + 7) / 8, 1);
	context->CSSetUnorderedAccessViews(0, 1, &nouav, nullptr);
	cc.a[0] = qw; cc.a[1] = qh;
	SetCs(context, sm_cscb, cc);
	context->CSSetShader(sm_down2, nullptr, 0);
	context->CSSetShaderResources(0, 1, &sm_lh_srv[c]);
	context->CSSetUnorderedAccessViews(0, 1, &sm_lq_uav[c], nullptr);
	context->Dispatch((qw + 7) / 8, (qh + 7) / 8, 1);
	context->CSSetUnorderedAccessViews(0, 1, &nouav, nullptr);
	sm_frames++;
	if(sm_frames >= 2)
	{
		// motion: coarse (quarter size), then refined (half size)
		cc.a[0] = qw; cc.a[1] = qh; cc.b[0] = sm_cgrid[0]; cc.b[1] = sm_cgrid[1]; cc.c[0] = sm_cgrid[0]; cc.c[1] = sm_cgrid[1];
		SetCs(context, sm_cscb, cc);
		ID3D11ShaderResourceView *q[2] = { sm_lq_srv[p], sm_lq_srv[c] };
		context->CSSetShader(sm_coarse, nullptr, 0);
		context->CSSetShaderResources(0, 2, q);
		context->CSSetUnorderedAccessViews(0, 1, &sm_mvq_uav, nullptr);
		context->Dispatch(sm_cgrid[0], sm_cgrid[1], 1);
		context->CSSetUnorderedAccessViews(0, 1, &nouav, nullptr);
		Median(sm_mvq_srv, sm_mvq2_uav, sm_cgrid);
		std::swap(sm_mvq, sm_mvq2); std::swap(sm_mvq_srv, sm_mvq2_srv); std::swap(sm_mvq_uav, sm_mvq2_uav);
		cc.a[0] = hw; cc.a[1] = hh; cc.b[0] = sm_grid[0]; cc.b[1] = sm_grid[1];
		SetCs(context, sm_cscb, cc);
		ID3D11ShaderResourceView *h3[3] = { sm_lh_srv[p], sm_lh_srv[c], sm_mvq_srv };
		context->CSSetShader(sm_fine, nullptr, 0);
		context->CSSetSamplers(0, 1, &sampler);
		context->CSSetShaderResources(0, 3, h3);
		context->CSSetUnorderedAccessViews(0, 1, &sm_mv2_uav, nullptr);
		context->Dispatch(sm_grid[0], sm_grid[1], 1);
		context->CSSetUnorderedAccessViews(0, 1, &nouav, nullptr);
		context->CSSetShaderResources(0, 3, nosrv);
		Median(sm_mv2_srv, sm_mv_uav, sm_grid);
	}
	context->CSSetShaderResources(0, 3, nosrv);
	context->CSSetShader(nullptr, nullptr, 0);
	return sm_frames >= 2;
}

void Renderer::Median(ID3D11ShaderResourceView *src, ID3D11UnorderedAccessView *dst, const int *grid)
{
	CsCB cc = {};
	cc.a[0] = grid[0]; cc.a[1] = grid[1];
	SetCs(context, sm_cscb, cc);
	ID3D11ShaderResourceView *nosrv[3] = {};
	ID3D11UnorderedAccessView *nouav = nullptr;
	context->CSSetShaderResources(0, 3, nosrv);
	context->CSSetShader(sm_median, nullptr, 0);
	context->CSSetShaderResources(0, 1, &src);
	context->CSSetUnorderedAccessViews(0, 1, &dst, nullptr);
	context->Dispatch((grid[0] + 7) / 8, (grid[1] + 7) / 8, 1);
	context->CSSetUnorderedAccessViews(0, 1, &nouav, nullptr);
	context->CSSetShaderResources(0, 1, nosrv);
}

bool Renderer::SmoothDrawTo(bool mid, ID3D11RenderTargetView *target, int tw, int th)
{
	std::lock_guard<std::recursive_mutex> gl(lock);
	if(sm_frames < 1 || !sm_ps)
		return false;
	if(sm_frames < 2)
		mid = false;
	int c = sm_cur, p = c ^ 1;
	double fw = sm_w, fh = sm_h;
	double scale = std::min(tw / fw, th / fh);
	double dw = std::round(fw * scale), dh = std::round(fh * scale);
	double ox = std::floor((tw - dw) / 2), oy = std::floor((th - dh) / 2);
	SmoothCB k = {};
	k.frame_size[0] = (float)fw; k.frame_size[1] = (float)fh;
	k.dst_origin[0] = (float)ox; k.dst_origin[1] = (float)oy;
	k.dst_size[0] = (float)dw; k.dst_size[1] = (float)dh;
	k.half_size[0] = (float)(sm_w / 2); k.half_size[1] = (float)(sm_h / 2);
	k.grid[0] = sm_grid[0]; k.grid[1] = sm_grid[1];
	k.mid = mid ? 1.0f : 0.0f;
	D3D11_MAPPED_SUBRESOURCE m;
	if(SUCCEEDED(context->Map(sm_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
	{
		memcpy(m.pData, &k, sizeof(k));
		context->Unmap(sm_cb, 0);
	}
	context->OMSetRenderTargets(1, &target, nullptr);
	D3D11_VIEWPORT vp = { 0, 0, (float)tw, (float)th, 0, 1 };
	context->RSSetViewports(1, &vp);
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(vs, nullptr, 0);
	context->PSSetShader(sm_ps, nullptr, 0);
	context->PSSetConstantBuffers(0, 1, &sm_cb);
	ID3D11ShaderResourceView *srv[5] = { sm_rgb_srv[p], sm_rgb_srv[c], sm_lh_srv[p], sm_lh_srv[c], sm_mv_srv };
	context->PSSetShaderResources(0, 5, srv);
	context->PSSetSamplers(0, 1, &sampler);
	context->RSSetState(raster);
	context->OMSetBlendState(blend, nullptr, 0xffffffff);
	context->Draw(3, 0);
	ID3D11ShaderResourceView *none[5] = {};
	context->PSSetShaderResources(0, 5, none);
	return true;
}

bool Renderer::SmoothDraw(bool mid)
{
	return SmoothDrawTo(mid, rtv, width, height);
}

// test hook: the in-between (or current) frame at its own size as BGRA (SDR output only)
bool Renderer::SmoothCapture(bool mid, std::vector<uint8_t> *bgra, int *w, int *h)
{
	std::lock_guard<std::recursive_mutex> gl(lock);
	if(sm_frames < 2)
		return false;
	ID3D11Texture2D *t = nullptr, *st = nullptr, *t8 = nullptr;
	ID3D11RenderTargetView *r = nullptr;
	bool ok = MakeTex(device, sm_w, sm_h, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET, &t, nullptr, &r, nullptr)
		&& SmoothDrawTo(mid, r, sm_w, sm_h);
	if(ok)
	{
		D3D11_TEXTURE2D_DESC td;
		t->GetDesc(&td);
		td.Usage = D3D11_USAGE_STAGING;
		td.BindFlags = 0;
		td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ok = SUCCEEDED(device->CreateTexture2D(&td, nullptr, &st));
	}
	if(ok)
	{
		context->CopyResource(st, t);
		D3D11_MAPPED_SUBRESOURCE m;
		ok = SUCCEEDED(context->Map(st, 0, D3D11_MAP_READ, 0, &m));
		if(ok)
		{
			bgra->resize((size_t)sm_w * sm_h * 4);
			for(int y = 0; y < sm_h; y++)
			{
				const uint32_t *src = (const uint32_t *)((uint8_t *)m.pData + (size_t)y * m.RowPitch);
				uint8_t *d = bgra->data() + (size_t)y * sm_w * 4;
				for(int x = 0; x < sm_w; x++)
				{
					uint32_t v = src[x];
					d[x * 4 + 2] = (uint8_t)(((v & 1023) * 255 + 511) / 1023);
					d[x * 4 + 1] = (uint8_t)((((v >> 10) & 1023) * 255 + 511) / 1023);
					d[x * 4 + 0] = (uint8_t)((((v >> 20) & 1023) * 255 + 511) / 1023);
					d[x * 4 + 3] = 255;
				}
			}
			context->Unmap(st, 0);
			*w = sm_w;
			*h = sm_h;
		}
	}
	(void)t8;
	context->OMSetRenderTargets(1, &rtv, nullptr);
	SAFE_RELEASE(st);
	SAFE_RELEASE(r);
	SAFE_RELEASE(t);
	return ok;
}

} // namespace fp
