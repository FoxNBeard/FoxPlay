// FoxPlay Setup: installer and uninstaller in one small exe, drawn with the same look as the app
// (Dear ImGui on Direct3D 11, the app's backdrop, glows, gradients and pill buttons).
//   FoxPlay-Setup.exe                    install / update (animated screens)
//   FoxPlay-Setup.exe --quiet [--desktop] install without a window
//   "Uninstall FoxPlay.exe" --uninstall [--quiet]
//   FoxPlay-Setup.exe --update [--wait <pid>]   started by FoxPlay's updater: installs right away, then starts FoxPlay
#include "setup_core.h"

#include "applog.h"
#include "textures.h"
#include "theme.h"

#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <shellapi.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <imgui_internal.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace fp {
void Log(const char *, ...) {}
} // namespace fp

namespace fp {

static float g_scale = 1.0f;
static ImFont *g_font_ui = nullptr, *g_font_strong = nullptr;
static float UiKitScale() { return g_scale; }
static ImFont *UiKitFont(bool strong) { return strong ? g_font_strong : g_font_ui; }
#define UIKIT_GLASS_ROWS 1
#include "uikit.inl"

static const char *ICON_CLOSE = "\xEE\x9C\x91";     // E711
static const char *ICON_MIN = "\xEE\xA4\xA1";       // E921
static const char *ICON_WARN = "\xEE\x9E\xBA";      // E7BA
static const char *ICON_CHECK = "\xEE\x9C\xBE";     // E73E

// ---------------------------------------------------------------- window + D3D

static HWND g_hwnd;
static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static IDXGISwapChain1 *g_swap;
static ID3D11RenderTargetView *g_rtv;
static bool g_busy = false;          // install/uninstall running: the window can't be closed
static float g_drag_h = 56, g_buttons_w = 96;

static void CreateRtv()
{
	ID3D11Texture2D *back = nullptr;
	g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
	g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
	back->Release();
}

static bool InitD3D(HWND hwnd)
{
	D3D_FEATURE_LEVEL fl;
	UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
	if(FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx))
		&& FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx)))
		return false;
	IDXGIDevice *dd = nullptr;
	IDXGIAdapter *ad = nullptr;
	IDXGIFactory2 *fac = nullptr;
	g_dev->QueryInterface(IID_PPV_ARGS(&dd));
	dd->GetAdapter(&ad);
	ad->GetParent(IID_PPV_ARGS(&fac));
	DXGI_SWAP_CHAIN_DESC1 sd = {};
	sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sd.SampleDesc.Count = 1;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.BufferCount = 2;
	sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	HRESULT hr = fac->CreateSwapChainForHwnd(g_dev, hwnd, &sd, nullptr, nullptr, &g_swap);
	fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
	fac->Release();
	ad->Release();
	dd->Release();
	if(FAILED(hr))
		return false;
	CreateRtv();
	return true;
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	if(ImGui_ImplWin32_WndProcHandler(h, msg, wp, lp))
		return 1;
	switch(msg)
	{
	case WM_NCCALCSIZE:
		if(wp)
			return 0;   // whole window is client area (custom title bar)
		break;
	case WM_NCHITTEST:
	{
		POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
		ScreenToClient(h, &p);
		RECT rc;
		GetClientRect(h, &rc);
		if(p.y >= 0 && p.y < S(g_drag_h) && p.x < rc.right - S(g_buttons_w))
			return HTCAPTION;
		return HTCLIENT;
	}
	case WM_SIZE:
		if(g_swap && wp != SIZE_MINIMIZED)
		{
			if(g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
			g_swap->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);
			CreateRtv();
		}
		return 0;
	case WM_CLOSE:
		if(g_busy)
			return 0;
		DestroyWindow(h);
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(h, msg, wp, lp);
}

