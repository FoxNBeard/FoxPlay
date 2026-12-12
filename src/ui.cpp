// FoxPlay UI: home (one big Play button), settings, pairing, and the in-stream overlay/menu.
// Drawn with Dear ImGui into the same swapchain as the video (no extra window over the game).
#include "app.h"
#include "applog.h"
#include "settings.h"
#include "textures.h"
#include "theme.h"

#include <imgui_internal.h>

#include <shellapi.h>

#include <unordered_map>
#include <vector>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace fp {

// Segoe Fluent Icons code points
static const char *ICON_PLAY = "\xEE\x9D\xA8";      // E768
static const char *ICON_SETTINGS = "\xEE\x9C\x93";  // E713
static const char *ICON_BACK = "\xEE\x9C\xAB";      // E72B
static const char *ICON_GAME = "\xEE\x9F\xBC";      // E7FC
static const char *ICON_VIDEO = "\xEE\x9C\x94";     // E714
static const char *ICON_POWER = "\xEE\x9F\xA8";     // E7E8
static const char *ICON_CLOSE = "\xEE\x9C\x91";     // E711
static const char *ICON_INFO = "\xEE\xA5\x86";      // E946
static const char *ICON_WARN = "\xEE\x9E\xBA";      // E7BA
static const char *ICON_FULLSCREEN = "\xEE\x9D\x80"; // E740
static const char *ICON_WINDOWED = "\xEE\x9C\xBF";   // E73F
static const char *ICON_STATS = "\xEE\xA7\x99";      // E9D9

static float UiKitScale() { return TheApp().ui_scale; }
static ImFont *UiKitFont(bool strong) { return strong ? TheApp().fonts.strong : TheApp().fonts.ui; }
#include "uikit.inl"

// Segmented choice with a selection pill that slides between options. The whole row is one control:
// clicking anywhere switches to the next option (clicking a specific option picks it). Gamepad A / Enter too.
static bool Segmented(const char *label, int *value, const char *const *items, int count, const char *help = nullptr)
{
	const Theme &t = CurrentTheme();
	App &app = TheApp();
	ImGui::PushID(label);
	ImVec2 p = ImGui::GetCursorScreenPos();
	float w = ImGui::GetContentRegionAvail().x;
	float h = S(help ? 54 : 42);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	float seg_w = 0;
	for(int i = 0; i < count; i++)
		seg_w = std::max(seg_w, TextSize(app.fonts.ui, 14, items[i]).x + S(30));
	float total = seg_w * count;
	float bh = S(32);
	ImVec2 sp(p.x + w - total - S(4), p.y + (h - bh) / 2);

	bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, h));
	ImGuiID gid = ImGui::GetItemID();
	bool hov = ImGui::IsItemHovered();
	ImVec2 mp = ImGui::GetIO().MousePos;
	int over = -1;
	if(hov && mp.y >= sp.y && mp.y <= sp.y + bh && mp.x >= sp.x && mp.x < sp.x + total)
		over = std::clamp((int)((mp.x - sp.x) / seg_w), 0, count - 1);
	bool changed = false;
	if(clicked)
	{
		int next = (over >= 0 && over != *value) ? over : (*value + 1) % count;
		changed = next != *value;
		*value = next;
	}
	RowHover(dl, p, ImVec2(p.x + w, p.y + h), gid, hov);
	RowLabel(dl, p, h, label, help);
	dl->AddRectFilled(sp, ImVec2(sp.x + total, sp.y + bh), Col(t.surface2), bh / 2);
	float pr = Anim(gid ^ 0x9E37, ImGui::IsItemActive() ? 1.0f : 0.0f, 30);
	float pos = Anim(gid, (float)*value, 16);
	// preview: the option a click would pick glows faintly
	int preview = hov ? ((over >= 0 && over != *value) ? over : (*value + 1) % count) : -1;
	for(int i = 0; i < count; i++)
	{
		float hv = Anim(gid + 7 + (ImGuiID)i, preview == i ? 1.0f : 0.0f, 18);
		if(hv > 0.01f)
		{
			ImVec2 a2(sp.x + seg_w * i + S(3), sp.y + S(3)), b2(sp.x + seg_w * (i + 1) - S(3), sp.y + bh - S(3));
			dl->AddRectFilled(a2, b2, Col(t.accent, 0.16f * hv), (b2.y - a2.y) / 2);
		}
	}
	// sliding pill (stretches a little in the direction of travel, squeezes on press)
	float travel = std::fabs(pos - (float)*value);
	float grow = S(6) * Clamp01(travel * 2) * (1 - Clamp01(travel * 2 - 1));
	ImVec2 pa(sp.x + seg_w * pos + S(3) - grow * 0.5f + S(2) * pr, sp.y + S(3) + S(1) * pr);
	ImVec2 pb(sp.x + seg_w * (pos + 1) - S(3) + grow * 0.5f - S(2) * pr, sp.y + bh - S(3) - S(1) * pr);
	GradientRect(dl, pa, pb, (pb.y - pa.y) / 2, t.accent, t.accent2);
	FocusRing(dl, sp, ImVec2(sp.x + total, sp.y + bh), bh / 2, gid);
	for(int i = 0; i < count; i++)
	{
		float sel = Clamp01(1 - std::fabs(pos - i));
		ImVec2 a2(sp.x + seg_w * i, sp.y), b2(sp.x + seg_w * (i + 1), sp.y + bh);
		ImVec2 ts = TextSize(app.fonts.ui, 14, items[i]);
		dl->AddText(app.fonts.ui, S(14), ImVec2(std::floor((a2.x + b2.x - ts.x) / 2), std::floor((a2.y + b2.y - ts.y) / 2)),
			Col(Mix(t.text, t.accent_text, sel)), items[i]);
	}
	ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + ImGui::GetStyle().ItemSpacing.y));
	ImGui::Dummy(ImVec2(0, 0));
	ImGui::PopID();
	return changed;
}

// Custom slider: accent fill, thumb that grows on hover and glows while dragged; arrows / D-pad step it
static bool SliderRow(const char *label, const char *help, float *v, float lo, float hi, const char *fmt, float step = 0)
{
	const Theme &t = CurrentTheme();
	App &app = TheApp();
	ImGui::PushID(label);
	ImVec2 p = ImGui::GetCursorScreenPos();
	float w = ImGui::GetContentRegionAvail().x;
	float h = S(help ? 54 : 42);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	RowLabel(dl, p, h, label, help);
	float vw = S(70), sw = S(220);
	float x0 = p.x + w - vw - sw, x1 = x0 + sw;
	float cy = p.y + h / 2;
	ImGui::SetCursorScreenPos(ImVec2(x0 - S(10), cy - S(14)));
	ImGui::InvisibleButton("##sl", ImVec2(sw + S(20), S(28)));
	ImGuiID gid = ImGui::GetItemID();
	bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
	bool changed = false;
	float old = *v;
	if(act)
		*v = lo + Clamp01((ImGui::GetIO().MousePos.x - x0) / sw) * (hi - lo);
	if(ImGui::IsItemFocused())
	{
		float st = step > 0 ? step : (hi - lo) / 20.0f;
		if(ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft))
			*v = std::max(lo, *v - st);
		if(ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight))
			*v = std::min(hi, *v + st);
	}
	changed = *v != old;
	float tv = Clamp01((*v - lo) / (hi - lo));
	float shown = act ? tv : Anim(gid, tv, 22);
	if(act)
		g_anim[gid] = tv;
	float hv = Anim(gid ^ 0x1234, hov || act ? 1.0f : 0.0f, 20);
	float dr = Anim(gid ^ 0x9E37, act ? 1.0f : 0.0f, 24);
	float th = S(4);
	dl->AddRectFilled(ImVec2(x0, cy - th / 2), ImVec2(x1, cy + th / 2), Col(t.surface2), th);
	float fx = x0 + sw * shown;
	if(fx > x0 + 1)
		GradientRect(dl, ImVec2(x0, cy - th / 2), ImVec2(fx, cy + th / 2), th, t.accent, t.accent2);
	if(dr > 0.01f)
		dl->AddCircleFilled(ImVec2(fx, cy), S(14) * dr, Col(t.accent, 0.22f * dr));
	float kr = S(7) + S(2) * hv;
	dl->AddCircleFilled(ImVec2(fx, cy + S(1)), kr + S(1), IM_COL32(0, 0, 0, 50));
	dl->AddCircleFilled(ImVec2(fx, cy), kr, Col(t.dark ? t.text : t.surface));
	dl->AddCircleFilled(ImVec2(fx, cy), kr - S(3.5f) + S(1) * dr, Col(t.accent));
	FocusRing(dl, ImVec2(x0 - S(6), cy - S(12)), ImVec2(x1 + S(6), cy + S(12)), S(12), gid);
	char buf[32];
	snprintf(buf, sizeof(buf), fmt, *v);
	ImVec2 ts = TextSize(app.fonts.ui, 14, buf);
	dl->AddText(app.fonts.ui, S(14), ImVec2(p.x + w - ts.x - S(4), cy - ts.y / 2), Col(Mix(t.text_dim, t.text, hv)), buf);
	ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + ImGui::GetStyle().ItemSpacing.y));
	ImGui::Dummy(ImVec2(0, 0));
	ImGui::PopID();
	return changed;
}

static void SectionTitle(const char *text)
{
	ImGui::Dummy(ImVec2(0, S(10)));
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + S(4));
	Font(TheApp().fonts.strong, 14);
	ImGui::PushStyleColor(ImGuiCol_Text, CurrentTheme().text_dim);
	ImGui::TextUnformatted(text);
	ImGui::PopStyleColor();
	PopFont();
}

static void BeginCard(const char *id, float height = 0)
{
	const Theme &t = CurrentTheme();
	ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(t.surface.x, t.surface.y, t.surface.z, t.dark ? 0.72f : 0.85f));
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, t.dark ? 0.08f : 0.5f));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(20), S(10)));
	ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, S(12));
	ImGui::BeginChild(id, ImVec2(0, height), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
		(height == 0 ? ImGuiChildFlags_AutoResizeY : 0));
}

static void EndCard()
{
	ImGui::EndChild();
	ImGui::PopStyleVar(2);
	ImGui::PopStyleColor(2);
}

// Toast: slides up and fades in, fades out at the end
// ---------------------------------------------------------------- controller status

static const char *ICON_USB = "\xEE\xA2\x8E";    // E88E
static const char *ICON_BT = "\xEE\x9C\x82";     // E702
static const char *ICON_BOLT = "\xEE\xA5\x85";   // E945

// Input light: 1 right after a press / stick push / touch, fading out over 0.4 s
static float InputGlow(const Gamepads::Status &s)
{
	if(s.last_input_ms < 0)
		return 0;
	return Clamp01(1.0f - (float)(NowMs() - s.last_input_ms) / 400.0f);
}

static bool Charging(const Gamepads::Status &s)
{
	return s.power == SDL_POWERSTATE_CHARGING || s.power == SDL_POWERSTATE_CHARGED;
}

static std::string BatteryText(const Gamepads::Status &s)
{
	if(s.power == SDL_POWERSTATE_CHARGED)
		return "Full";
	if(s.battery >= 0)
		return std::to_string(s.battery) + "%";
	return "";
}

// Battery outline with a nub; fill follows the level (brand gradient, amber at 30%, red at 15%),
// a light sweep runs through it while charging
static void DrawBattery(ImDrawList *dl, ImVec2 p, float w, float h, const Gamepads::Status &s, float alpha)
{
	const Theme &t = CurrentTheme();
	float r = std::floor(h * 0.3f);
	ImVec2 b(p.x + w, p.y + h);
	dl->AddRect(p, b, Col(t.text, 0.55f * alpha), r, 0, S(1.2f));
	dl->AddRectFilled(ImVec2(b.x + S(1), p.y + h * 0.3f), ImVec2(b.x + S(3), b.y - h * 0.3f), Col(t.text, 0.55f * alpha), S(1));
	int pct = s.power == SDL_POWERSTATE_CHARGED ? 100 : s.battery;
	if(pct < 0)
		return;
	float in = S(2);
	ImVec2 fa(p.x + in, p.y + in), fb(p.x + in + (w - in * 2) * Clamp01(pct / 100.0f), b.y - in);
	if(fb.x - fa.x < S(1.5f))
		fb.x = fa.x + S(1.5f);
	bool chg = Charging(s);
	if(pct <= 15 && !chg)
		dl->AddRectFilled(fa, fb, Col(t.bad, alpha), std::max(0.0f, r - in));
	else if(pct <= 30 && !chg)
		dl->AddRectFilled(fa, fb, Col(t.warn, alpha), std::max(0.0f, r - in));
	else
	{
		// healthy: green (the brand orange-pink would read as "low battery" here)
		ImVec4 g2(std::min(1.0f, t.good.x * 1.25f), std::min(1.0f, t.good.y * 1.1f), std::min(1.0f, t.good.z * 1.1f), 1);
		GradientRect(dl, fa, fb, std::max(0.0f, r - in), t.good, g2, alpha);
	}
	if(s.power == SDL_POWERSTATE_CHARGING)
	{
		float k = std::fmod((float)ImGui::GetTime() * 0.8f, 1.0f);
		float sx = fa.x + (fb.x - fa.x + S(10)) * k - S(5);
		dl->PushClipRect(fa, fb, true);
		dl->AddRectFilledMultiColor(ImVec2(sx - S(5), fa.y), ImVec2(sx + S(5), fb.y), Col(ImVec4(1, 1, 1, 0)),
			Col(ImVec4(1, 1, 1, 0.55f * alpha)), Col(ImVec4(1, 1, 1, 0.55f * alpha)), Col(ImVec4(1, 1, 1, 0)));
		dl->PopClipRect();
	}
}

