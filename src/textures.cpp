#include "textures.h"
#include "applog.h"

#include <windows.h>
#include <shlwapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

namespace fp {

// Decoded source images (premultiplied RGBA as floats) and textures made from them.
struct Source
{
	int w = 0, h = 0;
	std::vector<float> px;   // premultiplied r,g,b,a in 0..1
};
static std::map<int, Source> g_sources;
static std::map<int, UiImage> g_images;                 // full-size textures
static std::map<long long, UiImage> g_sized;            // (id, w, h) -> exact-size texture
static ID3D11Device *g_device = nullptr;

static bool Decode(IWICImagingFactory *wic, int id, Source &out)
{
	HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
	if(!res)
		return false;
	HGLOBAL mem = LoadResource(nullptr, res);
	const BYTE *data = (const BYTE *)LockResource(mem);
	DWORD size = SizeofResource(nullptr, res);
	IStream *stream = SHCreateMemStream(data, size);
	if(!stream)
		return false;
	IWICBitmapDecoder *dec = nullptr;
	IWICBitmapFrameDecode *frame = nullptr;
	IWICFormatConverter *conv = nullptr;
	bool ok = false;
	UINT w = 0, h = 0;
	std::vector<BYTE> pixels;
	if(SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec))
		&& SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv))
		&& SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))
		&& SUCCEEDED(conv->GetSize(&w, &h)))
	{
		pixels.resize((size_t)w * h * 4);
		ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)pixels.size(), pixels.data()));
	}
	if(conv) conv->Release();
	if(frame) frame->Release();
	if(dec) dec->Release();
	stream->Release();
	if(!ok)
		return false;
	out.w = (int)w;
	out.h = (int)h;
	out.px.resize(pixels.size());
	for(size_t i = 0; i < pixels.size(); i += 4)
	{
		float a = pixels[i + 3] / 255.0f;
		out.px[i + 0] = pixels[i + 0] / 255.0f * a;
		out.px[i + 1] = pixels[i + 1] / 255.0f * a;
		out.px[i + 2] = pixels[i + 2] / 255.0f * a;
		out.px[i + 3] = a;
	}
	return true;
}

// Area-average resample along one axis (each output pixel = exact coverage-weighted mean of the input).
static std::vector<float> ResampleAxis(const std::vector<float> &in, int w, int h, int nw, int nh, bool horizontal)
{
	int n_in = horizontal ? w : h, n_out = horizontal ? nw : nh;
	int lines = horizontal ? h : w;
	std::vector<float> out((size_t)nw * nh * 4, 0.0f);
	double scale = (double)n_in / n_out;
	for(int o = 0; o < n_out; o++)
	{
		double s0 = o * scale, s1 = (o + 1) * scale;
		for(int l = 0; l < lines; l++)
		{
			float acc[4] = { 0, 0, 0, 0 };
			for(int i = (int)std::floor(s0); i < (int)std::ceil(s1) && i < n_in; i++)
			{
				double cov = std::min(s1, (double)i + 1) - std::max(s0, (double)i);
				if(cov <= 0)
					continue;
				const float *p = &in[((size_t)(horizontal ? l * w + i : i * w + l)) * 4];
				for(int c = 0; c < 4; c++)
					acc[c] += (float)(p[c] * cov);
			}
			float *q = &out[((size_t)(horizontal ? l * nw + o : o * nw + l)) * 4];
			for(int c = 0; c < 4; c++)
				q[c] = (float)(acc[c] / scale);
		}
	}
	return out;
}

static UiImage MakeTexture(const std::vector<float> &px, int w, int h)
{
	UiImage img;
	if(!g_device)
		return img;
	// back to straight alpha, which is what ImGui's blending expects
	std::vector<BYTE> bytes((size_t)w * h * 4);
	for(size_t i = 0; i < bytes.size(); i += 4)
	{
		float a = px[i + 3];
		for(int c = 0; c < 3; c++)
			bytes[i + c] = (BYTE)std::lround(std::clamp(a > 0 ? px[i + c] / a : 0.0f, 0.0f, 1.0f) * 255);
		bytes[i + 3] = (BYTE)std::lround(std::clamp(a, 0.0f, 1.0f) * 255);
	}
	D3D11_TEXTURE2D_DESC td = {};
	td.Width = w;
	td.Height = h;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_IMMUTABLE;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA sd = { bytes.data(), (UINT)w * 4, 0 };
	ID3D11Texture2D *tex = nullptr;
	if(FAILED(g_device->CreateTexture2D(&td, &sd, &tex)))
		return img;
	if(SUCCEEDED(g_device->CreateShaderResourceView(tex, nullptr, &img.srv)))
	{
		img.w = w;
		img.h = h;
	}
	tex->Release();
	return img;
}

bool LoadUiImages(ID3D11Device *device)
{
	g_device = device;
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	IWICImagingFactory *wic = nullptr;
	if(FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
	{
		Log("WIC unavailable: UI images not loaded");
		return false;
	}
	bool all = true;
	for(int id : { IMG_LOGO_96, IMG_LOGO_256, IMG_CONTROLLER })
	{
		Source src;
		if(!Decode(wic, id, src))
		{
			Log("UI image %d failed to load", id);
			all = false;
			continue;
		}
		g_images[id] = MakeTexture(src.px, src.w, src.h);
		g_sources[id] = std::move(src);
	}
	wic->Release();
	return all;
}

void FreeUiImages()
{
	for(auto &kv : g_images)
		if(kv.second.srv)
			kv.second.srv->Release();
	for(auto &kv : g_sized)
		if(kv.second.srv)
			kv.second.srv->Release();
	g_images.clear();
	g_sized.clear();
	g_sources.clear();
}

const UiImage &GetUiImage(ImageId id)
{
	static UiImage none;
	auto it = g_images.find(id);
	return it == g_images.end() ? none : it->second;
}

const UiImage &GetUiImageSized(ImageId id, int w, int h)
{
	auto src = g_sources.find(id);
	if(src == g_sources.end() || w <= 0 || h <= 0)
		return GetUiImage(id);
	const Source &s = src->second;
	if(w >= s.w || h >= s.h)
		return GetUiImage(id);   // only ever shrink; bilinear is fine for 1:1 and up
	long long key = ((long long)id << 32) | ((long long)w << 16) | h;
	auto it = g_sized.find(key);
	if(it != g_sized.end())
		return it->second;
	std::vector<float> tmp = ResampleAxis(s.px, s.w, s.h, w, s.h, true);
	std::vector<float> out = ResampleAxis(tmp, w, s.h, w, h, false);
	return g_sized[key] = MakeTexture(out, w, h);
}

} // namespace fp