static void LoadFonts()
{
	ImGuiIO &io = ImGui::GetIO();
	const char *ui = "C:\\Windows\\Fonts\\SegUIVar.ttf";
	if(GetFileAttributesA(ui) == INVALID_FILE_ATTRIBUTES)
		ui = "C:\\Windows\\Fonts\\segoeui.ttf";
	const char *sb = "C:\\Windows\\Fonts\\seguisb.ttf";
	const char *icons = "C:\\Windows\\Fonts\\SegoeIcons.ttf";
	if(GetFileAttributesA(icons) == INVALID_FILE_ATTRIBUTES)
		icons = "C:\\Windows\\Fonts\\segmdl2.ttf";
	float base = 16.0f * g_scale;
	ImFontConfig cfg;
	cfg.OversampleH = 2;
	ImFontConfig merge;
	merge.MergeMode = true;
	merge.GlyphOffset = ImVec2(0, 2 * g_scale);
	g_font_ui = io.Fonts->AddFontFromFileTTF(ui, base, &cfg);
	if(g_font_ui)
		io.Fonts->AddFontFromFileTTF(icons, base, &merge);
	g_font_strong = io.Fonts->AddFontFromFileTTF(sb, base, &cfg);
	if(g_font_strong)
		io.Fonts->AddFontFromFileTTF(icons, base, &merge);
	if(!g_font_ui)
		g_font_ui = io.Fonts->AddFontDefault();
	if(!g_font_strong)
		g_font_strong = g_font_ui;
}

// ---------------------------------------------------------------- screens

enum class Screen { Welcome, Working, Done, Error };

struct Ui
{
	bool uninstall = false;
	bool update_mode = false;
	Screen screen = Screen::Welcome;
	double screen_t0 = 0;
	bool desktop = true;
	std::string installed;
	setup::Job job;
	float shown_progress = 0;
	bool launch_after = false;
	bool quit = false;

	void Go(Screen s)
	{
		screen = s;
		screen_t0 = ImGui::GetTime();
	}
};

static std::string MB(uint64_t bytes)
{
	char b[32];
	snprintf(b, sizeof(b), "%.0f MB", bytes / (1024.0 * 1024.0));
	return b;
}

// Gradient progress bar with a soft glow under the fill and a light sweep moving across it
static void ProgressBar(ImDrawList *dl, ImVec2 a, ImVec2 b, float p)
{
	const Theme &t = CurrentTheme();
	float r = (b.y - a.y) / 2;
	dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, t.dark ? 0.07f : 0.5f)), r);
	dl->AddRect(a, b, Col(ImVec4(1, 1, 1, t.dark ? 0.10f : 0.7f)), r, 0, S(1));
	float w = (b.x - a.x) * Clamp01(p);
	if(w < r * 2)
		w = p > 0 ? r * 2 : 0;
	if(w <= 0)
		return;
	ImVec2 fb(a.x + w, b.y);
	SoftShadow(dl, a, fb, r, ImVec4(t.accent2.x, t.accent2.y, t.accent2.z, 0.45f), S(14), S(3));
	GradientRect(dl, a, fb, r, t.accent, t.accent2);
	// moving sheen
	float time = (float)ImGui::GetTime();
	float sx = a.x + std::fmod(time * S(260), w + S(160)) - S(80);
	int v0 = dl->VtxBuffer.Size;
	dl->PushClipRect(a, fb, true);
	dl->AddRectFilledMultiColor(ImVec2(sx - S(60), a.y), ImVec2(sx, b.y), Col(ImVec4(1, 1, 1, 0)), Col(ImVec4(1, 1, 1, 0.35f)),
		Col(ImVec4(1, 1, 1, 0.35f)), Col(ImVec4(1, 1, 1, 0)));
	dl->AddRectFilledMultiColor(ImVec2(sx, a.y), ImVec2(sx + S(60), b.y), Col(ImVec4(1, 1, 1, 0.35f)), Col(ImVec4(1, 1, 1, 0)),
		Col(ImVec4(1, 1, 1, 0)), Col(ImVec4(1, 1, 1, 0.35f)));
	dl->PopClipRect();
	(void)v0;
}