// Controller icon that lights up in the brand colour on input (shows presses reach FoxPlay)
static void DrawPadIcon(ImDrawList *dl, ImVec2 c, float size, const Gamepads::Status *s, float alpha)
{
	const Theme &t = CurrentTheme();
	App &app = TheApp();
	float g = s ? InputGlow(*s) : 0;
	if(g > 0.01f)
		RadialGlow(dl, c, S(size) * 1.5f, ImVec4(t.accent2.x, t.accent2.y, t.accent2.z, 0.5f * g * alpha));
	ImVec2 is = TextSize(app.fonts.ui, size, ICON_GAME);
	ImVec4 col = !s ? t.warn : Mix(t.text_dim, t.accent, g);
	dl->AddText(app.fonts.ui, S(size), Snap(ImVec2(c.x - is.x / 2, c.y - is.y / 2 - S(1))), Col(col, alpha), ICON_GAME);
}

// Glass chip: [input light + icon] name  [USB/Bluetooth]  [battery] 82% [bolt]. Returns the width; draws if dl.
static float PadChip(ImDrawList *dl, ImVec2 p, float h, const Gamepads::Status *s, float alpha)
{
	const Theme &t = CurrentTheme();
	App &app = TheApp();
	std::string name = s ? s->name : "No controller";
	std::string bat = s ? BatteryText(*s) : "";
	bool has_bat = s && (s->battery >= 0 || s->power == SDL_POWERSTATE_CHARGED);
	bool chg = s && s->power == SDL_POWERSTATE_CHARGING;
	const char *conn = s ? (s->wired ? ICON_USB : ICON_BT) : nullptr;
	float x = S(12);
	float icon_x = x + S(8);
	x += S(16) + S(8);
	ImVec2 ns = TextSize(app.fonts.ui, 13, name.c_str());
	float name_x = x;
	x += ns.x;
	float conn_x = 0, bat_x = 0, pct_x = 0, bolt_x = 0;
	if(conn)
	{
		x += S(10);
		conn_x = x;
		x += TextSize(app.fonts.ui, 12, conn).x;
	}
	if(has_bat)
	{
		x += S(12);
		bat_x = x;
		x += S(22) + S(3) + S(6);
		pct_x = x;
		x += TextSize(app.fonts.strong, 12.5f, bat.c_str()).x;
	}
	if(chg)
	{
		x += S(3);
		bolt_x = x;
		x += TextSize(app.fonts.ui, 12, ICON_BOLT).x;
	}
	x += S(14);
	if(!dl)
		return x;
	ImVec2 a = p, b(p.x + x, p.y + h);
	dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, t.dark ? 0.05f : 0.5f), alpha), h / 2);
	dl->AddRect(a, b, Col(ImVec4(1, 1, 1, t.dark ? 0.10f : 0.7f), alpha), h / 2, 0, S(1));
	float cy = p.y + h / 2;
	DrawPadIcon(dl, ImVec2(p.x + icon_x, cy), 14, s, alpha);
	dl->AddText(app.fonts.ui, S(13), Snap(ImVec2(p.x + name_x, cy - ns.y / 2)), Col(s ? t.text : t.text_dim, alpha), name.c_str());
	if(conn)
	{
		ImVec2 cs = TextSize(app.fonts.ui, 12, conn);
		dl->AddText(app.fonts.ui, S(12), Snap(ImVec2(p.x + conn_x, cy - cs.y / 2 - S(1))), Col(t.text_dim, alpha), conn);
	}
	if(has_bat)
	{
		DrawBattery(dl, ImVec2(p.x + bat_x, std::floor(cy - S(5.5f))), S(22), S(11), *s, alpha);
		ImVec2 bs = TextSize(app.fonts.strong, 12.5f, bat.c_str());
		ImVec4 bc = (!Charging(*s) && s->battery >= 0 && s->battery <= 15) ? t.bad : t.text_dim;
		dl->AddText(app.fonts.strong, S(12.5f), Snap(ImVec2(p.x + pct_x, cy - bs.y / 2)), Col(bc, alpha), bat.c_str());
	}
	if(chg)
	{
		ImVec2 bs = TextSize(app.fonts.ui, 12, ICON_BOLT);
		dl->AddText(app.fonts.ui, S(12), Snap(ImVec2(p.x + bolt_x, cy - bs.y / 2 - S(1))), Col(t.warn, alpha), ICON_BOLT);
	}
	return x;
}

// Menu card row: icon, name, "USB · Charging", big battery on the right
static void PadRow(ImDrawList *dl, ImVec2 a, float w, const Gamepads::Status *s, float alpha)
{
	const Theme &t = CurrentTheme();
	App &app = TheApp();
	float h = S(52);
	ImVec2 b(a.x + w, a.y + h);
	dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, 0.045f), alpha), S(12));
	dl->AddRect(a, b, Col(ImVec4(1, 1, 1, 0.09f), alpha), S(12), 0, S(1));
	float cy = a.y + h / 2;
	DrawPadIcon(dl, ImVec2(a.x + S(26), cy), 20, s, alpha);
	std::string name = s ? s->name : "No controller connected";
	std::string sub;
	if(!s)
		sub = "Connect one by USB or Bluetooth";
	else
	{
		sub = s->wired ? "USB" : "Bluetooth";
		if(s->power == SDL_POWERSTATE_CHARGING)
			sub += "  \xC2\xB7  Charging";
		else if(s->power == SDL_POWERSTATE_CHARGED)
			sub += "  \xC2\xB7  Fully charged";
		else if(s->battery >= 0 && s->battery <= 15)
			sub += "  \xC2\xB7  Battery low, plug it in";
		else if(s->power == SDL_POWERSTATE_ON_BATTERY)
			sub += "  \xC2\xB7  On battery";
	}
	dl->AddText(app.fonts.strong, S(14.5f), Snap(ImVec2(a.x + S(50), cy - S(17))), Col(t.text, alpha), name.c_str());
	dl->AddText(app.fonts.ui, S(12.5f), Snap(ImVec2(a.x + S(50), cy + S(2))), Col(t.text_dim, alpha), sub.c_str());
	if(s && (s->battery >= 0 || s->power == SDL_POWERSTATE_CHARGED))
	{
		std::string bat = BatteryText(*s);
		ImVec2 bs = TextSize(app.fonts.strong, 14, bat.c_str());
		float rx = b.x - S(16) - bs.x;
		ImVec4 bc = (!Charging(*s) && s->battery <= 15) ? t.bad : t.text;
		dl->AddText(app.fonts.strong, S(14), Snap(ImVec2(rx, cy - bs.y / 2)), Col(bc, alpha), bat.c_str());
		DrawBattery(dl, ImVec2(rx - S(10) - S(30) - S(3), std::floor(cy - S(7))), S(30), S(14), *s, alpha);
	}
}

static void DrawToast(App &app)
{
	double now = NowMs();
	if(app.toast.empty() || now > app.toast_until)
		return;
	const Theme &t = CurrentTheme();
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	ImVec2 ds = ImGui::GetIO().DisplaySize;
	float maxw = std::min(ds.x - S(80), S(720));
	std::string text = std::string(app.toast_error ? ICON_WARN : ICON_INFO) + "   " + app.toast;
	ImVec2 ts = app.fonts.ui->CalcTextSizeA(S(15), FLT_MAX, maxw, text.c_str());
	float w = ts.x + S(44), h = ts.y + S(26);
	float in = EaseOut((float)((now - app.toast_start) / 320.0));
	float out = (float)std::min(1.0, (app.toast_until - now) / 350.0);
	float fade = in * out;
	float rise = (1 - in) * S(18);
	ImVec2 a(std::floor((ds.x - w) / 2), ds.y - h - S(app.screen == Screen::Streaming ? 28 : 100) + rise);
	ImVec2 b(a.x + w, a.y + h);
	if(app.screen != Screen::Streaming)
		SoftShadow(dl, a, b, h / 2, ImVec4(0, 0, 0, 0.30f * fade), S(16), S(5));
	dl->AddRectFilled(a, b, Col(t.surface, 0.98f * fade), h / 2);
	dl->AddRect(a, b, Col(app.toast_error ? t.bad : t.border, fade), h / 2, 0, S(1));
	dl->AddText(app.fonts.ui, S(15), ImVec2(a.x + S(22), a.y + S(13)), Col(app.toast_error ? t.bad : t.text, fade), text.c_str(), nullptr, maxw);
}

static const char *StateText(HostState s)
{
	switch(s)
	{
		case HostState::Ready: return "Ready";
		case HostState::Standby: return "Rest mode: Play wakes it up";
		default: return "Unknown state";
	}
}

static std::string ProfileSummary(const StreamOpts &s)
{
	char b[160];
	snprintf(b, sizeof(b), "%dp  \xC2\xB7  %d fps  \xC2\xB7  %s%s  \xC2\xB7  %d Mbps  \xC2\xB7  %s", s.resolution, s.fps,
		s.h265 ? "H.265" : "H.264", s.h265 && s.hdr ? " (HDR auto)" : "", s.bitrate_kbps / 1000,
		s.present == PresentMode::LowestLatency ? "Lowest latency" : "VSync");
	return b;
}

// ---------------------------------------------------------------- home

static float g_slide = 0;   // screen-transition offset (px), set by DrawUI

