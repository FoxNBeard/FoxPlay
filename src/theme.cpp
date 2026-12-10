#include "theme.h"

#include <windows.h>

namespace fp {

static Theme g_theme;

static DWORD ReadDword(const wchar_t *key, const wchar_t *name, DWORD def)
{
	DWORD v = def, size = sizeof(v);
	if(RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS)
		return def;
	return v;
}

static ImVec4 Rgb(int r, int g, int b) { return ImVec4(r / 255.f, g / 255.f, b / 255.f, 1); }

static void Build(bool dark, DWORD abgr)
{
	Theme &t = g_theme;
	t.dark = dark;
	ImVec4 a = Rgb(abgr & 0xFF, (abgr >> 8) & 0xFF, (abgr >> 16) & 0xFF);
	// Windows' own UI uses a lighter accent shade on dark backgrounds and a darker one on light
	auto mix = [](ImVec4 c, ImVec4 to, float k) {
		return ImVec4(c.x + (to.x - c.x) * k, c.y + (to.y - c.y) * k, c.z + (to.z - c.z) * k, 1);
	};
	(void)a;
	(void)mix;
	// FoxPlay brand: fox orange -> hot pink, over violet / blue light fields
	t.accent = dark ? Rgb(255, 112, 52) : Rgb(234, 88, 24);
	t.accent2 = dark ? Rgb(255, 54, 125) : Rgb(219, 39, 119);
	t.accent_text = ImVec4(1, 1, 1, 1);
	t.glow_a = Rgb(124, 58, 237);   // violet
	t.glow_b = Rgb(37, 99, 235);    // blue
	t.glow_c = Rgb(255, 106, 43);   // orange
	if(dark)
	{
		t.bg = Rgb(9, 9, 15);
		t.surface = Rgb(24, 24, 34);
		t.surface2 = Rgb(40, 40, 54);
		t.text = Rgb(242, 242, 245);
		t.text_dim = Rgb(160, 160, 170);
		t.border = Rgb(58, 58, 78);
	}
	else
	{
		t.bg = Rgb(243, 243, 246);
		t.surface = Rgb(255, 255, 255);
		t.surface2 = Rgb(234, 234, 238);
		t.text = Rgb(26, 26, 30);
		t.text_dim = Rgb(96, 96, 106);
		t.border = Rgb(214, 214, 222);
	}
	t.good = dark ? Rgb(52, 211, 153) : Rgb(5, 150, 105);
	t.warn = dark ? Rgb(251, 191, 36) : Rgb(180, 83, 9);
	t.bad = dark ? Rgb(255, 153, 164) : Rgb(196, 43, 28);
}

const Theme &CurrentTheme() { return g_theme; }

bool RefreshTheme()
{
	static DWORD last_light = 0xFFFFFFFF, last_accent = 0;
	DWORD light = ReadDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 0);
	DWORD accent = ReadDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFD47800);
	if(light == last_light && accent == last_accent)
		return false;
	last_light = light;
	last_accent = accent;
	Build(light == 0, accent);
	return true;
}

void ApplyImGuiStyle(float scale)
{
	const Theme &t = g_theme;
	ImGuiStyle &s = ImGui::GetStyle();
	s = ImGuiStyle();
	s.WindowRounding = 0;
	s.ChildRounding = 8;
	s.FrameRounding = 6;
	s.PopupRounding = 8;
	s.GrabRounding = 6;
	s.TabRounding = 6;
	s.ScrollbarRounding = 6;
	s.WindowBorderSize = 0;
	s.ChildBorderSize = 1;
	s.FrameBorderSize = 1;
	s.PopupBorderSize = 1;
	s.FramePadding = ImVec2(12, 7);
	s.ItemSpacing = ImVec2(10, 10);
	s.WindowPadding = ImVec2(0, 0);
	s.ScrollbarSize = 10;
	s.GrabMinSize = 14;
	s.ScaleAllSizes(scale);
	ImVec4 *c = s.Colors;
	auto A = [](ImVec4 v, float a) { v.w = a; return v; };
	c[ImGuiCol_Text] = t.text;
	c[ImGuiCol_TextDisabled] = t.text_dim;
	c[ImGuiCol_WindowBg] = t.bg;
	c[ImGuiCol_ChildBg] = t.surface;
	c[ImGuiCol_PopupBg] = t.surface;
	c[ImGuiCol_Border] = t.border;
	c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_FrameBg] = t.surface2;
	c[ImGuiCol_FrameBgHovered] = A(t.accent, 0.18f);
	c[ImGuiCol_FrameBgActive] = A(t.accent, 0.28f);
	c[ImGuiCol_Button] = t.surface2;
	c[ImGuiCol_ButtonHovered] = A(t.accent, 0.25f);
	c[ImGuiCol_ButtonActive] = A(t.accent, 0.40f);
	c[ImGuiCol_Header] = A(t.accent, 0.20f);
	c[ImGuiCol_HeaderHovered] = A(t.accent, 0.28f);
	c[ImGuiCol_HeaderActive] = A(t.accent, 0.38f);
	c[ImGuiCol_CheckMark] = t.accent;
	c[ImGuiCol_SliderGrab] = t.accent;
	c[ImGuiCol_SliderGrabActive] = t.accent;
	c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_ScrollbarGrab] = A(t.text_dim, 0.35f);
	c[ImGuiCol_ScrollbarGrabHovered] = A(t.text_dim, 0.55f);
	c[ImGuiCol_ScrollbarGrabActive] = A(t.text_dim, 0.7f);
	c[ImGuiCol_Separator] = t.border;
	c[ImGuiCol_NavCursor] = t.accent;
	c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
	c[ImGuiCol_TextSelectedBg] = A(t.accent, 0.35f);
}

} // namespace fp