// Animated "done" badge: a gradient ring that draws itself, a check that strokes in, and a burst of sparks
static void SuccessBadge(ImDrawList *dl, ImVec2 c, float rad, float t, bool removed)
{
	const Theme &th = CurrentTheme();
	float ring = EaseOut(t / 0.55f);
	float pop = 1 + 0.08f * std::sin(Clamp01((t - 0.45f) / 0.35f) * 3.14159f);
	float R = rad * pop;
	RadialGlow(dl, c, R * 2.6f, ImVec4(th.accent2.x, th.accent2.y, th.accent2.z, 0.38f * ring));
	// sparks
	if(t > 0.4f && t < 1.6f)
	{
		float k = (t - 0.4f) / 1.2f;
		for(int i = 0; i < 14; i++)
		{
			float ang = i / 14.0f * 6.2831853f + 0.3f;
			float d = R * (1.15f + 0.9f * EaseOut(k));
			ImVec2 p(c.x + std::cos(ang) * d, c.y + std::sin(ang) * d);
			ImVec4 col = Mix(th.accent, th.accent2, (float)(i % 3) / 2.0f);
			dl->AddCircleFilled(p, S(3.2f) * (1 - k), Col(col, 1 - k));
		}
	}
	// filled disc + ring
	int v0 = dl->VtxBuffer.Size;
	dl->AddCircleFilled(c, R * ring, Col(ImVec4(1, 1, 1, 1)), 96);
	ShadeGradient(dl, v0, ImVec2(c.x - R, c.y - R), ImVec2(c.x + R, c.y + R), th.accent, th.accent2);
	dl->AddCircle(c, R * ring + S(6), Col(ImVec4(1, 1, 1, 0.18f * ring)), 96, S(1.5f));
	// check mark (or a soft "bye" check for uninstall)
	float ck = EaseOut((t - 0.35f) / 0.4f);
	if(ck > 0)
	{
		ImVec2 p0(c.x - R * 0.38f, c.y + R * 0.02f), p1(c.x - R * 0.10f, c.y + R * 0.30f), p2(c.x + R * 0.42f, c.y - R * 0.28f);
		float l1 = std::hypot(p1.x - p0.x, p1.y - p0.y), l2 = std::hypot(p2.x - p1.x, p2.y - p1.y);
		float len = (l1 + l2) * ck;
		ImU32 white = Col(ImVec4(1, 1, 1, 1));
		float th_w = S(removed ? 5.5f : 6.5f);
		if(len <= l1)
			dl->AddLine(p0, ImVec2(p0.x + (p1.x - p0.x) * len / l1, p0.y + (p1.y - p0.y) * len / l1), white, th_w);
		else
		{
			float k2 = (len - l1) / l2;
			ImVec2 e(p1.x + (p2.x - p1.x) * k2, p1.y + (p2.y - p1.y) * k2);
			ImVec2 pts[3] = { p0, p1, e };
			dl->AddPolyline(pts, 3, white, 0, th_w);
		}
		dl->AddCircleFilled(p0, th_w / 2, white);
	}
}

static void TitleBar(ImDrawList *dl, ImVec2 ds, Ui &ui)
{
	const Theme &t = CurrentTheme();
	// small brand mark + window name (the big logo lives in the page)
	LogoMark(dl, ImVec2(S(18), S(14)), S(26), 0);
	dl->AddText(g_font_strong, S(14), ImVec2(S(52), S(19)), Col(t.text, 0.85f), ui.uninstall ? "Uninstall FoxPlay" : ui.update_mode ? "FoxPlay Update" : "FoxPlay Setup");
	ImGui::SetCursorScreenPos(ImVec2(ds.x - S(92), S(8)));
	if(IconButton("##min", ICON_MIN, nullptr))
		ShowWindow(g_hwnd, SW_MINIMIZE);
	ImGui::SetCursorScreenPos(ImVec2(ds.x - S(48), S(8)));
	ImGui::BeginDisabled(g_busy);
	if(IconButton("##close", ICON_CLOSE, nullptr))
		PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
	ImGui::EndDisabled();
}