static void DrawHome(App &app)
{
	const Theme &t = CurrentTheme();
	ImGuiIO &io = ImGui::GetIO();
	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImVec2 ds = io.DisplaySize;
	double now = NowMs();
	float time = (float)ImGui::GetTime();
	float cx = std::floor(ds.x / 2);

	// top bar: logo + wordmark, settings
	LogoMark(dl, ImVec2(S(24), S(16)), S(38));
	{
		ImVec2 fs = TextSize(app.fonts.strong, 23, "Fox");
		float ty = S(16) + (S(38) - fs.y) / 2;
		dl->AddText(app.fonts.strong, S(23), ImVec2(S(70), ty), Col(t.text), "Fox");
		GradientText(dl, app.fonts.strong, S(23), ImVec2(S(70) + fs.x, ty), "Play", Lighten(t.accent, 0.1f), t.accent2);
	}
	ImGui::SetCursorPos(ImVec2(ds.x - S(28) - S(40), S(16)));
	if(IconButton("##settings", ICON_SETTINGS, "Settings"))
	{
		app.settings_return = Screen::Home;
		app.screen = Screen::Settings;
	}

	// update banner (top centre): a newer FoxPlay is on GitHub -> one click downloads, installs and restarts
	{
		Updater::State us = app.updater.GetState();
		bool show = us == Updater::State::Available || us == Updater::State::Downloading ||
			(us == Updater::State::Ready && app.update_install) || TestEnv("FOXPLAY_TEST_UPDATE_BANNER");
		float k = Anim(ImGui::GetID("##updbanner"), show ? 1.0f : 0.0f, 8);
		if(k > 0.01f)
		{
			std::string ver = app.updater.Version();
			if(ver.empty())
				ver = "0.7.0";
			bool busy = us == Updater::State::Downloading || us == Updater::State::Ready;
			std::string msg = busy ? (us == Updater::State::Ready ? "Starting the update" : "Downloading FoxPlay " + ver)
			                       : "FoxPlay " + ver + " is available";
			const char *icon = "\xEE\xA2\x96";   // download
			ImVec2 ms = TextSize(app.fonts.ui, 14, msg.c_str());
			const char *btn = "Update";
			ImVec2 bs = TextSize(app.fonts.strong, 13.5f, btn);
			float h = S(38), pad = S(16), bw = bs.x + S(28);
			float w = pad + S(18) + S(10) + ms.x + S(14) + (busy ? S(120) : bw) + S(5);
			ImVec2 a(std::floor(cx - w / 2), std::floor(S(16) + S(-12) * (1 - k))), b(a.x + w, a.y + h);
			ImGui::PushStyleVar(ImGuiStyleVar_Alpha, k);
			SoftShadow(dl, a, b, h / 2, ImVec4(t.accent2.x, t.accent2.y, t.accent2.z, 0.30f * k), S(18), S(4));
			dl->AddRectFilled(a, b, Col(ImVec4(0.06f, 0.06f, 0.10f, 0.92f), k), h / 2);
			{
				int v0 = dl->VtxBuffer.Size;
				dl->AddRect(a, b, Col(ImVec4(1, 1, 1, 0.6f * k)), h / 2, 0, S(1.2f));
				ShadeGradient(dl, v0, a, b, t.accent, t.accent2);
			}
			float cy = a.y + h / 2, x = a.x + pad;
			ImVec2 is = TextSize(app.fonts.ui, 16, icon);
			GradientText(dl, app.fonts.ui, S(16), Snap(ImVec2(x, cy - is.y / 2)), icon, t.accent, t.accent2);
			x += S(18) + S(10);
			dl->AddText(app.fonts.ui, S(14), Snap(ImVec2(x, cy - ms.y / 2)), Col(ImVec4(0.95f, 0.95f, 0.97f, 1), k), msg.c_str());
			x += ms.x + S(14);
			if(busy)
			{
				ImVec2 pa(x, cy - S(3)), pb(x + S(104), cy + S(3));
				dl->AddRectFilled(pa, pb, Col(ImVec4(1, 1, 1, 0.10f), k), S(3));
				float p = us == Updater::State::Ready ? 1.0f : Anim(ImGui::GetID("##updprog"), app.updater.Progress(), 10);
				if(p > 0.005f)
					GradientRect(dl, pa, ImVec2(pa.x + std::max(S(6), (pb.x - pa.x) * p), pb.y), S(3), t.accent, t.accent2, k);
			}
			else
			{
				ImVec2 ba(x, a.y + S(5)), bb(x + bw, b.y - S(5));
				ImGui::SetCursorScreenPos(a);
				bool clicked = ImGui::InvisibleButton("##updatebtn", ImVec2(w, h));
				bool hov = ImGui::IsItemHovered();
				if(hov)
					ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				float hk = Anim(ImGui::GetID("##updhov"), hov ? 1.0f : 0.0f, 12);
				GradientRect(dl, ba, bb, (bb.y - ba.y) / 2, Lighten(t.accent, 0.08f * hk), Lighten(t.accent2, 0.08f * hk), k);
				dl->AddText(app.fonts.strong, S(13.5f), Snap(ImVec2(ba.x + (bw - bs.x) / 2, cy - bs.y / 2)), Col(ImVec4(1, 1, 1, 1), k), btn);
				if(clicked && us == Updater::State::Available)
					app.UpdateNow();
			}
			ImGui::PopStyleVar();
		}
	}

	Console *c = app.SelectedConsole();
	const UiImage &pad = GetUiImage(IMG_CONTROLLER);
	float top = std::floor(std::max(S(70), ds.y * 0.5f - S(250)) + g_slide);
	ImVec2 oc(cx, top + S(92));   // "profile picture" circle centre
	float orb_r = S(74);

	// The console's "profile picture": glowing circle in the status colour, a gradient ring whose highlight
	// turns slowly (and becomes a spinner while waking/connecting), and a DualSense illustration inside
	auto Orb = [&](ImVec4 glow, bool spinning, bool glow_on) {
		float pulse = 0.5f + 0.5f * std::sin(time * 1.6f);
		RadialGlow(dl, oc, orb_r * 2.6f, ImVec4(glow.x, glow.y, glow.z, (glow_on || spinning ? 0.34f : 0.24f) + 0.10f * pulse));
		dl->AddCircleFilled(oc, orb_r, Col(ImVec4(0.07f, 0.07f, 0.12f, 0.94f)), 96);
		RadialGlow(dl, ImVec2(oc.x, oc.y - orb_r * 0.25f), orb_r * 1.1f, ImVec4(glow.x, glow.y, glow.z, 0.16f));
		float speed = spinning ? 4.0f : 0.5f;
		float ang = time * speed;
		ImVec2 d(std::cos(ang) * orb_r, std::sin(ang) * orb_r);
		int v0 = dl->VtxBuffer.Size;
		dl->AddCircle(oc, orb_r, Col(ImVec4(1, 1, 1, 1)), 96, S(3));
		ShadeGradient(dl, v0, ImVec2(oc.x - d.x, oc.y - d.y), ImVec2(oc.x + d.x, oc.y + d.y), t.accent2, Lighten(t.accent, 0.15f));
		if(spinning)
		{
			float a0 = time * 5.0f, a1 = a0 + 1.2f + 0.6f * std::sin(time * 2.0f);
			dl->PathClear();
			for(int i = 0; i <= 40; i++)
			{
				float aa = a0 + (a1 - a0) * i / 40.0f;
				dl->PathLineTo(ImVec2(oc.x + std::cos(aa) * (orb_r + S(9)), oc.y + std::sin(aa) * (orb_r + S(9))));
			}
			dl->PathStroke(Col(Lighten(t.accent, 0.2f)), 0, S(3.5f));
		}
		dl->AddCircle(oc, orb_r - S(8), Col(ImVec4(1, 1, 1, 0.05f)), 96, S(1));
		if(pad)
		{
			// exact pixel size, pre-shrunk with area averaging so the outline stays smooth; the gentle float
			// is sub-pixel (no rounding) so it glides instead of stepping a whole pixel at a time
			int pw = (int)std::lround(orb_r * 1.52f), ph = (int)std::lround(pw * (float)pad.h / pad.w);
			const UiImage &img = GetUiImageSized(IMG_CONTROLLER, pw, ph);
			float bob = std::sin(time * 1.1f) * S(2.5f);
			ImVec2 a2(std::round(oc.x - pw / 2.0f), std::round(oc.y - ph / 2.0f + S(4)) + bob);
			dl->AddImage(img.Id(), a2, ImVec2(a2.x + pw, a2.y + ph), ImVec2(0, 0), ImVec2(1, 1), Col(ImVec4(1, 1, 1, 1)));
		}
		else
			CenteredText(dl, app.fonts.ui, 58, oc.x, oc.y - S(32), Col(t.text), ICON_GAME);
	};

	if(!c)
	{
		Orb(t.glow_a, false, false);
		CenteredText(dl, app.fonts.strong, 34, cx, oc.y + orb_r + S(34), Col(t.text), "Let's connect your PS5");
		CenteredText(dl, app.fonts.ui, 15, cx, oc.y + orb_r + S(84), Col(t.text_dim), "Sign in with PlayStation once. FoxPlay pairs with your PS5 by itself.");
		ImGui::SetCursorScreenPos(ImVec2(cx - S(170), oc.y + orb_r + S(130)));
		if(BigButton("##setup", nullptr, "Set up", ImVec2(S(340), S(72))))
			app.screen = Screen::Register;
		return;
	}

	FoundHost h;
	bool found = app.SelectedHost(&h);
	bool searching = !found && now - app.discovery_started < 3000;
	bool ready = found && h.state == HostState::Ready;
	bool busy = app.screen == Screen::Waking || app.screen == Screen::Connecting;
	bool away = !found && !searching && GetSettings().internet_play && PsnSignedIn();   // reachable over the internet

	// status colour, cross-faded when it changes
	ImVec4 target = searching ? ImVec4(0.55f, 0.6f, 0.8f, 1) : away ? t.accent : !found ? t.bad : ready ? t.good : t.warn;
	if(busy)
		target = t.accent;
	ImGuiID sid = ImGui::GetID("##status");
	ImVec4 dot(Anim(sid + 1, target.x, 6), Anim(sid + 2, target.y, 6), Anim(sid + 3, target.z, 6), 1);

	Orb(busy ? t.accent2 : dot, busy, ready);

	std::string name = c->nickname.empty() ? "PlayStation 5" : c->nickname;
	float ny = oc.y + orb_r + S(30);
	ImVec2 ns = TextSize(app.fonts.strong, 38, name.c_str());
	dl->AddText(app.fonts.strong, S(38), Snap(ImVec2(cx - ns.x / 2, ny)), Col(t.text), name.c_str());

	// status pill
	std::string st = busy ? app.status_line : searching ? "Looking for your PS5" : away ? "Away from home: Play connects over the internet"
		: !found ? "Not found on the network" : StateText(h.state);
	if(busy)
	{
		int secs = (int)((now - app.phase_start) / 1000.0);
		if(secs >= 3)
			st += "  \xC2\xB7  " + std::to_string(secs) + " s";
	}
	ImVec2 sts = TextSize(app.fonts.ui, 15, st.c_str());
	float pw = sts.x + S(46), ph = S(34);
	ImVec2 pa(std::floor(cx - pw / 2), ny + ns.y + S(14)), pb(pa.x + pw, pa.y + ph);
	dl->AddRectFilled(pa, pb, Col(dot, 0.14f), ph / 2);
	dl->AddRect(pa, pb, Col(dot, 0.35f), ph / 2, 0, S(1));
	ImVec2 dc(pa.x + S(19), pa.y + ph / 2);
	if(ready || searching || busy)
	{
		float pt = std::fmod(time, 1.8f) / 1.8f;
		dl->AddCircleFilled(dc, S(4) + S(9) * EaseOut(pt), Col(dot, 0.5f * (1 - pt)));
	}
	dl->AddCircleFilled(dc, S(4.5f), Col(dot));
	dl->AddText(app.fonts.ui, S(15), Snap(ImVec2(pa.x + S(33), pa.y + (ph - sts.y) / 2)), Col(t.text), st.c_str());
	std::string detail;
	if(found)
	{
		detail = h.ip;
		if(!h.running_app.empty())
			detail += "   \xC2\xB7   " + h.running_app;
	}
	else if(away)
		detail = "Through PlayStation Network";
	else if(!searching)
		detail = "Turn the PS5 on or put it in rest mode";

	// why the last session ended (when it wasn't your choice), with Reconnect as the main button
	bool ended = app.last_end.kind != App::EndKind::None && !busy;
	float end_k = Anim(ImGui::GetID("##endcard"), ended ? 1.0f : 0.0f, 9);
	float card_h = 0;
	if(end_k > 0.01f && app.last_end.kind != App::EndKind::None)
	{
		const App::EndInfo &e = app.last_end;
		auto Dur = [](double s) {
			char b[32];
			if(s >= 3600) snprintf(b, sizeof(b), "%d h %d min", (int)(s / 3600), (int)std::fmod(s / 60, 60));
			else if(s >= 60) snprintf(b, sizeof(b), "%d min", (int)(s / 60));
			else snprintf(b, sizeof(b), "%d s", (int)s);
			return std::string(b);
		};
		std::string after = e.played_s > 0 ? " after " + Dur(e.played_s) : "";
		std::string title, body;
		const char *icon = ICON_WARN;
		switch(e.kind)
		{
		case App::EndKind::PS5Closed:
			if(found && h.state == HostState::Standby)
			{
				title = "Your PS5 went into rest mode";
				body = "It ended the session" + after + ". If this keeps happening, check Power Saving in the PS5's System settings.";
				icon = "\xEE\x9C\x88";   // moon
			}
			else
			{
				title = "Your PS5 ended the session";
				body = "That happened" + after + ". The PS5 does this when it restarts, updates, or is used from another device.";
			}
			break;
		case App::EndKind::ConnectionLost:
			title = "Connection lost";
			body = "The network dropped" + after + ". A wired connection on the PC and the PS5 is the most stable.";
			break;
		case App::EndKind::NoAnswer:
			title = "Your PS5 didn't answer";
			body = "Make sure Remote Play is on: PS5 Settings \xE2\x80\xBA System \xE2\x80\xBA Remote Play.";
			break;
		case App::EndKind::InUse:
			title = "Remote Play is in use";
			body = "Another device is streaming from this PS5. Stop it there, then reconnect.";
			break;
		case App::EndKind::PS5Problem:
			title = "Remote Play stopped on the PS5";
			body = "Restart the PS5, then reconnect.";
			break;
		case App::EndKind::NeedsUpdate:
			title = "Your PS5 needs a system update";
			body = "Update it in PS5 Settings \xE2\x80\xBA System \xE2\x80\xBA System Software, then reconnect.";
			break;
		default: break;
		}
		float cw = S(500), pad = S(18), icon_w = S(40);
		float tx = pad + icon_w + S(14), wrap = cw - tx - pad - S(18);
		ImVec2 bsz = app.fonts.ui->CalcTextSizeA(S(13.5f), FLT_MAX, wrap, body.c_str());
		card_h = std::floor(pad * 2 + S(22) + bsz.y) * end_k;
		float cy0 = pb.y + S(18) - S(8) * (1 - end_k);
		ImVec2 a(std::floor(cx - cw / 2), cy0), b(a.x + cw, cy0 + std::floor(pad * 2 + S(22) + bsz.y));
		ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * end_k);
		float al = end_k;
		ImVec4 wc = e.kind == App::EndKind::PS5Closed && found && h.state == HostState::Standby ? t.accent : t.warn;
		SoftShadow(dl, a, b, S(16), ImVec4(0, 0, 0, 0.35f * al), S(18), S(6));
		dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, t.dark ? 0.055f : 0.6f), al), S(16));
		dl->AddRect(a, b, Col(wc, 0.40f * al), S(16), 0, S(1));
		ImVec2 ic(a.x + pad + icon_w / 2, a.y + pad + icon_w / 2);
		RadialGlow(dl, ic, icon_w, ImVec4(wc.x, wc.y, wc.z, 0.25f * al));
		dl->AddCircleFilled(ic, icon_w / 2, Col(wc, 0.16f * al), 48);
		ImVec2 is = TextSize(app.fonts.ui, 18, icon);
		dl->AddText(app.fonts.ui, S(18), Snap(ImVec2(ic.x - is.x / 2, ic.y - is.y / 2 - S(1))), Col(wc, al), icon);
		dl->AddText(app.fonts.strong, S(16), Snap(ImVec2(a.x + tx, a.y + pad - S(1))), Col(t.text, al), title.c_str());
		dl->AddText(app.fonts.ui, S(13.5f), Snap(ImVec2(a.x + tx, a.y + pad + S(23))), Col(t.text_dim, al), body.c_str(), nullptr, wrap);
		// dismiss
		ImGui::SetCursorScreenPos(ImVec2(b.x - S(34), a.y + S(8)));
		ImGui::PushID("##enddismiss");
		ImVec2 xp = ImGui::GetCursorScreenPos();
		if(ImGui::InvisibleButton("x", ImVec2(S(26), S(26))))
			app.last_end = App::EndInfo();
		bool xh = ImGui::IsItemHovered();
		ImGui::PopID();
		if(xh)
			dl->AddCircleFilled(ImVec2(xp.x + S(13), xp.y + S(13)), S(13), Col(ImVec4(1, 1, 1, 0.08f), al));
		ImVec2 xs = TextSize(app.fonts.ui, 10, ICON_CLOSE);
		dl->AddText(app.fonts.ui, S(10), Snap(ImVec2(xp.x + S(13) - xs.x / 2, xp.y + S(13) - xs.y / 2)), Col(t.text_dim, (xh ? 1.0f : 0.7f) * al), ICON_CLOSE);
		ImGui::PopStyleVar();
	}
	if(card_h <= 0 && !detail.empty())
		CenteredText(dl, app.fonts.ui, 13, cx, pb.y + S(12), Col(t.text_dim), detail.c_str());

	// Play / Cancel
	float by = pb.y + S(52) + (card_h > 0 ? card_h - S(4) : 0);
	float bz = Anim(ImGui::GetID("##busy"), busy ? 1.0f : 0.0f, 12);
	if(bz < 0.99f)
	{
		ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (1 - bz));
		ImGui::BeginDisabled(busy);
		ImGui::SetCursorScreenPos(ImVec2(cx - S(190), by + bz * S(10)));
		float breathe = ready ? 0.12f * (0.5f + 0.5f * std::sin(time * 2.2f)) : 0.0f;
		bool reconnect = app.last_end.kind != App::EndKind::None;
		if(BigButton("##play", reconnect ? "\xEE\x9C\xAC" : ICON_PLAY, reconnect ? "Reconnect" : "Play", ImVec2(S(380), S(78)), true, breathe))
			app.Play();
		ImGui::EndDisabled();
		auto pads_now = app.gamepads.GetStatus();
		const char *hint = pads_now.empty() ? "Connect a controller to play"
			: pads_now[0].name == "Xbox controller" ? "or press A on your controller"
			: pads_now[0].name == "Switch Pro Controller" ? "or press B on your controller" : "or press Cross on your controller";
		CenteredText(dl, app.fonts.ui, 13, cx, by + S(96), Col(t.text_dim), hint);
		ImGui::PopStyleVar();
		if(!busy && app.gamepads.Count() && app.gamepads.PressedThisFrame(SDL_GAMEPAD_BUTTON_SOUTH))
			app.Play();
	}
	if(bz > 0.01f)
	{
		ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * bz);
		ImGui::BeginDisabled(!busy);
		ImGui::SetCursorScreenPos(ImVec2(cx - S(80), by - S(4) - (1 - bz) * S(10)));
		if(BigButton("##cancel", nullptr, "Cancel", ImVec2(S(160), S(44)), false))
			app.Cancel();
		ImGui::EndDisabled();
		ImGui::PopStyleVar();
	}

	// console picker when there's more than one
	if(Consoles().size() > 1 && app.screen == Screen::Home)
	{
		ImGui::SetCursorScreenPos(ImVec2(cx - S(110), by + S(124)));
		ImGui::SetNextItemWidth(S(220));
		if(ImGui::BeginCombo("##console", name.c_str()))
		{
			for(auto &cc : Consoles())
				if(ImGui::Selectable((cc.nickname + "##" + cc.mac).c_str(), &cc == c))
				{
					GetSettings().selected_console = cc.mac;
					GetSettings().Save();
				}
			ImGui::EndCombo();
		}
	}

	// bottom: glass status chips
	// (one live chip per controller: input light, connection, battery; then the stream profile)
	auto pads = app.gamepads.GetStatus();
	if(pads.size() > 2)
		pads.resize(2);
	std::string title = found && GetSettings().FindProfile(h.running_titleid) ? h.running_titleid : GetSettings().active_profile;
	GameProfile *gp = GetSettings().FindProfile(title);
	std::string chips[1] = { std::string(ICON_VIDEO) + "  " + (gp ? gp->name + "  \xC2\xB7  " : std::string()) +
		ProfileSummary(GetSettings().For(title)) + (GetSettings().profiles.empty() ? "" : "   \xEE\x9C\x8E") };   // E70E chevron up
	int n = 1;
	float total = 0;
	if(pads.empty())
		total += PadChip(nullptr, ImVec2(), S(32), nullptr, 1) + S(10);
	for(auto &ps : pads)
		total += PadChip(nullptr, ImVec2(), S(32), &ps, 1) + S(10);
	for(int i = 0; i < n; i++)
		total += TextSize(app.fonts.ui, 13, chips[i].c_str()).x + S(30) + (i ? S(10) : 0);
	float x = std::floor(cx - total / 2), y = ds.y - S(58);
	if(pads.empty())
		x += PadChip(dl, ImVec2(x, y), S(32), nullptr, 1) + S(10);
	for(auto &ps : pads)
		x += PadChip(dl, ImVec2(x, y), S(32), &ps, 1) + S(10);
	x = std::floor(x);
	for(int i = 0; i < n; i++)
	{
		ImVec2 ts = TextSize(app.fonts.ui, 13, chips[i].c_str());
		ImVec2 a2(x, y), b2(x + ts.x + S(30), y + S(32));
		dl->AddRectFilled(a2, b2, Col(ImVec4(1, 1, 1, t.dark ? 0.05f : 0.5f)), S(16));
		dl->AddRect(a2, b2, Col(ImVec4(1, 1, 1, t.dark ? 0.10f : 0.7f)), S(16), 0, S(1));
		dl->AddText(app.fonts.ui, S(13), Snap(ImVec2(a2.x + S(15), a2.y + (S(32) - ts.y) / 2)), Col(t.text_dim), chips[i].c_str());
		if(i == 0 && !GetSettings().profiles.empty())
		{
			// click the chip to pick the game profile Play will use
			ImGui::SetCursorScreenPos(a2);
			static bool test_open = TestEnv("FOXPLAY_TEST_PICKER") != nullptr;
			if(ImGui::InvisibleButton("##profilechip", ImVec2(b2.x - a2.x, b2.y - a2.y)) || test_open)
			{
				ImGui::OpenPopup("##profilepick");
				test_open = false;   // test hook: open once
			}
			if(ImGui::IsItemHovered())
			{
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				dl->AddRect(a2, b2, Col(ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.6f)), S(16), 0, S(1));
			}
			static double opened_at = 0;
			if(ImGui::IsPopupOpen("##profilepick") && opened_at == 0)
				opened_at = ImGui::GetTime();
			// styled like the rest of FoxPlay: a rounded glass card that rises just above the chip
			Settings &st = GetSettings();
			float rowh = S(36), pw = std::max(b2.x - a2.x, S(260));
			float anim = std::min(1.0f, (float)(ImGui::GetTime() - opened_at) / 0.14f);
			float ease = 1 - (1 - anim) * (1 - anim);
			ImGui::SetNextWindowPos(ImVec2(a2.x, a2.y - S(10) + (1 - ease) * S(8)), ImGuiCond_Always, ImVec2(0, 1));
			ImGui::SetNextWindowSize(ImVec2(pw, 0));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(8), S(8)));
			ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, S(16));
			ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, S(1));
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, S(2)));
			ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ease);
			ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(t.surface.x, t.surface.y, t.surface.z, 0.97f));
			ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, t.dark ? 0.12f : 0.6f));
			if(ImGui::BeginPopup("##profilepick", ImGuiWindowFlags_NoMove))
			{
				ImDrawList *pd = ImGui::GetWindowDrawList();
				ImGui::Dummy(ImVec2(0, S(4)));
				ImGui::SetCursorPosX(S(14));
				ImGui::PushFont(app.fonts.strong);
				ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
				ImGui::SetWindowFontScale(0.85f);
				ImGui::TextUnformatted("GAME PROFILE");
				ImGui::SetWindowFontScale(1.0f);
				ImGui::PopStyleColor();
				ImGui::PopFont();
				ImGui::Dummy(ImVec2(0, S(4)));
				auto row = [&](const char *id, const std::string &label, bool active, const char *icon) -> bool {
					ImVec2 p0 = ImGui::GetCursorScreenPos();
					float w = ImGui::GetContentRegionAvail().x;
					bool hit = ImGui::InvisibleButton(id, ImVec2(w, rowh));
					bool hov = ImGui::IsItemHovered();
					ImVec2 p1(p0.x + w, p0.y + rowh);
					if(active)
						pd->AddRectFilled(p0, p1, Col(t.accent, 0.16f), S(10));
					else if(hov)
						pd->AddRectFilled(p0, p1, Col(ImVec4(1, 1, 1, t.dark ? 0.06f : 0.5f)), S(10));
					if(hov)
						ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
					float tx = p0.x + S(14);
					if(icon)
					{
						ImVec2 is = TextSize(app.fonts.ui, 14, icon);
						pd->AddText(app.fonts.ui, S(14), Snap(ImVec2(tx, p0.y + (rowh - is.y) / 2)), Col(t.text_dim), icon);
						tx += S(26);
					}
					ImVec2 ts = TextSize(app.fonts.ui, 14, label.c_str());
					pd->AddText(app.fonts.ui, S(14), Snap(ImVec2(tx, p0.y + (rowh - ts.y) / 2)), Col(active ? t.text : (hov ? t.text : t.text_dim)), label.c_str());
					if(active)
					{
						ImVec2 cs = TextSize(app.fonts.ui, 13, "");
						pd->AddText(app.fonts.ui, S(13), Snap(ImVec2(p1.x - S(14) - cs.x, p0.y + (rowh - cs.y) / 2)), Col(t.accent), "");   // E73E check
					}
					return hit;
				};
				bool pick = false;
				if(row("##pdef", "Default", st.active_profile.empty(), nullptr))
				{
					st.active_profile.clear();
					pick = true;
				}
				for(auto &p : st.profiles)
					if(row(("##p" + p.title_id).c_str(), p.name, st.active_profile == p.title_id, nullptr))
					{
						st.active_profile = p.title_id;
						pick = true;
					}
				ImVec2 sp = ImGui::GetCursorScreenPos();
				ImGui::Dummy(ImVec2(0, S(9)));
				pd->AddLine(ImVec2(sp.x + S(8), sp.y + S(5)), ImVec2(sp.x + ImGui::GetContentRegionAvail().x - S(8), sp.y + S(5)),
					Col(ImVec4(1, 1, 1, t.dark ? 0.08f : 0.5f)), S(1));
				if(row("##pmanage", "Manage profiles", false, ICON_SETTINGS))
				{
					ImGui::CloseCurrentPopup();
					app.screen = Screen::Settings;
				}
				if(pick)
				{
					st.Save();
					ImGui::CloseCurrentPopup();
				}
				ImGui::EndPopup();
			}
			else
				opened_at = 0;
			ImGui::PopStyleColor(2);
			ImGui::PopStyleVar(5);
		}
		x = b2.x + S(10);
	}
}

