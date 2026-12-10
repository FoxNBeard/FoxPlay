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

} // namespace fp