// Big gradient wordmark with a soft glow under it
static void Wordmark(ImDrawList *dl, float cx, float y, const char *text, float size)
{
	const Theme &t = CurrentTheme();
	ImVec2 ts = TextSize(g_font_strong, size, text);
	ImVec2 pos(std::floor(cx - ts.x / 2), y);
	RadialGlow(dl, ImVec2(cx, y + ts.y * 0.55f), ts.x * 0.75f, ImVec4(t.accent2.x, t.accent2.y, t.accent2.z, 0.16f));
	GradientText(dl, g_font_strong, S(size), pos, text, t.accent, t.accent2);
}

static void Pill(ImDrawList *dl, float cx, float y, const char *text, ImVec4 col)
{
	ImVec2 ts = TextSize(g_font_strong, 12.5f, text);
	ImVec2 a(std::floor(cx - ts.x / 2 - S(12)), y), b(std::floor(cx + ts.x / 2 + S(12)), y + S(24));
	dl->AddRectFilled(a, b, Col(col, 0.14f), S(12));
	dl->AddRect(a, b, Col(col, 0.45f), S(12), 0, S(1));
	dl->AddText(g_font_strong, S(12.5f), ImVec2(a.x + S(12), a.y + (S(24) - ts.y) / 2), Col(col), text);
}

