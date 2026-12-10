// D3D11 presenter: flip-model swapchain (tearing allowed in low-latency mode), 10-bit backbuffer,
// zero-copy YUV -> RGB of the hardware decoder's textures, optional contrast-adaptive sharpening,
// and HDR10 output (PQ / BT.2020) with the UI composited at Windows' SDR brightness.
#pragma once

#include <d3d11_1.h>
#include <dxgi1_6.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct AVFrame;

namespace fp {

struct DisplayInfo
{
	bool hdr = false;            // Windows HDR is on for the monitor showing the window
	float sdr_white_nits = 203;  // Windows "SDR content brightness"
	float max_nits = 0;          // display's reported peak
	std::string name;
};

class Renderer
{
public:
	bool Init(HWND hwnd);
	void Shutdown();
	void Resize();                       // call after the window size changed
	ID3D11Device *Device() const { return device; }
	ID3D11DeviceContext *Context() const { return context; }
	std::recursive_mutex &Lock() { return lock; }   // shared with the FFmpeg D3D11VA decoder
	int Width() const { return width; }
	int Height() const { return height; }
	bool TearingSupported() const { return tearing_supported; }

	DisplayInfo QueryDisplay();          // fresh query (Windows HDR can be toggled any time)
	bool SetHdrOutput(bool on);          // switch the swapchain between sRGB and PQ BT.2020
	bool HdrOutput() const { return hdr_out; }
	bool LastFrameHdr() const { return last_frame_pq; }
	bool HasFrame() const { return last_tags >= 0; }

	void BeginFrame(float r, float g, float b);    // binds + clears the backbuffer
	bool DrawVideo(AVFrame *frame, float sharpen);   // full-window, aspect-correct letterbox
	bool CaptureFrame(AVFrame *frame, std::vector<uint8_t> *bgra, int *w, int *h);
	// UI: draw ImGui into UiTarget(), then CompositeUi(). In SDR the target is the backbuffer itself;
	// in HDR it's an 8-bit sRGB layer that gets converted to PQ at the SDR white level.
	ID3D11RenderTargetView *UiTarget();
	void CompositeUi();
	ID3D11RenderTargetView *Target() const { return rtv; }
	// vsync=false: present immediately (tearing allowed if the display path supports it)
	void Present(bool vsync);
	// Present id of the last Present() (DXGI present count)
	uint32_t LastPresentId();
	// Latest display report from DXGI: present id that reached the screen and the vblank time (QPC ms).
	// false while DXGI can't tell (e.g. a composed window).
	bool LastDisplayed(uint32_t *present_id, double *vblank_ms);
	bool FullscreenOptimized();          // is DXGI flipping us directly (no DWM copy)? best effort

private:
	bool DrawVideoTo(AVFrame *frame, float sharpen, ID3D11RenderTargetView *target, int tw, int th, bool sdr_capture);
	bool CreateTarget();
	bool CreatePipeline();
	bool EnsureUiLayer();
	void ReleaseUiLayer();

	HWND hwnd = nullptr;
	ID3D11Device *device = nullptr;
	ID3D11DeviceContext *context = nullptr;
	IDXGISwapChain1 *swapchain = nullptr;
	ID3D11RenderTargetView *rtv = nullptr;
	ID3D11VertexShader *vs = nullptr;
	ID3D11PixelShader *ps = nullptr;
	ID3D11PixelShader *ps_ui = nullptr;
	ID3D11Buffer *cb = nullptr;
	ID3D11Buffer *cb_ui = nullptr;
	ID3D11SamplerState *sampler = nullptr;
	ID3D11RasterizerState *raster = nullptr;
	ID3D11BlendState *blend = nullptr;
	ID3D11BlendState *blend_premul = nullptr;
	ID3D11Texture2D *ui_tex = nullptr;
	ID3D11RenderTargetView *ui_rtv = nullptr;
	ID3D11ShaderResourceView *ui_srv = nullptr;
	int ui_w = 0, ui_h = 0;
	std::recursive_mutex lock;
	bool tearing_supported = false;
	bool ten_bit = false;
	bool hdr_out = false;
	bool last_frame_pq = false;
	int last_tags = -1;
	float sdr_white = 203;
	int width = 0, height = 0;
};

} // namespace fp