// ---------------------------------------------------------------- settings

// Smooth scrolling for a child window: wheel moves a target, the view eases toward it.
// Keyboard/gamepad navigation (which scrolls instantly) re-syncs the target.
static void BeginSmoothScroll(const char *id, ImVec2 size)
{
	ImGui::BeginChild(id, size, 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
	ImGuiID sid = ImGui::GetID("##smooth");
	static std::unordered_map<ImGuiID, float> target, last_set;
	float cur = ImGui::GetScrollY(), maxy = ImGui::GetScrollMaxY();
	if(target.find(sid) == target.end() || std::fabs(cur - last_set[sid]) > 0.5f)
		target[sid] = cur;   // first frame, or something else (nav, scrollbar drag) moved it
	ImGuiIO &io = ImGui::GetIO();
	if(ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheel != 0)
		target[sid] -= io.MouseWheel * S(150);
	target[sid] = std::clamp(target[sid], 0.0f, maxy);
	float k = 1.0f - std::exp(-14.0f * io.DeltaTime);
	float next = cur + (target[sid] - cur) * k;
	if(std::fabs(target[sid] - next) < 0.5f)
		next = target[sid];
	if(next != cur)
		ImGui::SetScrollY(next);
	last_set[sid] = next;
}


static void BackBar(App &app, const char *title, Screen back)
{
	ImGui::SetCursorPos(ImVec2(S(20), S(16)));
	if(IconButton("##back", ICON_BACK, "Back") || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())
		|| ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))
		app.screen = back;
	ImGui::SameLine(0, S(12));
	ImGui::SetCursorPosY(S(21));
	Font(app.fonts.strong, 22);
	ImGui::TextUnformatted(title);
	PopFont();
}