static void DrawUi(Ui &ui)
{
	const Theme &t = CurrentTheme();
	ImGuiIO &io = ImGui::GetIO();
	ImVec2 ds = io.DisplaySize;
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ds);
	ImGui::Begin("##setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	DrawBackdrop(dl, ds);
	// hairline frame (the window is borderless)
	dl->AddRect(ImVec2(0, 0), ds, Col(ImVec4(1, 1, 1, t.dark ? 0.08f : 0.5f)), 0, 0, S(1));
	TitleBar(dl, ds, ui);

	double now = ImGui::GetTime();
	float st = (float)(now - ui.screen_t0);
	float in = EaseOut(st / 0.45f);
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, in);
	float lift = S(16) * (1 - in);
	float cx = ds.x / 2;
	float bw = S(260), bh = S(56);
	// keyboard: Enter = the highlighted (primary) button, Esc = close / keep
	bool ready = st > 0.35f;
	bool enter = ready && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
	bool esc = ready && ImGui::IsKeyPressed(ImGuiKey_Escape, false);

	switch(ui.screen)
	{
	case Screen::Welcome:
	{
		// logo with a breathing glow
		float breathe = 0.5f + 0.5f * std::sin((float)now * 1.6f);
		float ls = S(118);
		float ly = S(70) + lift;
		RadialGlow(dl, ImVec2(cx, ly + ls * 0.55f), ls * (1.35f + 0.08f * breathe), ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.22f + 0.06f * breathe));
		LogoMark(dl, ImVec2(cx - ls / 2, ly), ls, 0.30f);
		float y = ly + ls + S(12);
		if(ui.uninstall)
		{
			Wordmark(dl, cx, y, "Uninstall FoxPlay?", 34);
			y += S(52);
			CenteredText(dl, g_font_ui, 15, cx, y, Col(t.text_dim), "This removes FoxPlay completely. Nothing is left behind:");
			y += S(34);
			const char *items[] = { "The app and its shortcuts", "Your settings and PS5 pairing", "Logs and PlayStation sign-in data" };
			float lw = S(300);
			for(auto *it : items)
			{
				ImVec2 dot(cx - lw / 2 + S(6), y + S(10));
				int v0 = dl->VtxBuffer.Size;
				dl->AddCircleFilled(dot, S(4), Col(ImVec4(1, 1, 1, 1)));
				ShadeGradient(dl, v0, ImVec2(dot.x - S(4), dot.y - S(4)), ImVec2(dot.x + S(4), dot.y + S(4)), t.accent, t.accent2);
				dl->AddText(g_font_ui, S(15), ImVec2(cx - lw / 2 + S(22), y), Col(t.text), it);
				y += S(27);
			}
			y += S(20);
			float gap = S(14), w2 = S(200);
			ImGui::SetCursorScreenPos(ImVec2(cx - w2 - gap / 2, y));
			if(BigButton("##keep", nullptr, "Keep FoxPlay", ImVec2(w2, bh), false) || esc)
				ui.quit = true;
			ImGui::SetCursorScreenPos(ImVec2(cx + gap / 2, y));
			if(BigButton("##uninstall", nullptr, "Uninstall", ImVec2(w2, bh), true) || enter)
			{
				ui.job.Uninstall();
				g_busy = true;
				ui.Go(Screen::Working);
			}
		}
		else
		{
			Wordmark(dl, cx, y, "FoxPlay", 46);
			y += S(62);
			CenteredText(dl, g_font_ui, 16, cx, y, Col(t.text_dim), "PS5 Remote Play with minimal delay");
			y += S(36);
			std::string pill = "Version " + setup::PayloadVersion();
			if(!ui.installed.empty() && ui.installed != "?")
				pill = "Update  " + ui.installed + "  \xE2\x86\x92  " + setup::PayloadVersion();
			Pill(dl, cx, y, pill.c_str(), t.accent);
			y += S(46);
			// desktop shortcut toggle, centered and compact
			// the child is wider than the row so the hover pill (10 px past each side) isn't clipped
			float tw = S(300), pad = S(14);
			ImGui::SetCursorScreenPos(ImVec2(cx - tw / 2 - pad, y));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, 0));
			ImGui::BeginChild("##opts", ImVec2(tw + pad * 2, S(40)), ImGuiChildFlags_AlwaysUseWindowPadding,
				ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
			Toggle("Shortcut on the desktop", &ui.desktop);
			ImGui::EndChild();
			ImGui::PopStyleVar();
			y += S(54);
			ImGui::SetCursorScreenPos(ImVec2(cx - bw / 2, y));
			bool update = !ui.installed.empty();
			if(esc)
				ui.quit = true;
			if(BigButton("##install", nullptr, update ? "Update" : "Install", ImVec2(bw, bh), true, 0.10f * breathe) || enter)
			{
				ui.job.Install(ui.desktop);
				g_busy = true;
				ui.Go(Screen::Working);
			}
			y += bh + S(18);
			std::string fine = "Just for you \xC2\xB7 no admin rights \xC2\xB7 " + MB(setup::PayloadSize());
			CenteredText(dl, g_font_ui, 12.5f, cx, y, Col(t.text_dim, 0.8f), fine.c_str());
		}
		break;
	}
	case Screen::Working:
	{
		float target = ui.job.Progress();
		ui.shown_progress = Anim(ImGui::GetID("##prog"), target, 6);
		if(ui.job.Done())
		{
			g_busy = false;
			if(ui.job.Failed())
				ui.Go(Screen::Error);
			else if(ui.shown_progress > 0.985f)
				ui.Go(Screen::Done);
		}
		// spinning gradient ring around the logo
		float ls = S(96);
		ImVec2 c(cx, S(150) + lift);
		float time = (float)now;
		RadialGlow(dl, c, ls * 1.6f, ImVec4(t.accent2.x, t.accent2.y, t.accent2.z, 0.22f));
		for(int i = 0; i < 2; i++)
		{
			float a0 = time * (i ? -1.3f : 2.2f) + i * 2.0f;
			int v0 = dl->VtxBuffer.Size;
			dl->PathArcTo(c, ls * (0.78f + 0.12f * i), a0, a0 + (i ? 1.6f : 2.6f), 48);
			dl->PathStroke(Col(ImVec4(1, 1, 1, i ? 0.55f : 1.0f)), 0, S(i ? 2.0f : 3.5f));
			ShadeGradient(dl, v0, ImVec2(c.x - ls, c.y - ls), ImVec2(c.x + ls, c.y + ls), t.accent, t.accent2);
		}
		LogoMark(dl, ImVec2(c.x - ls * 0.6f, c.y - ls * 0.6f), ls * 1.2f, 0);
		float y = c.y + ls + S(20);
		std::string status = ui.job.Status();
		if(ui.update_mode && (status.empty() || status == "FoxPlay is ready"))
			status = "Updating FoxPlay";
		bool waiting = status.rfind("Close FoxPlay", 0) == 0;
		Font(g_font_strong, 22);
		CenteredText(dl, g_font_strong, 22, cx, y, Col(waiting ? t.warn : t.text), status.empty() ? "Getting ready" : status.c_str());
		PopFont();
		y += S(48);
		float pw = S(420);
		ProgressBar(dl, ImVec2(cx - pw / 2, y), ImVec2(cx + pw / 2, y + S(10)), ui.shown_progress);
		y += S(24);
		char pct[16];
		snprintf(pct, sizeof(pct), "%d%%", (int)std::lround(ui.shown_progress * 100));
		CenteredText(dl, g_font_ui, 13, cx, y, Col(t.text_dim), waiting ? "FoxPlay is open. Close it and setup continues by itself." : pct);
		break;
	}
	case Screen::Done:
	{
		ImVec2 c(cx, S(150));
		SuccessBadge(dl, c, S(50), st, ui.uninstall);
		float y = c.y + S(84) + lift;
		Wordmark(dl, cx, y, ui.uninstall ? "FoxPlay is removed" : ui.update_mode ? "FoxPlay is updated" : "FoxPlay is ready", 34);
		y += S(54);
		std::string sub = ui.update_mode ? "Version " + setup::PayloadVersion() + ". Starting FoxPlay..." : "";
		CenteredText(dl, g_font_ui, 15, cx, y, Col(t.text_dim),
			ui.uninstall ? "Everything is gone. Thanks for playing." : ui.update_mode ? sub.c_str() : "Find it in the Start menu any time.");
		if(ui.update_mode && st > 2.2f)
		{
			ui.launch_after = true;
			ui.quit = true;
		}
		y += S(50);
		if(ui.update_mode)
		{
			// no buttons: FoxPlay starts by itself; a short bar shows it's on its way
			float pw = S(220), k = Clamp01((st - 0.3f) / 1.9f);
			ProgressBar(dl, ImVec2(cx - pw / 2, y + S(18)), ImVec2(cx + pw / 2, y + S(24)), k);
			if(enter)
			{
				ui.launch_after = true;
				ui.quit = true;
			}
		}
		else if(ui.uninstall)
		{
			ImGui::SetCursorScreenPos(ImVec2(cx - bw / 2, y));
			if(BigButton("##close2", nullptr, "Close", ImVec2(bw, bh), true) || enter || esc)
				ui.quit = true;
		}
		else
		{
			float gap = S(14), w2 = S(200);
			ImGui::SetCursorScreenPos(ImVec2(cx - w2 - gap / 2, y));
			if(BigButton("##closeb", nullptr, "Close", ImVec2(w2, bh), false) || esc)
				ui.quit = true;
			ImGui::SetCursorScreenPos(ImVec2(cx + gap / 2, y));
			if(BigButton("##play", "\xEE\x9D\xA8", "Start FoxPlay", ImVec2(w2, bh), true) || enter)
			{
				ui.launch_after = true;
				ui.quit = true;
			}
		}
		break;
	}
	case Screen::Error:
	{
		ImVec2 c(cx, S(140) + lift);
		RadialGlow(dl, c, S(120), ImVec4(t.warn.x, t.warn.y, t.warn.z, 0.22f));
		dl->AddCircleFilled(c, S(44), Col(t.warn, 0.16f), 64);
		dl->AddCircle(c, S(44), Col(t.warn, 0.6f), 64, S(2));
		Font(g_font_ui, 40);
		ImVec2 is = TextSize(g_font_ui, 40, ICON_WARN);
		dl->AddText(g_font_ui, S(40), ImVec2(std::floor(c.x - is.x / 2), std::floor(c.y - is.y / 2 - S(4))), Col(t.warn), ICON_WARN);
		PopFont();
		float y = c.y + S(66);
		CenteredText(dl, g_font_strong, 24, cx, y, Col(t.text), "That didn't fully work");
		y += S(44);
		std::string e = ui.job.Error();
		float ww = S(520);
		ImGui::SetCursorScreenPos(ImVec2(cx - ww / 2, y));
		ImGui::PushTextWrapPos(cx + ww / 2);
		Font(g_font_ui, 14.5f);
		ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
		ImGui::TextWrapped("%s", e.c_str());
		ImGui::PopStyleColor();
		PopFont();
		ImGui::PopTextWrapPos();
		y = ds.y - S(100);
		ImGui::SetCursorScreenPos(ImVec2(cx - bw / 2, y));
		if(BigButton("##close3", nullptr, "Close", ImVec2(bw, bh), true) || enter || esc)
			ui.quit = true;
		break;
	}
	}
	ImGui::PopStyleVar();
	(void)ICON_CHECK;
	ImGui::End();
}

} // namespace fp