static void DrawSettings(App &app)
{
	Settings &s = GetSettings();
	const Theme &t = CurrentTheme();
	ImVec2 ds = ImGui::GetIO().DisplaySize;
	BackBar(app, "Settings", app.settings_return);
	float w = std::min(S(760), ds.x - S(64));
	ImGui::SetCursorPos(ImVec2(std::floor((ds.x - w) / 2), S(72) + g_slide));
	BeginSmoothScroll("##scroll", ImVec2(w, ds.y - S(84)));
	bool changed = false;
	if(app.InStreamSettings())
	{
		ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
		ImGui::TextWrapped("You're still connected. Resolution, frame rate, codec, bitrate and DualSense changes apply the next time you connect; the rest applies now.");
		ImGui::PopStyleColor();
	}

	// ---- game profiles. The PS5 doesn't say which game is running, so you pick the profile yourself
	// (here or on the home screen); Play uses it and the Picture / Latency sections below edit it.
	std::string &scope = s.active_profile;
	if(!scope.empty() && !s.FindProfile(scope))
		scope.clear();
	SectionTitle("Game profiles");
	BeginCard("##profiles");
	{
		static char newname[64] = "";
		static bool naming = false, focus_name = false;
		GameProfile *cur = s.FindProfile(scope);
		std::string label = cur ? cur->name : "Default";
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Profile");
		ImGui::SameLine(S(150));
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
		if(ImGui::BeginCombo("##scope", label.c_str()))
		{
			if(ImGui::Selectable("Default", scope.empty()))
			{
				scope.clear();
				changed = true;
			}
			for(auto &gp : s.profiles)
				if(ImGui::Selectable((gp.name + "##" + gp.title_id).c_str(), scope == gp.title_id))
				{
					scope = gp.title_id;
					changed = true;
				}
			ImGui::EndCombo();
		}
		ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
		if(cur)
			ImGui::TextWrapped("Play uses the %s profile. The Picture and Latency settings below belong to it; everything else is shared.", cur->name.c_str());
		else
			ImGui::TextWrapped("Make a profile per game, e.g. lowest latency for shooters and the best quality for story games. Pick it here or on the home screen before you press Play.");
		ImGui::PopStyleColor();
		if(naming)
		{
			ImGui::SetNextItemWidth(S(260));
			if(focus_name)
			{
				ImGui::SetKeyboardFocusHere();
				focus_name = false;
			}
			bool enter = ImGui::InputTextWithHint("##newname", "Game name", newname, sizeof(newname), ImGuiInputTextFlags_EnterReturnsTrue);
			ImGui::SameLine();
			bool ok = newname[0] && (enter || ImGui::Button("Create"));
			if(ok)
			{
				GameProfile np;
				np.title_id = "profile-" + std::to_string((long long)time(nullptr)) + "-" + std::to_string(s.profiles.size());
				np.name = newname;
				np.opts = cur ? cur->opts : s.opts;   // start from what's selected now
				s.profiles.push_back(np);
				scope = np.title_id;
				newname[0] = 0;
				naming = false;
				changed = true;
			}
			ImGui::SameLine();
			if(ImGui::Button("Cancel"))
				naming = false;
		}
		else
		{
			if(ImGui::Button("New profile"))
				naming = focus_name = true;
			if(cur)
			{
				ImGui::SameLine();
				if(ImGui::Button("Delete this profile"))
				{
					std::string id = scope;
					s.profiles.erase(std::remove_if(s.profiles.begin(), s.profiles.end(), [&](const GameProfile &g) { return g.title_id == id; }), s.profiles.end());
					scope.clear();
					changed = true;
				}
			}
		}
	}
	EndCard();
	GameProfile *edit_gp = s.FindProfile(scope);
	StreamOpts &o = edit_gp ? edit_gp->opts : s.opts;
	std::string suffix = edit_gp ? "  \xC2\xB7  " + edit_gp->name : "";

	SectionTitle(("Picture" + suffix).c_str());
	BeginCard("##picture");
	{
		static const char *res[] = { "1080p", "720p" };
		int r = o.resolution == 720 ? 1 : 0;
		if(Segmented("Resolution", &r, res, 2, "1080p matches your screen pixel for pixel"))
		{
			o.resolution = r ? 720 : 1080;
			changed = true;
		}
		static const char *fps[] = { "60 fps", "30 fps" };
		int f = o.fps == 30 ? 1 : 0;
		if(Segmented("Frame rate", &f, fps, 2))
		{
			o.fps = f ? 30 : 60;
			changed = true;
		}
		static const char *codec[] = { "H.265", "H.264" };
		int c = o.h265 ? 0 : 1;
		if(Segmented("Video codec", &c, codec, 2, "H.265 gives a sharper picture at the same bitrate"))
		{
			o.h265 = c == 0;
			changed = true;
		}
		static DisplayInfo di;
		static double di_at = -1e9;
		if(NowMs() - di_at > 2000)
		{
			di = app.renderer.QueryDisplay();
			di_at = NowMs();
		}
		static const char *hdr[] = { "Auto", "Off" };
		int hv = o.hdr ? 0 : 1;
		std::string hdr_help = !o.h265 ? "HDR needs the H.265 codec"
			: di.hdr ? "Windows HDR is on for this screen: HDR games stream in HDR10"
			: "Windows HDR is off for this screen, so games stream in SDR";
		if(Segmented("HDR", &hv, hdr, 2, hdr_help.c_str()))
		{
			o.hdr = hv == 0;
			changed = true;
		}
		float mbps = o.bitrate_kbps / 1000.0f;
		if(SliderRow("Bitrate", "Higher = fewer compression artefacts. Wired network: 40 to 60 Mbps.", &mbps, 5, 100, "%.0f Mbps", 5))
		{
			o.bitrate_kbps = (int)std::round(mbps) * 1000;
			changed = true;
		}
		float sh = o.sharpen * 100;
		if(SliderRow("Sharpening", "0% shows the stream exactly as sent. Adaptive, no halos.", &sh, 0, 100, sh < 0.5f ? "Off" : "%.0f%%", 5))
		{
			o.sharpen = sh / 100.0f;
			changed = true;
		}
	}
	EndCard();

	SectionTitle(("Latency" + suffix).c_str());
	BeginCard("##latency");
	{
		static const char *pm[] = { "Lowest latency", "VSync" };
		int p = (int)o.present;
		const char *help = app.renderer.TearingSupported()
			? "Lowest latency shows each frame the moment it's decoded (may tear without G-Sync/FreeSync)"
			: "Tearing isn't supported on this display path; both modes behave like VSync";
		if(Segmented("Frame presentation", &p, pm, 2, help))
		{
			o.present = (PresentMode)p;
			changed = true;
		}
		{
			int hz = app.RefreshHz();
			int need = o.fps * 2;
			char sh[260];
			if(hz >= need * 0.95)
				snprintf(sh, sizeof(sh), "Adds generated in-between frames: %d fps looks like %d fps. Costs about %.0f ms extra delay; fast motion can show slight smearing at edges.",
					o.fps, need, 500.0 / o.fps);
			else
				snprintf(sh, sizeof(sh), "Needs a screen running at %d Hz or more for %d fps (this one runs at %d Hz). Try 30 fps, or a faster refresh rate in Windows display settings.",
					need, o.fps, hz);
			changed |= Toggle("Smooth motion", &o.smooth, sh);
		}
		float ab = (float)s.audio_buffer_ms;
		if(SliderRow("Audio buffer", "Lower = less audio delay; raise it if audio crackles", &ab, 10, 100, "%.0f ms", 5))
		{
			s.audio_buffer_ms = (int)ab;
			changed = true;
		}
		changed |= Toggle("Full screen while playing", &s.fullscreen, "Borderless full screen gets direct flip (no compositor delay). F11 toggles.");
		changed |= Toggle("Show stats overlay", &s.show_stats, "Latency, bitrate and frame rate while playing. F1 toggles.");
	}
	EndCard();

	SectionTitle("Play away from home");
	BeginCard("##away");
	{
		Psn::State ps = app.psn.GetState();
		bool signing = ps == Psn::State::SigningIn || ps == Psn::State::Checking;
		if(signing)
		{
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Signing in with PlayStation\xE2\x80\xA6");
		}
		else if(PsnSignedIn())
		{
			std::string who = PsnOnlineId();
			ImGui::AlignTextToFramePadding();
			ImGui::PushStyleColor(ImGuiCol_Text, t.good);
			ImGui::TextUnformatted("\xEE\x9C\xBE");   // check
			ImGui::PopStyleColor();
			ImGui::SameLine();
			ImGui::Text("Signed in with PlayStation%s%s", who.empty() ? "" : " as ", who.c_str());
			if(ImGui::Button("Switch account"))
			{
				PsnSignOut();
				app.psn.SignIn(app.hwnd);
			}
			ImGui::SameLine();
			if(ImGui::Button("Sign out"))
			{
				PsnSignOut();
				app.psn.Reset();
			}
		}
		else
		{
			ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
			ImGui::TextWrapped("Sign in with PlayStation to play your PS5 from anywhere. When the PS5 isn't on the same network, FoxPlay connects through PlayStation Network. Your password goes to Sony's page only; FoxPlay keeps Sony's sign-in encrypted for your Windows account.");
			ImGui::PopStyleColor();
			if(ImGui::Button("Sign in with PlayStation"))
				app.psn.SignIn(app.hwnd);
			if(ps == Psn::State::Failed)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, t.bad);
				ImGui::TextWrapped("%s", app.psn.Error().c_str());
				ImGui::PopStyleColor();
			}
		}
		ImGui::Dummy(ImVec2(0, S(2)));
		changed |= Toggle("Play over the internet", &s.internet_play, "When your PS5 isn't on this network, Play connects through PlayStation Network");
		float ib = s.internet_bitrate_kbps / 1000.0f;
		if(SliderRow("Internet bitrate", "Upper limit away from home; your home internet's upload speed decides what works. 15 Mbps suits most connections.", &ib, 5, 50, "%.0f Mbps", 1))
		{
			s.internet_bitrate_kbps = (int)std::lround(ib) * 1000;
			changed = true;
		}
		ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
		ImGui::TextWrapped("On the PS5, for waking it from rest mode: Settings \xE2\x80\xBA System \xE2\x80\xBA Power Saving \xE2\x80\xBA Features Available in Rest Mode \xE2\x80\xBA turn on Stay Connected to the Internet and Enable Turning On PS5 from Network.");
		ImGui::PopStyleColor();
	}
	EndCard();

	SectionTitle("Controller");
	BeginCard("##controller");
	{
		changed |= Toggle("DualSense features", &s.dualsense_features, "Haptics, adaptive triggers and lightbar (haptics need a USB cable)");
		float rs = s.rumble_strength * 100;
		if(SliderRow("Rumble strength", "Used when haptics are turned into rumble (wireless or other controllers)", &rs, 0, 200, "%.0f%%", 10))
		{
			s.rumble_strength = rs / 100.0f;
			changed = true;
		}
		static const char *vb[] = { "Touchpad click", "Create" };
		if(Segmented("View button", &s.view_button, vb, 2, "On Xbox and other controllers"))
			changed = true;
		ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
		ImGui::TextWrapped("PS button: View + Menu together, or the Xbox button.   Create: Share button (Xbox Series) or the View button set to Create.");
		ImGui::PopStyleColor();
		ImGui::TextDisabled("Stream menu: Ctrl+O, or hold L1 + R1 + L3 + R3 (Xbox: LB + RB + LS + RS)");
	}
	EndCard();

	SectionTitle("Screenshots and clips");
	BeginCard("##captures");
	{
		static const char *rp[] = { "Off", "15 s", "30 s", "60 s" };
		int ri = s.replay_seconds == 15 ? 1 : s.replay_seconds == 30 ? 2 : s.replay_seconds == 60 ? 3 : 0;
		char hint[160];
		int secs_for_hint = ri == 0 ? 30 : s.replay_seconds;
		snprintf(hint, sizeof(hint), "Keeps the last moments of the stream so F10 can save them as a clip (about %d MB of memory at your bitrate)",
			(int)((double)secs_for_hint * s.opts.bitrate_kbps / 8.0 / 1024.0));
		if(Segmented("Instant replay", &ri, rp, 4, hint))
		{
			static const int v[] = { 0, 15, 30, 60 };
			s.replay_seconds = v[ri];
			changed = true;
		}
		ImGui::TextDisabled("F12: screenshot to Pictures \xE2\x80\xBA FoxPlay    F10: clip to Videos \xE2\x80\xBA FoxPlay");
		if(ImGui::Button("Open screenshots"))
			ShellExecuteW(nullptr, L"open", ScreenshotDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		ImGui::SameLine();
		if(ImGui::Button("Open clips"))
			ShellExecuteW(nullptr, L"open", ClipDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}
	EndCard();

	SectionTitle("Consoles");
	BeginCard("##consoles");
	{
		std::string remove;
		for(auto &c : Consoles())
		{
			ImGui::PushID(c.mac.c_str());
			bool sel = _stricmp(c.mac.c_str(), s.selected_console.c_str()) == 0;
			ImGui::AlignTextToFramePadding();
			Font(app.fonts.strong, 15);
			ImGui::Text("%s", c.nickname.c_str());
			PopFont();
			ImGui::SameLine();
			ImGui::TextDisabled("%s%s", c.mac.c_str(), sel ? "  \xC2\xB7  used by Play" : "");
			ImGui::SameLine(ImGui::GetContentRegionMax().x - S(170));
			if(!sel && ImGui::Button("Use"))
			{
				s.selected_console = c.mac;
				changed = true;
			}
			ImGui::SameLine(ImGui::GetContentRegionMax().x - S(90));
			if(ImGui::Button("Forget"))
				remove = c.mac;
			ImGui::PopID();
		}
		if(!remove.empty())
		{
			RemoveConsole(remove);
			SaveConsoles();
		}
		if(Consoles().empty())
			ImGui::TextDisabled("No consoles paired.");
		if(ImGui::Button("Pair a PS5"))
			app.screen = Screen::Register;
	}
	EndCard();

	SectionTitle("Updates");
	BeginCard("##updates");
	{
		changed |= Toggle("Check for updates automatically", &s.auto_update, "Looks for a new FoxPlay on GitHub when it starts and every 6 hours");
		if(Toggle("Detailed log", &s.detailed_log, "Records every connection step in the log file, for solving connection problems. Never includes passwords or sign-in tokens."))
		{
			ChiakiDetailedLog(s.detailed_log);
			changed = true;
		}
		Updater &u = app.updater;
		Updater::State us = u.GetState();
		std::string line;
		ImVec4 col = t.text_dim;
		switch(us)
		{
		case Updater::State::Idle: line = std::string("FoxPlay ") + FOXPLAY_VERSION; break;
		case Updater::State::Checking: line = "Checking for updates..."; break;
		case Updater::State::UpToDate: line = std::string("FoxPlay ") + FOXPLAY_VERSION + " is up to date"; col = t.good; break;
		case Updater::State::Available: line = "FoxPlay " + u.Version() + " is available"; col = t.accent; break;
		case Updater::State::Downloading:
		{
			char b[64];
			snprintf(b, sizeof(b), "Downloading FoxPlay %s  %d%%", u.Version().c_str(), (int)(u.Progress() * 100));
			line = b;
			break;
		}
		case Updater::State::Ready: line = "Starting the update..."; break;
		case Updater::State::Failed: line = "Update check failed: " + u.Error(); col = t.warn; break;
		}
		ImGui::AlignTextToFramePadding();
		ImGui::PushStyleColor(ImGuiCol_Text, col);
		ImGui::TextUnformatted(line.c_str());
		ImGui::PopStyleColor();
		ImGui::SameLine(ImGui::GetContentRegionMax().x - S(150));
		bool busy = us == Updater::State::Checking || us == Updater::State::Downloading || us == Updater::State::Ready;
		ImGui::BeginDisabled(busy || app.InStreamSettings());
		if(us == Updater::State::Available)
		{
			if(ImGui::Button("Update now", ImVec2(S(150), 0)))
			{
				app.screen = Screen::Home;
				app.UpdateNow();
			}
		}
		else if(ImGui::Button("Check now", ImVec2(S(150), 0)))
			u.Check(true);
		ImGui::EndDisabled();
	}
	EndCard();

	SectionTitle("About");
	BeginCard("##about");
	{
		ImGui::Text("FoxPlay %s  \xC2\xB7  PS Remote Play client built on libchiaki (AGPL-3.0)", FOXPLAY_VERSION);
		if(ImGui::Button("Open log folder"))
			ShellExecuteW(nullptr, L"open", LocalDataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		ImGui::SameLine();
		if(ImGui::Button("Open settings folder"))
			ShellExecuteW(nullptr, L"open", AppDataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}
	EndCard();
	ImGui::Dummy(ImVec2(0, S(24)));
	if(TestEnv("FOXPLAY_TEST_SCROLL_END"))
		ImGui::SetScrollY(ImGui::GetScrollMaxY());   // test hook: screenshot the bottom of the settings
	else if(TestEnv("FOXPLAY_TEST_SCROLL"))
		ImGui::SetScrollY((float)atof(TestEnv("FOXPLAY_TEST_SCROLL")));   // test hook: a given scroll position
	ImGui::EndChild();
	(void)t;
	if(changed)
		s.Save();
}

// ---------------------------------------------------------------- pairing

static void DrawRegister(App &app)
{
	const Theme &t = CurrentTheme();
	ImVec2 ds = ImGui::GetIO().DisplaySize;
	float time = (float)ImGui::GetTime();
	BackBar(app, "Pair a PS5", Screen::Home);
	float w = std::min(S(600), ds.x - S(64));
	ImGui::SetCursorPos(ImVec2(std::floor((ds.x - w) / 2), S(72) + g_slide));
	BeginSmoothScroll("##reg", ImVec2(w, ds.y - S(84)));
	auto hosts = app.discovery.Hosts();
	auto dots = [&] { int n = (int)(time * 2.5f) % 4; return std::string(n, '.') + std::string(3 - n, ' '); };

	// ---- the easy way: PlayStation sign-in, then FoxPlay pairs by itself
	Psn &psn = app.psn;
	Psn::State ps = psn.GetState();
	bool signed_in = !psn.AccountId().empty() && ps != Psn::State::SigningIn && ps != Psn::State::Checking;
	Font(app.fonts.strong, 26);
	ImGui::TextUnformatted("Connect your PS5");
	PopFont();
	ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
	ImGui::TextWrapped("Sign in with the PlayStation account you use on your PS5. FoxPlay finds the console and pairs with it by itself.");
	ImGui::PopStyleColor();
	ImGui::Dummy(ImVec2(0, S(10)));

	BeginCard("##psn");
	static int picked_dev = 0;
	if(!signed_in)
	{
		bool busy = ps == Psn::State::SigningIn || ps == Psn::State::Checking;
		ImGui::BeginDisabled(busy);
		const char *label = ps == Psn::State::SigningIn ? "Signing in" : ps == Psn::State::Checking ? "Checking your account" : "Sign in with PlayStation";
		std::string l = busy ? std::string(label) + dots() : label;
		if(BigButton("##psnin", nullptr, l.c_str(), ImVec2(ImGui::GetContentRegionAvail().x, S(56))))
			psn.SignIn(app.hwnd);
		ImGui::EndDisabled();
		ImGui::PushStyleColor(ImGuiCol_Text, ps == Psn::State::Failed ? t.bad : t.text_dim);
		if(ps == Psn::State::Failed)
			ImGui::TextWrapped("%s", psn.Error().c_str());
		else if(ps == Psn::State::SigningIn)
			ImGui::TextWrapped("Finish signing in in the PlayStation window. Your password goes only to Sony.");
		else
			ImGui::TextWrapped("Opens Sony's own sign-in page. FoxPlay never sees your password.");
		ImGui::PopStyleColor();
	}
	else
	{
		ImGui::PushStyleColor(ImGuiCol_Text, t.good);
		ImGui::TextUnformatted("\xEE\x9C\xBE  Signed in with PlayStation");   // Segoe Fluent CheckMark
		ImGui::PopStyleColor();
		ImGui::Dummy(ImVec2(0, S(4)));
		auto devs = psn.Devices();
		if(devs.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, t.warn);
			ImGui::TextWrapped("No PS5 is linked to this account for Remote Play. Check that the PS5 is signed in with this account and "
				"Remote Play is on (PS5: Settings > System > Remote Play), or pair with a code below.");
			ImGui::PopStyleColor();
		}
		else
		{
			if(picked_dev >= (int)devs.size())
				picked_dev = 0;
			for(int i = 0; i < (int)devs.size(); i++)
			{
				// match with the console found on this network (same name) for its status
				const FoundHost *local = nullptr;
				for(auto &h : hosts)
					if(h.ps5 && h.name == devs[i].name)
						local = &h;
				const char *status = !devs[i].remote_play ? "Remote Play is off on this PS5"
					: !local ? "not seen on this network"
					: local->state == HostState::Ready ? "on" : "in rest mode";
				char row[160];
				snprintf(row, sizeof(row), "%s   \xC2\xB7   %s", devs[i].name.c_str(), status);
				if(ImGui::RadioButton(row, picked_dev == i))
					picked_dev = i;
			}
			ImGui::Dummy(ImVec2(0, S(6)));
			const PsnDevice &d = devs[picked_dev];
			std::string ip;
			for(auto &h : hosts)
				if(h.ps5 && h.name == d.name)
					ip = h.ip;
			bool pairing = ps == Psn::State::Pairing;
			ImGui::BeginDisabled(pairing);
			std::string l = pairing ? "Pairing with " + d.name + dots() : "Pair " + d.name;
			if(BigButton("##psnpair", nullptr, l.c_str(), ImVec2(ImGui::GetContentRegionAvail().x, S(56))))
				psn.Pair(d, ip);
			ImGui::EndDisabled();
			ImGui::PushStyleColor(ImGuiCol_Text, ps == Psn::State::Failed ? t.bad : t.text_dim);
			if(ps == Psn::State::Failed)
				ImGui::TextWrapped("%s", psn.Error().c_str());
			else if(pairing)
				ImGui::TextWrapped("Talking to your PS5 through PlayStation Network. This takes up to half a minute.");
			else
				ImGui::TextWrapped("No code needed: your PS5 trusts your PlayStation account.");
			ImGui::PopStyleColor();
		}
	}
	EndCard();
	ImGui::Dummy(ImVec2(0, S(10)));

	// ---- fallback: the 8-digit code from the PS5
	static bool show_code = false;
	ImGui::PushStyleColor(ImGuiCol_Text, t.text_dim);
	if(ImGui::Selectable(show_code ? "Hide pairing with a code" : "Pair with a code instead", false, 0, ImVec2(0, S(26))))
		show_code = !show_code;
	ImGui::PopStyleColor();
	if(show_code)
	{
		static int picked = -1;
		static char account[64] = "";
		static char pin[16] = "";
		if(!account[0] && !psn.AccountId().empty())
			snprintf(account, sizeof(account), "%s", psn.AccountId().c_str());
		BeginCard("##hosts");
		Font(app.fonts.strong, 16);
		ImGui::TextUnformatted("1.  Pick your console");
		PopFont();
		if(hosts.empty())
			ImGui::TextDisabled("Searching the network... make sure the PS5 is on and on the same network.");
		for(int i = 0; i < (int)hosts.size(); i++)
		{
			auto &h = hosts[i];
			char label[200];
			snprintf(label, sizeof(label), "%s   %s   (%s)%s", h.ps5 ? "PS5" : "PS4", h.name.c_str(), h.ip.c_str(),
				FindConsole(h.mac) ? "  \xC2\xB7  already paired" : "");
			if(ImGui::RadioButton(label, picked == i))
				picked = i;
		}
		if(picked >= (int)hosts.size())
			picked = -1;
		if(picked < 0 && hosts.size() == 1)
			picked = 0;
		ImGui::Dummy(ImVec2(0, S(6)));
		Font(app.fonts.strong, 16);
		ImGui::TextUnformatted("2.  Get the code on the PS5");
		PopFont();
		ImGui::TextWrapped("PS5: Settings > System > Remote Play > Pair Device. An 8-digit code appears.");
		ImGui::Dummy(ImVec2(0, S(6)));
		Font(app.fonts.strong, 16);
		ImGui::TextUnformatted("3.  Enter the code");
		PopFont();
		if(psn.AccountId().empty())
		{
			ImGui::TextWrapped("Sign in with PlayStation above to fill in your Account ID, or paste it here.");
			ImGui::SetNextItemWidth(S(260));
			ImGui::InputTextWithHint("##acc", "Account ID (e.g. AbCdEfGhIjk=)", account, sizeof(account));
			ImGui::SameLine();
		}
		ImGui::SetNextItemWidth(S(160));
		ImGui::InputTextWithHint("##pin", "8-digit code", pin, sizeof(pin), ImGuiInputTextFlags_CharsDecimal);
		ImGui::Dummy(ImVec2(0, S(6)));
		bool busy = app.regist_state == 1;
		ImGui::BeginDisabled(busy || picked < 0);
		if(BigButton("##pair", nullptr, busy ? "Pairing..." : "Pair", ImVec2(S(200), S(44))) && picked >= 0)
			app.StartRegister(hosts[picked].ip, hosts[picked].target, account, pin);
		ImGui::EndDisabled();
		if(app.regist_state == 3)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, t.bad);
			ImGui::TextWrapped("%s", app.regist_message.c_str());
			ImGui::PopStyleColor();
		}
		EndCard();
	}
	ImGui::EndChild();
}