// ---------------------------------------------------------------- entry

static bool HasArg(int argc, wchar_t **argv, const wchar_t *a)
{
	for(int i = 1; i < argc; i++)
		if(!wcscmp(argv[i], a))
			return true;
	return false;
}

static int RunQuiet(bool uninstall, bool desktop)
{
	setup::Job job;
	if(uninstall)
		job.Uninstall();
	else
		job.Install(desktop);
	while(!job.Done())
		Sleep(50);
	return job.Failed() ? 1 : 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
	using namespace fp;
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	bool quiet = HasArg(argc, argv, L"--quiet");
	bool uninstall = HasArg(argc, argv, L"--uninstall") || !setup::HasPayload();
	bool update_mode = !uninstall && HasArg(argc, argv, L"--update");

	// only one setup at a time
	HANDLE single = CreateMutexW(nullptr, TRUE, L"FoxPlay.Setup");
	if(GetLastError() == ERROR_ALREADY_EXISTS && !HasArg(argc, argv, L"--from-temp"))
	{
		HWND w = FindWindowW(L"FoxPlaySetup", nullptr);
		if(w)
			SetForegroundWindow(w);
		return 0;
	}

	if(uninstall)
	{
		// the uninstaller lives inside the folder it removes: continue from a temp copy
		if(setup::RelaunchFromTemp(argc, argv))
			return 0;
		for(int i = 1; i + 1 < argc; i++)
			if(!wcscmp(argv[i], L"--wait"))
			{
				HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)_wtoi(argv[i + 1]));
				if(p)
				{
					WaitForSingleObject(p, 10000);
					CloseHandle(p);
				}
			}
	}
	if(update_mode)
	{
		// FoxPlay started us and is closing: give it a moment so the window doesn't open on "Close FoxPlay"
		for(int i = 1; i + 1 < argc; i++)
			if(!wcscmp(argv[i], L"--wait"))
			{
				HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)_wtoi(argv[i + 1]));
				if(p)
				{
					WaitForSingleObject(p, 15000);
					CloseHandle(p);
				}
			}
	}
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	if(quiet)
	{
		int rc = RunQuiet(uninstall, HasArg(argc, argv, L"--desktop"));
		if(uninstall)
			setup::ScheduleSelfDelete();
		if(single)
			CloseHandle(single);
		return rc;
	}

	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	RefreshTheme();
	WNDCLASSEXW wc = { sizeof(wc) };
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = inst;
	wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
	wc.hIconSm = wc.hIcon;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = L"FoxPlaySetup";
	RegisterClassExW(&wc);

	// centre on the monitor under the mouse, sized for its DPI
	POINT mp;
	GetCursorPos(&mp);
	HMONITOR mon = MonitorFromPoint(mp, MONITOR_DEFAULTTOPRIMARY);
	MONITORINFO mi = { sizeof(mi) };
	GetMonitorInfoW(mon, &mi);
	UINT dpi = 96;
	{
		typedef HRESULT(WINAPI * GetDpiForMonitor_t)(HMONITOR, int, UINT *, UINT *);
		HMODULE sh = LoadLibraryW(L"shcore.dll");
		auto fn = sh ? (GetDpiForMonitor_t)(void *)GetProcAddress(sh, "GetDpiForMonitor") : nullptr;
		UINT dx = 96, dy = 96;
		if(fn && SUCCEEDED(fn(mon, 0, &dx, &dy)))
			dpi = dx;
	}
	g_scale = dpi / 96.0f;
	int w = (int)(760 * g_scale), h = (int)(540 * g_scale);
	RECT wa = mi.rcWork;
	int x = wa.left + (wa.right - wa.left - w) / 2, y = wa.top + (wa.bottom - wa.top - h) / 2;
	g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, uninstall ? L"Uninstall FoxPlay" : L"FoxPlay Setup",
		WS_POPUP | WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, x, y, w, h, nullptr, nullptr, inst, nullptr);
	// Windows 11: rounded corners + shadow + dark frame on a borderless window
	DWORD corner = 2;   // DWMWCP_ROUND
	DwmSetWindowAttribute(g_hwnd, 33, &corner, sizeof(corner));
	BOOL dark = CurrentTheme().dark;
	DwmSetWindowAttribute(g_hwnd, 20, &dark, sizeof(dark));
	MARGINS m = { 0, 0, 0, 1 };
	DwmExtendFrameIntoClientArea(g_hwnd, &m);
	SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
	if(!InitD3D(g_hwnd))
	{
		MessageBoxW(nullptr, L"FoxPlay Setup couldn't start its graphics.", L"FoxPlay Setup", MB_ICONERROR);
		return 1;
	}

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	LoadFonts();
	ApplyImGuiStyle(g_scale);
	ImGui_ImplWin32_Init(g_hwnd);
	ImGui_ImplDX11_Init(g_dev, g_ctx);
	LoadUiImages(g_dev);

	Ui ui;
	ui.uninstall = uninstall;
	ui.installed = setup::InstalledVersion();
	ui.Go(Screen::Welcome);
	if(update_mode)
	{
		// keep the user's choice: a desktop shortcut stays only if there is one now
		ui.update_mode = true;
		ui.desktop = GetFileAttributesW(setup::GetPaths().desktop.c_str()) != INVALID_FILE_ATTRIBUTES;
		ui.job.Install(ui.desktop);
		g_busy = true;
		ui.Go(Screen::Working);
	}

	auto frame = [&] {
		ImGui_ImplDX11_NewFrame();
		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();
		DrawUi(ui);
		ImGui::Render();
		const Theme &t = CurrentTheme();
		float clear[4] = { t.bg.x, t.bg.y, t.bg.z, 1 };
		g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
		g_ctx->ClearRenderTargetView(g_rtv, clear);
		ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		g_swap->Present(1, 0);
	};
	frame();
	ShowWindow(g_hwnd, SW_SHOW);
	SetForegroundWindow(g_hwnd);

	bool running = true;
	while(running)
	{
		MSG msg;
		while(PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
		{
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
			if(msg.message == WM_QUIT)
				running = false;
		}
		if(!running)
			break;
		if(IsIconic(g_hwnd))
		{
			Sleep(50);
			continue;
		}
		if(RefreshTheme())
			ApplyImGuiStyle(g_scale);
		frame();
		if(ui.quit)
			DestroyWindow(g_hwnd);
	}
	// test hook for the release script: dump the last frame is not needed; just clean up
	ImGui_ImplDX11_Shutdown();
	ImGui_ImplWin32_Shutdown();
	ImGui::DestroyContext();
	FreeUiImages();
	if(ui.launch_after)
		setup::LaunchApp();
	if(uninstall || update_mode)
		setup::ScheduleSelfDelete();
	if(single)
		CloseHandle(single);
	return 0;
}