void DrawUI(App &app)
{
	ImGuiIO &io = ImGui::GetIO();
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(io.DisplaySize);
	// screen transition: new screens fade in and rise slightly
	static Screen last = Screen::Streaming;
	static double t0 = 0;
	Screen key = (app.screen == Screen::Waking || app.screen == Screen::Connecting) ? Screen::Home : app.screen;
	if(key != last)
	{
		last = key;
		t0 = NowMs();
	}
	float k = EaseOut((float)((NowMs() - t0) / 280.0));
	g_slide = (1 - k) * S(18);
	if(!app.InStreamSettings())
		DrawBackdrop(ImGui::GetBackgroundDrawList(), io.DisplaySize);
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.0f + k);
	ImGui::Begin("##root", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoMove);
	switch(app.screen)
	{
		case Screen::Settings: DrawSettings(app); break;
		case Screen::Register: DrawRegister(app); break;
		default: DrawHome(app); break;
	}
	ImGui::End();
	ImGui::PopStyleVar();
	DrawToast(app);
}

// ---------------------------------------------------------------- in-stream overlay

static void DrawStats(App &app, float alpha)
{
	Stream *st = app.stream.get();
	Decoder *dec = app.ActiveDecoder();
	if(!dec)
		return;
	const PresentStats &p = app.pstats;
	DecodeStats &d = dec->Stats();
	char lines[12][160];
	int n = 0;
	if(st)
		snprintf(lines[n++], 160, "%dx%d @ %d  \xC2\xB7  %s%s", st->Width(), st->Height(), st->Fps(), dec->HwName(),
			st->Internet() ? "  \xC2\xB7  over the internet" : "");
	else
		snprintf(lines[n++], 160, "Test video  \xC2\xB7  %s", dec->HwName());
	if(app.SmoothActive() && app.smooth_fps > 0.5)
		snprintf(lines[n++], 160, "Shown: %.1f fps  \xC2\xB7  smooth motion +%.0f fps", p.fps, app.smooth_fps);
	else
		snprintf(lines[n++], 160, "Shown: %.1f fps", p.fps);
	const LatencyStats &L = app.lstats;
	int lat_line = n;
	snprintf(lines[n++], 160, "Latency: %.1f ms  \xC2\xB7  p95 %.1f ms  (PS5 sends \xE2\x86\x92 on screen)", L.total, L.total_p95);
	int bar_line = n;
	lines[n++][0] = 0;   // stacked bar goes here
	int legend_line = n;
	lines[n++][0] = 0;   // legend
	if(st)
		snprintf(lines[n++], 160, "Bitrate: %.1f Mbps  \xC2\xB7  RTT %.1f ms", st->MeasuredMbps(), st->RttMs());
	snprintf(lines[n++], 160, "Lost: %llu  \xC2\xB7  Replaced: %llu  \xC2\xB7  Errors: %llu", (unsigned long long)d.lost.load(),
		(unsigned long long)d.dropped.load(), (unsigned long long)d.errors.load());
	snprintf(lines[n++], 160, "Audio buffer: %.0f ms  \xC2\xB7  skips %llu", app.audio.QueuedMs(), (unsigned long long)app.audio.Drops());
	snprintf(lines[n++], 160, "Colour: %s",
		app.renderer.HdrOutput() ? (app.renderer.LastFrameHdr() ? "HDR10 passthrough (PQ, BT.2020)" : "SDR content in HDR output")
		: (app.renderer.LastFrameHdr() ? "HDR stream tone-mapped to SDR" : "SDR (BT.709)"));
	snprintf(lines[n++], 160, "Present: %s  \xC2\xB7  %s",
		app.Opts().present == PresentMode::LowestLatency ? "lowest latency" : "vsync",
		p.direct_flip ? "direct flip" : "composed (+1 frame)");
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	// latency breakdown: segment colours + labels
	struct Seg { const char *name; double ms; ImU32 col; };
	Seg segs[] = {
		{ "Network", L.network, IM_COL32(96, 165, 250, 255) },
		{ "Arrive", L.arrive, IM_COL32(167, 139, 250, 255) },
		{ "Decode", L.decode, IM_COL32(52, 211, 153, 255) },
		{ "Wait", L.wait, IM_COL32(251, 191, 36, 255) },
		{ "Display", L.display, IM_COL32(255, 112, 52, 255) },
	};
	char legend[5][40];
	float legend_w = 0;
	for(int i = 0; i < 5; i++)
	{
		if(i == 4 && !L.display_known)
			snprintf(legend[i], 40, "Display ?");
		else
			snprintf(legend[i], 40, "%s %.1f", segs[i].name, segs[i].ms);
		legend_w += S(10) + TextSize(app.fonts.ui, 12, legend[i]).x + S(12);
	}
	float w = legend_w;
	for(int i = 0; i < n; i++)
		w = std::max(w, TextSize(app.fonts.ui, 13, lines[i]).x);
	float lh = S(18);
	float slide = (1 - alpha) * S(10);
	ImVec2 a(S(16) - slide, S(16)), b(a.x + w + S(28), a.y + n * lh + S(20));
	dl->AddRectFilled(a, b, IM_COL32(14, 14, 18, (int)(232 * alpha)), S(12));
	dl->AddRect(a, b, IM_COL32(255, 255, 255, (int)(22 * alpha)), S(12), 0, S(1));
	auto fade = [&](ImU32 c, float k = 1.0f) { return (c & 0x00FFFFFF) | ((ImU32)(((c >> 24) & 0xFF) * alpha * k) << 24); };
	for(int i = 0; i < n; i++)
		if(lines[i][0])
			dl->AddText(app.fonts.ui, S(13), ImVec2(a.x + S(14), a.y + S(10) + i * lh),
				IM_COL32(235, 235, 240, (int)((i == 0 || i == lat_line ? 255 : 215) * alpha)), lines[i]);
	{
		// stacked bar: each step's share of the total
		float bx = a.x + S(14), bw = w, by = a.y + S(10) + bar_line * lh + S(4), bh = S(8);
		dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(255, 255, 255, (int)(18 * alpha)), bh / 2);
		double total = 0;
		for(const Seg &sg : segs)
			total += sg.ms;
		float x = bx;
		if(total > 0)
			for(int i = 0; i < 5; i++)
			{
				float sw = (float)(segs[i].ms / total) * bw;
				if(sw < 0.5f)
					continue;
				ImDrawFlags fl = (x == bx ? ImDrawFlags_RoundCornersLeft : 0) | (x + sw >= bx + bw - 0.5f ? ImDrawFlags_RoundCornersRight : 0);
				dl->AddRectFilled(ImVec2(x, by), ImVec2(x + sw, by + bh), fade(segs[i].col), bh / 2, fl ? fl : ImDrawFlags_RoundCornersNone);
				x += sw;
			}
		float lx = bx, ly = a.y + S(10) + legend_line * lh + S(1);
		for(int i = 0; i < 5; i++)
		{
			dl->AddRectFilled(ImVec2(lx, ly + S(4)), ImVec2(lx + S(7), ly + S(11)), fade(segs[i].col), S(2));
			dl->AddText(app.fonts.ui, S(12), ImVec2(lx + S(10), ly), IM_COL32(235, 235, 240, (int)(200 * alpha)), legend[i]);
			lx += S(10) + TextSize(app.fonts.ui, 12, legend[i]).x + S(12);
		}
	}
}

static void DrawMenu(App &app, float m)
{
	Settings &s = GetSettings();
	const Theme &t = CurrentTheme();
	ImVec2 ds = ImGui::GetIO().DisplaySize;
	ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(0, 0, 0, (int)(130 * m)));
	float w = S(420);
	float e = EaseOut(m);
	ImGui::SetNextWindowPos(ImVec2(std::floor((ds.x - w) / 2), std::floor(ds.y / 2 + (1 - e) * S(24))), ImGuiCond_Always, ImVec2(0, 0.5f));
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m);
	ImGui::SetNextWindowSize(ImVec2(w, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(22), S(20)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(16));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, S(1));
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.07f, 0.11f, 0.96f));
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
	ImGui::Begin("##menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
	bool closing = !app.menu_open;
	{
		ImDrawList *wd = ImGui::GetWindowDrawList();
		ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
		int v0 = wd->VtxBuffer.Size;
		wd->AddRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), Col(ImVec4(1, 1, 1, 0.55f)), S(16), 0, S(1));
		ShadeGradient(wd, v0, wp, ImVec2(wp.x + ws.x, wp.y + ws.y), t.accent, t.accent2);
		LogoMark(wd, ImVec2(wp.x + ws.x - S(22) - S(32), wp.y + S(16)), S(32), 0);
	}
	ImGui::BeginDisabled(closing);
	Font(app.fonts.strong, 20);
	Console *c = app.SelectedConsole();
	ImGui::TextUnformatted(c ? c->nickname.c_str() : "PS5");
	PopFont();
	ImGui::TextDisabled("Ctrl+O, or hold L1 + R1 + L3 + R3 (Xbox: LB + RB + LS + RS) opens this menu");
	ImGui::Dummy(ImVec2(0, S(4)));
	float bw = ImGui::GetContentRegionAvail().x;
	{
		// controllers: live status card (input light, connection, battery)
		auto pads = app.gamepads.GetStatus();
		ImDrawList *wd = ImGui::GetWindowDrawList();
		if(pads.empty())
		{
			PadRow(wd, ImGui::GetCursorScreenPos(), bw, nullptr, 1);
			ImGui::Dummy(ImVec2(bw, S(52)));
		}
		for(auto &ps : pads)
		{
			PadRow(wd, ImGui::GetCursorScreenPos(), bw, &ps, 1);
			ImGui::Dummy(ImVec2(bw, S(52)));
		}
		ImGui::Dummy(ImVec2(0, S(2)));
	}
	if(BigButton("##resume", ICON_PLAY, "Resume", ImVec2(bw, S(44))))
		app.SetMenu(false);
	ImGui::SetItemDefaultFocus();   // controller navigation starts on Resume
	ImGui::Dummy(ImVec2(0, S(2)));
	bool changed = false;
	changed |= Toggle("Stats overlay (F1)", &s.show_stats);
	GameProfile *mgp = s.FindProfile(app.session_title);
	StreamOpts &mo = mgp ? mgp->opts : s.opts;
	static const char *pm[] = { "Lowest latency", "VSync" };
	int p = (int)mo.present;
	if(Segmented("Presentation", &p, pm, 2))
	{
		mo.present = (PresentMode)p;
		changed = true;
	}
	float sh = mo.sharpen * 100;
	if(SliderRow("Sharpening", nullptr, &sh, 0, 100, sh < 0.5f ? "Off" : "%.0f%%", 5))
	{
		mo.sharpen = sh / 100.0f;
		changed = true;
	}
	changed |= Toggle("Smooth motion", &mo.smooth, app.RefreshHz() >= mo.fps * 2 * 0.95 ? nullptr : "Your screen's refresh rate is too low for this frame rate");
	if(mgp)
		ImGui::TextDisabled("Saved to the %s profile", mgp->name.c_str());
	if(changed)
		s.Save();
	ImGui::Dummy(ImVec2(0, S(4)));
	if(BigButton("##allset", ICON_SETTINGS, "All settings", ImVec2(bw, S(36)), false))
	{
		app.settings_return = Screen::Streaming;
		app.screen = Screen::Settings;
	}
	ImGui::Dummy(ImVec2(0, S(2)));
	{
		// captures: screenshot + clip side by side
		float hw = (bw - S(8)) / 2;
		if(BigButton("##shot", "\xEE\x9C\xA2", "Screenshot", ImVec2(hw, S(36)), false))
			app.Screenshot();
		ImGui::SameLine(0, S(8));
		std::string cl = app.replay.Enabled() ? "Save clip" : "Clips off";
		ImGui::BeginDisabled(app.replay.Saving());
		if(BigButton("##clip", "\xEE\x9C\x94", cl.c_str(), ImVec2(hw, S(36)), false))
			app.SaveClip();
		ImGui::EndDisabled();
	}
	ImGui::Dummy(ImVec2(0, S(2)));
	if(BigButton("##full", nullptr, app.IsFullscreen() ? "Exit full screen (F11)" : "Full screen (F11)", ImVec2(bw, S(36)), false))
		app.ToggleFullscreen();
	ImGui::Dummy(ImVec2(0, S(2)));
	if(BigButton("##rest", ICON_POWER, "Put PS5 in rest mode", ImVec2(bw, S(36)), false))
		app.Disconnect(true);
	ImGui::Dummy(ImVec2(0, S(2)));
	if(BigButton("##quit", ICON_CLOSE, "Disconnect", ImVec2(bw, S(36)), false))
		app.Disconnect(false);
	if(!closing && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))
		app.SetMenu(false);
	ImGui::EndDisabled();
	ImGui::End();
	ImGui::PopStyleColor(2);
	ImGui::PopStyleVar(4);
}

static void DrawPin(App &app)
{
	const Theme &t = CurrentTheme();
	ImVec2 ds = ImGui::GetIO().DisplaySize;
	float m = AnimFrom(ImHashStr("##pinfade"), 1.0f, 0.0f, 14);
	ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(0, 0, 0, (int)(140 * m)));
	ImGui::SetNextWindowPos(ImVec2(ds.x / 2, ds.y / 2 + (1 - EaseOut(m)) * S(20)), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m);
	ImGui::SetNextWindowSize(ImVec2(S(360), 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(22), S(20)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(16));
	ImGui::Begin("##pin", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
	Font(app.fonts.strong, 18);
	ImGui::TextUnformatted("PS5 login passcode");
	PopFont();
	if(app.pin_incorrect)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, t.bad);
		ImGui::TextUnformatted("That passcode was wrong. Try again.");
		ImGui::PopStyleColor();
	}
	static char pin[8] = "";
	if(ImGui::IsWindowAppearing())
		ImGui::SetKeyboardFocusHere();
	ImGui::SetNextItemWidth(-1);
	bool enter = ImGui::InputText("##p", pin, sizeof(pin), ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
	if((BigButton("##ok", nullptr, "Sign in", ImVec2(ImGui::GetContentRegionAvail().x, S(40))) || enter) && strlen(pin) == 4)
	{
		if(app.stream)
			app.stream->SetLoginPin(pin);
		pin[0] = 0;
		app.pin_request = false;
	}
	if(BigButton("##cx", nullptr, "Cancel", ImVec2(ImGui::GetContentRegionAvail().x, S(36)), false))
	{
		pin[0] = 0;
		app.Disconnect(false);
	}
	ImGui::End();
	ImGui::PopStyleVar(3);
}

// Subtle control bar at the top: appears when the mouse moves, fades out 2.5 s after it stops
// (stays while hovered). Drawn into the video frame, so it costs no extra latency.
static void DrawControlBar(App &app)
{
	app.bar_hovered = false;
	if(app.menu_open || app.pin_request)
		return;
	double idle = NowMs() - app.LastMouseMove();
	static float alpha = 0;
	static bool was_hovered = false;
	float target = (idle < App::kBarShowMs || was_hovered) ? 1.0f : 0.0f;
	float dt = ImGui::GetIO().DeltaTime;
	alpha += (target - alpha) * std::min(1.0f, dt * (target > alpha ? 14.0f : 6.0f));
	if(alpha < 0.02f)
	{
		alpha = target > 0 ? alpha : 0;
		was_hovered = false;
		if(target == 0)
			return;
	}

	struct Item { const char *id, *icon, *label; };
	bool fs = app.IsFullscreen();
	bool stats = GetSettings().show_stats;
	Item items[] = {
		{ "##bfs", fs ? ICON_WINDOWED : ICON_FULLSCREEN, fs ? "Exit full screen" : "Full screen" },
		{ "##bset", ICON_SETTINGS, "Settings" },
		{ "##bstat", ICON_STATS, stats ? "Hide stats" : "Show stats" },
		{ "##bquit", ICON_CLOSE, "Disconnect" },
	};
	const int n = 4;
	float bw = S(44), pad = S(6);
	float w = bw * n + pad * 2, h = bw + pad * 2;
	ImVec2 ds = ImGui::GetIO().DisplaySize;
	ImVec2 pos(std::floor((ds.x - w) / 2), std::floor(S(16) - (1 - EaseOut(alpha)) * S(14)));
	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(ImVec2(w, h));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
	ImGui::Begin("##controlbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
		ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), IM_COL32(16, 16, 24, (int)(238 * alpha)), h / 2);
	{
		int v0 = dl->VtxBuffer.Size;
		dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), Col(ImVec4(1, 1, 1, 0.45f * alpha)), h / 2, 0, S(1));
		ShadeGradient(dl, v0, pos, ImVec2(pos.x + w, pos.y + h), CurrentTheme().accent, CurrentTheme().accent2);
	}
	int clicked = -1;
	// HDR badge to the left of the bar while HDR10 passthrough is active
	if(app.renderer.HdrOutput() && app.renderer.LastFrameHdr())
	{
		const char *txt = "HDR";
		ImVec2 ts = TextSize(app.fonts.strong, 12, txt);
		ImVec2 ba(pos.x - ts.x - S(30), pos.y + (h - S(26)) / 2), bb(pos.x - S(10), ba.y + S(26));
		ImDrawList *fg = ImGui::GetForegroundDrawList();
		fg->AddRectFilled(ba, bb, IM_COL32(18, 18, 22, (int)(238 * alpha)), S(13));
		{
			int v0 = fg->VtxBuffer.Size;
			fg->AddRect(ba, bb, Col(ImVec4(1, 1, 1, 0.8f * alpha)), S(13), 0, S(1));
			ShadeGradient(fg, v0, ba, bb, CurrentTheme().accent, CurrentTheme().accent2);
		}
		fg->AddText(app.fonts.strong, S(12), Snap(ImVec2((ba.x + bb.x - ts.x) / 2, (ba.y + bb.y - ts.y) / 2)),
			IM_COL32(255, 214, 102, (int)(255 * alpha)), txt);
	}
	// controller badge to the right of the bar: input light + battery (warns when none is connected)
	{
		auto pads = app.gamepads.GetStatus();
		const Gamepads::Status *ps = pads.empty() ? nullptr : &pads.front();
		std::string bat = ps ? BatteryText(*ps) : "None";
		bool has_bat = ps && (ps->battery >= 0 || ps->power == SDL_POWERSTATE_CHARGED);
		float bwid = S(12) + S(18) + S(8) + (has_bat ? S(22) + S(3) + S(6) : 0) +
			(ps && !has_bat ? TextSize(app.fonts.ui, 12, ps->wired ? ICON_USB : ICON_BT).x
			                : TextSize(app.fonts.strong, 12, bat.c_str()).x) + S(14);
		ImVec2 ba(pos.x + w + S(10), pos.y + (h - S(30)) / 2), bb(ba.x + bwid, ba.y + S(30));
		ImDrawList *fg = ImGui::GetForegroundDrawList();
		fg->AddRectFilled(ba, bb, IM_COL32(16, 16, 24, (int)(238 * alpha)), S(15));
		{
			int v0 = fg->VtxBuffer.Size;
			fg->AddRect(ba, bb, Col(ImVec4(1, 1, 1, 0.45f * alpha)), S(15), 0, S(1));
			ShadeGradient(fg, v0, ba, bb, CurrentTheme().accent, CurrentTheme().accent2);
		}
		float cy = (ba.y + bb.y) / 2, bx = ba.x + S(12);
		DrawPadIcon(fg, ImVec2(bx + S(9), cy), 15, ps, alpha);
		bx += S(18) + S(8);
		if(has_bat)
		{
			DrawBattery(fg, ImVec2(bx, std::floor(cy - S(5.5f))), S(22), S(11), *ps, alpha);
			bx += S(22) + S(3) + S(6);
		}
		const Theme &th = CurrentTheme();
		if(ps && !has_bat)
		{
			const char *ic = ps->wired ? ICON_USB : ICON_BT;
			ImVec2 is = TextSize(app.fonts.ui, 12, ic);
			fg->AddText(app.fonts.ui, S(12), Snap(ImVec2(bx, cy - is.y / 2 - S(1))), Col(ImVec4(0.94f, 0.94f, 0.96f, 1), 0.8f * alpha), ic);
		}
		else
		{
			ImVec2 ts = TextSize(app.fonts.strong, 12, bat.c_str());
			ImVec4 bc = !ps || (!Charging(*ps) && ps->battery >= 0 && ps->battery <= 15) ? th.bad : ImVec4(0.94f, 0.94f, 0.96f, 1);
			fg->AddText(app.fonts.strong, S(12), Snap(ImVec2(bx, cy - ts.y / 2)), Col(bc, alpha), bat.c_str());
		}
	}
	for(int i = 0; i < n; i++)
	{
		ImVec2 p(pos.x + pad + bw * i, pos.y + pad);
		ImGui::SetCursorScreenPos(p);
		if(ImGui::InvisibleButton(items[i].id, ImVec2(bw, bw)))
			clicked = i;
		ImGuiID bid = ImGui::GetItemID();
		float hv = Anim(bid, ImGui::IsItemHovered() ? 1.0f : 0.0f, 20);
		float pr = Anim(bid ^ 0x9E37, ImGui::IsItemActive() ? 1.0f : 0.0f, 32);
		float fl = Flash(bid, clicked == i);
		ImVec2 c(p.x + bw / 2, p.y + bw / 2);
		float rad = bw / 2 * (0.8f + 0.2f * hv) * (1 - 0.08f * pr);
		if(hv > 0.01f)
		{
			int v0 = dl->VtxBuffer.Size;
			dl->AddCircleFilled(c, rad, Col(ImVec4(1, 1, 1, hv * alpha)), 48);
			if(i == 3)   // disconnect: red
				ShadeGradient(dl, v0, ImVec2(c.x - rad, c.y - rad), ImVec2(c.x + rad, c.y + rad), ImVec4(0.96f, 0.33f, 0.36f, 1), ImVec4(0.80f, 0.12f, 0.30f, 1));
			else
				ShadeGradient(dl, v0, ImVec2(c.x - rad, c.y - rad), ImVec2(c.x + rad, c.y + rad), CurrentTheme().accent, CurrentTheme().accent2);
		}
		if(fl > 0)
			dl->AddCircleFilled(c, rad, IM_COL32(255, 255, 255, (int)(70 * fl * alpha)));
		if(hv > 0.01f)
		{
			// label under the bar, fades and drops in
			ImVec2 ts = TextSize(app.fonts.ui, 13, items[i].label);
			ImVec2 la(std::floor(c.x - ts.x / 2 - S(9)), pos.y + h + S(4) + S(4) * hv);
			ImDrawList *fg = ImGui::GetForegroundDrawList();
			fg->AddRectFilled(la, ImVec2(la.x + ts.x + S(18), la.y + ts.y + S(10)), IM_COL32(16, 16, 24, (int)(235 * alpha * hv)), S(8));
			fg->AddRect(la, ImVec2(la.x + ts.x + S(18), la.y + ts.y + S(10)), IM_COL32(255, 255, 255, (int)(30 * alpha * hv)), S(8), 0, S(1));
			fg->AddText(app.fonts.ui, S(13), ImVec2(la.x + S(9), la.y + S(5)), IM_COL32(240, 240, 245, (int)(255 * alpha * hv)), items[i].label);
		}
		float isz = 18 * (1 - 0.08f * pr);
		ImVec2 is = TextSize(app.fonts.ui, isz, items[i].icon);
		dl->AddText(app.fonts.ui, S(isz), ImVec2(std::floor(c.x - is.x / 2), std::floor(c.y - is.y / 2) - S(1)),
			IM_COL32(240, 240, 245, (int)((200 + 55 * hv) * alpha)), items[i].icon);
	}
	bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
	ImGui::End();
	ImGui::PopStyleVar(2);
	app.bar_hovered = hovered && alpha > 0.5f;
	was_hovered = app.bar_hovered;
	if(alpha < 0.5f)
		return;   // fading out: not clickable
	switch(clicked)
	{
		case 0: app.ToggleFullscreen(); break;
		case 1: app.SetMenu(true); break;
		case 2:
			GetSettings().show_stats = !stats;
			GetSettings().Save();
			break;
		case 3: app.Disconnect(false); break;
		default: break;
	}
}

void DrawStreamOverlay(App &app)
{
	float leave = app.LeaveProgress();
	if(leave > 0)
	{
		// Disconnect: the picture eases to black (sound fades with it in App), with a quiet status line
		ImVec2 ds = ImGui::GetIO().DisplaySize;
		ImDrawList *fg = ImGui::GetForegroundDrawList();
		float e = EaseOut(leave);
		fg->AddRectFilled(ImVec2(0, 0), ds, IM_COL32(4, 4, 8, (int)(255 * e)));
		const char *txt = app.LeavingToRest() ? "Putting your PS5 to rest" : "Disconnecting";
		ImVec2 ts = TextSize(app.fonts.ui, 17, txt);
		float a = std::clamp((leave - 0.25f) / 0.5f, 0.0f, 1.0f);
		fg->AddText(app.fonts.ui, S(17), ImVec2(std::floor((ds.x - ts.x) / 2), std::floor(ds.y / 2 - ts.y / 2)),
			IM_COL32(235, 235, 240, (int)(200 * a)), txt);
		return;
	}
	float sa = Anim(ImHashStr("##statsfade"), GetSettings().show_stats ? 1.0f : 0.0f, 14);
	if(sa > 0.01f)
		DrawStats(app, sa);
	DrawControlBar(app);
	// capture flash: a quick soft white pulse with a brand-coloured edge
	{
		double fa = (NowMs() - app.capture_flash) / 1000.0;
		if(app.capture_flash > 0 && fa < 0.45)
		{
			float k = (float)(1.0 - fa / 0.45);
			k = k * k;
			ImDrawList *fl = ImGui::GetForegroundDrawList();
			ImVec2 ds = ImGui::GetIO().DisplaySize;
			fl->AddRectFilled(ImVec2(0, 0), ds, Col(ImVec4(1, 1, 1, 0.16f * k)));
			int v0 = fl->VtxBuffer.Size;
			fl->AddRect(ImVec2(S(2), S(2)), ImVec2(ds.x - S(2), ds.y - S(2)), Col(ImVec4(1, 1, 1, 0.9f * k)), S(4), 0, S(4));
			ShadeGradient(fl, v0, ImVec2(0, 0), ds, CurrentTheme().accent, CurrentTheme().accent2);
		}
	}
	float m = Anim(ImHashStr("##menufade"), app.menu_open && !app.pin_request ? 1.0f : 0.0f, 16);
	if(app.pin_request)
		DrawPin(app);
	else if(m > 0.01f)
		DrawMenu(app, m);
	if(!app.pin_request)
		g_anim.erase(ImHashStr("##pinfade"));
	DrawToast(app);
}

} // namespace fp
