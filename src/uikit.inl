// FoxPlay UI kit: the look shared by the app and its setup program (motion helpers, glows, gradients,
// backdrop, logo, pill buttons, toggles). Textual include: the includer defines, before including,
//   static float UiKitScale();              // DPI scale
//   static ImFont *UiKitFont(bool strong);  // Segoe UI Variable regular / semibold
// and includes theme.h, textures.h, imgui_internal.h, <cmath>, <string>, <unordered_map>, <vector>.

static float S(float v) { return v * UiKitScale(); }

static void Font(ImFont *f, float size) { ImGui::PushFont(f, S(size)); }
static void PopFont() { ImGui::PopFont(); }

static ImVec2 TextSize(ImFont *f, float size, const char *t)
{
	return f->CalcTextSizeA(S(size), FLT_MAX, 0, t);
}

static void CenteredText(ImDrawList *dl, ImFont *f, float size, float cx, float y, ImU32 col, const char *t)
{
	ImVec2 ts = TextSize(f, size, t);
	dl->AddText(f, S(size), ImVec2(std::floor(cx - ts.x / 2), y), col, t);
}

// ---------------------------------------------------------------- motion helpers

static float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float EaseOut(float t) { t = Clamp01(t); return 1 - (1 - t) * (1 - t) * (1 - t); }
static ImVec4 Mix(const ImVec4 &a, const ImVec4 &b, float t)
{
	return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
static ImVec4 Lighten(const ImVec4 &c, float k)
{
	return k >= 0 ? Mix(c, ImVec4(1, 1, 1, c.w), k) : Mix(c, ImVec4(0, 0, 0, c.w), -k);
}

// Smoothly animated value per id (exponential approach; frame-rate independent)
static std::unordered_map<ImGuiID, float> g_anim;
static float Anim(ImGuiID id, float target, float speed = 16.0f)
{
	auto it = g_anim.find(id);
	if(it == g_anim.end())
	{
		g_anim[id] = target;
		return target;
	}
	float &v = it->second;
	float k = 1.0f - std::exp(-speed * ImGui::GetIO().DeltaTime);
	v += (target - v) * k;
	if(std::fabs(target - v) < 0.002f)
		v = target;
	return v;
}
static float AnimFrom(ImGuiID id, float target, float start, float speed = 16.0f)
{
	if(g_anim.find(id) == g_anim.end())
		g_anim[id] = start;
	return Anim(id, target, speed);
}

// Click flash: brief glow after a press
static std::unordered_map<ImGuiID, double> g_flash;
static float Flash(ImGuiID id, bool clicked, float ms = 380)
{
	double now = ImGui::GetTime() * 1000.0;
	if(clicked)
		g_flash[id] = now;
	auto it = g_flash.find(id);
	if(it == g_flash.end())
		return 0;
	float t = (float)((now - it->second) / ms);
	return t >= 1 ? 0 : (1 - t) * (1 - t);
}

// Smooth shadow: a feathered mesh (solid core + several rings fading to transparent) instead of
// stacked rectangles, so there's no banding or visible steps.
static void SoftShadow(ImDrawList *dl, ImVec2 a, ImVec2 b, float rounding, ImVec4 color, float spread, float yoff)
{
	if(color.w <= 0.003f || spread <= 0)
		return;
	color.w *= ImGui::GetStyle().Alpha;
	// core sits slightly inside the shape so the falloff starts under its edge
	float inset = spread * 0.35f;
	ImVec2 ca(a.x + inset, a.y + inset + yoff), cb(b.x - inset, b.y - inset + yoff);
	float r = std::max(0.0f, rounding - inset);
	dl->PathClear();
	dl->PathRect(ca, cb, r);
	std::vector<ImVec2> pts(dl->_Path.Data, dl->_Path.Data + dl->_Path.Size);
	dl->PathClear();
	int n = (int)pts.size();
	if(n < 3)
		return;
	// outward normals (polygon is convex; orientation from the signed area)
	float area = 0;
	for(int i = 0; i < n; i++)
	{
		const ImVec2 &p = pts[i], &q = pts[(i + 1) % n];
		area += p.x * q.y - q.x * p.y;
	}
	float sign = area > 0 ? 1.0f : -1.0f;
	std::vector<ImVec2> nrm(n);
	for(int i = 0; i < n; i++)
	{
		ImVec2 p0 = pts[(i + n - 1) % n], p1 = pts[i], p2 = pts[(i + 1) % n];
		ImVec2 e0(p1.x - p0.x, p1.y - p0.y), e1(p2.x - p1.x, p2.y - p1.y);
		ImVec2 n0(e0.y, -e0.x), n1(e1.y, -e1.x);
		float l0 = std::sqrt(n0.x * n0.x + n0.y * n0.y), l1 = std::sqrt(n1.x * n1.x + n1.y * n1.y);
		if(l0 > 0) { n0.x /= l0; n0.y /= l0; }
		if(l1 > 0) { n1.x /= l1; n1.y /= l1; }
		ImVec2 m((n0.x + n1.x) * 0.5f, (n0.y + n1.y) * 0.5f);
		float lm = std::sqrt(m.x * m.x + m.y * m.y);
		if(lm < 1e-4f) { m = n1; lm = 1; }
		float d = std::max(0.5f, lm);   // miter, so straight edges keep full width
		nrm[i] = ImVec2(sign * m.x / lm / d, sign * m.y / lm / d);
	}
	// rings: distance fraction -> alpha (approximates a gaussian)
	const float ring_d[] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
	const float ring_a[] = { 1.0f, 0.62f, 0.30f, 0.10f, 0.0f };
	const int rings = 5;
	ImVec2 uv = dl->_Data->TexUvWhitePixel;
	int vtx = n * rings + 1, idx = (n * 3) + (rings - 1) * n * 6;
	dl->PrimReserve(idx, vtx);
	ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
	ImU32 core = ImGui::ColorConvertFloat4ToU32(color);
	// centre vertex for the core fan
	dl->PrimWriteVtx(ImVec2((ca.x + cb.x) / 2, (ca.y + cb.y) / 2), uv, core);
	for(int r_i = 0; r_i < rings; r_i++)
	{
		ImVec4 c = color;
		c.w *= ring_a[r_i];
		ImU32 cu = ImGui::ColorConvertFloat4ToU32(c);
		float dist = spread * ring_d[r_i] * 1.6f;
		for(int i = 0; i < n; i++)
			dl->PrimWriteVtx(ImVec2(pts[i].x + nrm[i].x * dist, pts[i].y + nrm[i].y * dist), uv, cu);
	}
	for(int i = 0; i < n; i++)
	{
		dl->PrimWriteIdx(base);
		dl->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
		dl->PrimWriteIdx((ImDrawIdx)(base + 1 + (i + 1) % n));
	}
	for(int r_i = 0; r_i < rings - 1; r_i++)
	{
		ImDrawIdx in0 = (ImDrawIdx)(base + 1 + r_i * n), out0 = (ImDrawIdx)(base + 1 + (r_i + 1) * n);
		for(int i = 0; i < n; i++)
		{
			int j = (i + 1) % n;
			dl->PrimWriteIdx((ImDrawIdx)(in0 + i)); dl->PrimWriteIdx((ImDrawIdx)(out0 + i)); dl->PrimWriteIdx((ImDrawIdx)(out0 + j));
			dl->PrimWriteIdx((ImDrawIdx)(in0 + i)); dl->PrimWriteIdx((ImDrawIdx)(out0 + j)); dl->PrimWriteIdx((ImDrawIdx)(in0 + j));
		}
	}
}

static ImVec2 Snap(ImVec2 v) { return ImVec2(std::round(v.x), std::round(v.y)); }

// ---------------------------------------------------------------- colour effects

// Recolours everything drawn since vtx_start with a linear gradient (keeps each vertex's alpha, so AA edges stay smooth)
static void ShadeGradient(ImDrawList *dl, int vtx_start, ImVec2 p0, ImVec2 p1, const ImVec4 &c0, const ImVec4 &c1)
{
	float a = ImGui::GetStyle().Alpha;
	ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, vtx_start, dl->VtxBuffer.Size, p0, p1,
		ImGui::ColorConvertFloat4ToU32(ImVec4(c0.x, c0.y, c0.z, 1)), ImGui::ColorConvertFloat4ToU32(ImVec4(c1.x, c1.y, c1.z, 1)));
	(void)a;
}

static void GradientRect(ImDrawList *dl, ImVec2 a, ImVec2 b, float rounding, const ImVec4 &c0, const ImVec4 &c1, float alpha = 1)
{
	int v0 = dl->VtxBuffer.Size;
	dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, alpha)), rounding);
	ShadeGradient(dl, v0, a, ImVec2(b.x, b.y), c0, c1);
}

static void GradientText(ImDrawList *dl, ImFont *f, float size, ImVec2 pos, const char *text, const ImVec4 &c0, const ImVec4 &c1)
{
	int v0 = dl->VtxBuffer.Size;
	dl->AddText(f, size, pos, Col(ImVec4(1, 1, 1, 1)), text);
	ImVec2 ts = f->CalcTextSizeA(size, FLT_MAX, 0, text);
	ShadeGradient(dl, v0, pos, ImVec2(pos.x + ts.x, pos.y + ts.y), c0, c1);
}

// Soft radial light: bright core fading smoothly to nothing
static void RadialGlow(ImDrawList *dl, ImVec2 c, float r, ImVec4 col)
{
	col.w *= ImGui::GetStyle().Alpha;
	if(col.w <= 0.002f || r <= 1)
		return;
	const int N = 72;
	const float rd[] = { 0.0f, 0.22f, 0.45f, 0.7f, 1.0f };
	const float ra[] = { 1.0f, 0.78f, 0.42f, 0.14f, 0.0f };
	const int rings = 5;
	ImVec2 uv = dl->_Data->TexUvWhitePixel;
	dl->PrimReserve(N * 3 + (rings - 2) * N * 6, 1 + (rings - 1) * N);
	ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
	dl->PrimWriteVtx(c, uv, ImGui::ColorConvertFloat4ToU32(col));
	for(int k = 1; k < rings; k++)
	{
		ImVec4 cc = col;
		cc.w *= ra[k];
		ImU32 cu = ImGui::ColorConvertFloat4ToU32(cc);
		for(int i = 0; i < N; i++)
		{
			float ang = (float)i / N * 6.2831853f;
			dl->PrimWriteVtx(ImVec2(c.x + std::cos(ang) * r * rd[k], c.y + std::sin(ang) * r * rd[k]), uv, cu);
		}
	}
	for(int i = 0; i < N; i++)
	{
		dl->PrimWriteIdx(base);
		dl->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
		dl->PrimWriteIdx((ImDrawIdx)(base + 1 + (i + 1) % N));
	}
	for(int k = 1; k < rings - 1; k++)
	{
		ImDrawIdx in0 = (ImDrawIdx)(base + 1 + (k - 1) * N), out0 = (ImDrawIdx)(base + 1 + k * N);
		for(int i = 0; i < N; i++)
		{
			int j = (i + 1) % N;
			dl->PrimWriteIdx((ImDrawIdx)(in0 + i)); dl->PrimWriteIdx((ImDrawIdx)(out0 + i)); dl->PrimWriteIdx((ImDrawIdx)(out0 + j));
			dl->PrimWriteIdx((ImDrawIdx)(in0 + i)); dl->PrimWriteIdx((ImDrawIdx)(out0 + j)); dl->PrimWriteIdx((ImDrawIdx)(in0 + j));
		}
	}
}

// App backdrop: deep base with slowly drifting violet / blue / orange light fields and a faint dot grid
static void DrawBackdrop(ImDrawList *dl, ImVec2 ds)
{
	const Theme &t = CurrentTheme();
	float time = (float)ImGui::GetTime();
	if(t.dark)
		dl->AddRectFilledMultiColor(ImVec2(0, 0), ds, Col(ImVec4(0.055f, 0.055f, 0.10f, 1)), Col(ImVec4(0.055f, 0.055f, 0.10f, 1)),
			Col(ImVec4(0.03f, 0.03f, 0.05f, 1)), Col(ImVec4(0.03f, 0.03f, 0.05f, 1)));
	float k = t.dark ? 1.0f : 0.45f;
	float m = std::max(ds.x, ds.y);
	RadialGlow(dl, ImVec2(ds.x * (0.18f + 0.04f * std::sin(time * 0.21f)), ds.y * (0.22f + 0.05f * std::cos(time * 0.17f))), m * 0.62f,
		ImVec4(t.glow_a.x, t.glow_a.y, t.glow_a.z, 0.30f * k));
	RadialGlow(dl, ImVec2(ds.x * (0.82f + 0.04f * std::cos(time * 0.19f)), ds.y * (0.12f + 0.04f * std::sin(time * 0.23f))), m * 0.5f,
		ImVec4(t.glow_b.x, t.glow_b.y, t.glow_b.z, 0.24f * k));
	RadialGlow(dl, ImVec2(ds.x * (0.70f + 0.05f * std::sin(time * 0.15f)), ds.y * (1.02f + 0.03f * std::cos(time * 0.2f))), m * 0.55f,
		ImVec4(t.glow_c.x, t.glow_c.y, t.glow_c.z, 0.22f * k));
	// dot grid for texture
	float step = S(26);
	ImU32 dot = Col(t.text, t.dark ? 0.045f : 0.06f);
	for(float y = std::fmod(ds.y / 2, step); y < ds.y; y += step)
		for(float x = std::fmod(ds.x / 2, step); x < ds.x; x += step)
			dl->AddRectFilled(ImVec2(std::floor(x), std::floor(y)), ImVec2(std::floor(x) + S(1.5f), std::floor(y) + S(1.5f)), dot);
}

// FoxPlay logo (rendered from assets/logo.svg, embedded in the exe), with an optional soft glow behind it
static void LogoMark(ImDrawList *dl, ImVec2 o, float sz, float glow = 0.25f)
{
	const Theme &t = CurrentTheme();
	int px = (int)std::lround(sz);
	const UiImage &img = GetUiImageSized(px > 96 ? IMG_LOGO_256 : IMG_LOGO_96, px, px);
	o = ImVec2(std::round(o.x), std::round(o.y));
	if(glow > 0)
		RadialGlow(dl, ImVec2(o.x + sz / 2, o.y + sz * 0.55f), sz * 1.2f, ImVec4(t.accent2.x, t.accent2.y, t.accent2.z, glow));
	if(img)
		dl->AddImage(img.Id(), o, ImVec2(o.x + px, o.y + px), ImVec2(0, 0), ImVec2(1, 1), Col(ImVec4(1, 1, 1, 1)));
}

static bool NavFocused() { return ImGui::IsItemFocused() && ImGui::GetIO().NavVisible; }

static void FocusRing(ImDrawList *dl, ImVec2 a, ImVec2 b, float rounding, ImGuiID id)
{
	float f = Anim(id ^ 0x5F0C, NavFocused() ? 1.0f : 0.0f, 20);
	if(f <= 0.01f)
		return;
	float g = S(3) + (1 - f) * S(4);
	dl->AddRect(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), Col(CurrentTheme().text, f), rounding + g, 0, S(2));
}

// ---------------------------------------------------------------- widgets

// Rounded pill button with hover lift, press squeeze, click flash and an animated focus ring.
static bool BigButton(const char *id, const char *icon, const char *label, ImVec2 size, bool primary = true, float glow = 0)
{
	const Theme &t = CurrentTheme();
	ImVec2 p = ImGui::GetCursorScreenPos();
	bool clicked = ImGui::InvisibleButton(id, size);
	ImGuiID gid = ImGui::GetItemID();
	bool hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
	float h = Anim(gid, hov || NavFocused() ? 1.0f : 0.0f, 18);
	float pr = Anim(gid ^ 0x9E37, act ? 1.0f : 0.0f, 32);
	float fl = Flash(gid, clicked);
	ImDrawList *dl = ImGui::GetWindowDrawList();

	float sc = 1.0f - 0.03f * pr;
	ImVec2 c(p.x + size.x / 2, p.y + size.y / 2 - h * S(1) * (1 - pr));
	ImVec2 hs(size.x * sc / 2, size.y * sc / 2);
	ImVec2 a = Snap(ImVec2(c.x - hs.x, c.y - hs.y)), b = Snap(ImVec2(c.x + hs.x, c.y + hs.y));
	float r = std::floor((b.y - a.y) * 0.5f);

	ImVec4 base = primary ? t.accent : t.surface2;
	if(primary)
		SoftShadow(dl, a, b, r, ImVec4(t.accent2.x, t.accent2.y, t.accent2.z, 0.30f + 0.22f * h + glow), S(18 + 6 * h), S(6));
	if(primary)
	{
		float k = 0.10f * h - 0.06f * pr;
		GradientRect(dl, a, b, r, Lighten(t.accent, k), Lighten(t.accent2, k));
		// soft glossy sheen: white at the top fading to nothing by the middle (no hard edge)
		int v0 = dl->VtxBuffer.Size;
		dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, 0.16f + 0.06f * h)), r);
		float y0 = a.y, y1 = a.y + (b.y - a.y) * 0.62f;
		for(int i = v0; i < dl->VtxBuffer.Size; i++)
		{
			ImDrawVert &v = dl->VtxBuffer[i];
			float f = Clamp01((v.pos.y - y0) / (y1 - y0));
			f = 1 - f * f * (3 - 2 * f);   // smoothstep fade
			ImU32 al = (ImU32)(((v.col >> IM_COL32_A_SHIFT) & 0xFF) * f);
			v.col = (v.col & ~IM_COL32_A_MASK) | (al << IM_COL32_A_SHIFT);
		}
	}
	else
	{
		// glass: translucent fill + hairline; on hover the edge picks up the brand gradient
		dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, (t.dark ? 0.06f : 0.55f) + 0.05f * h - 0.03f * pr)), r);
		dl->AddRect(a, b, Col(ImVec4(1, 1, 1, t.dark ? 0.12f : 0.8f)), r, 0, S(1));
		if(h > 0.01f)
		{
			int v0 = dl->VtxBuffer.Size;
			dl->AddRect(a, b, Col(ImVec4(1, 1, 1, 0.85f * h)), r, 0, S(1.4f));
			ShadeGradient(dl, v0, a, b, t.accent, t.accent2);
		}
	}
	if(fl > 0)
		dl->AddRectFilled(a, b, Col(ImVec4(1, 1, 1, 0.22f * fl)), r);
	FocusRing(dl, a, b, r, gid);

	ImU32 tc = Col(primary ? t.accent_text : t.text);
	float fs = size.y > S(50) ? 22.0f : 15.0f;
	std::string text = std::string(icon ? icon : "") + (icon ? "  " : "") + label;
	ImVec2 ts = TextSize(UiKitFont(true), fs, text.c_str());
	dl->AddText(UiKitFont(true), S(fs), Snap(ImVec2(c.x - ts.x / 2, (a.y + b.y - ts.y) / 2)), tc, text.c_str());
	return clicked;
}

static bool IconButton(const char *id, const char *icon, const char *tip)
{
	const Theme &t = CurrentTheme();
	ImVec2 p = ImGui::GetCursorScreenPos();
	float sz = S(40);
	bool clicked = ImGui::InvisibleButton(id, ImVec2(sz, sz));
	ImGuiID gid = ImGui::GetItemID();
	float h = Anim(gid, ImGui::IsItemHovered() || NavFocused() ? 1.0f : 0.0f, 20);
	float pr = Anim(gid ^ 0x9E37, ImGui::IsItemActive() ? 1.0f : 0.0f, 32);
	float fl = Flash(gid, clicked);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImVec2 c(p.x + sz / 2, p.y + sz / 2);
	float rad = std::round(sz / 2 * (0.86f + 0.14f * h) * (1 - 0.06f * pr));
	if(h > 0.01f)
		dl->AddCircleFilled(c, rad, Col(t.surface2, h));
	if(fl > 0)
		dl->AddCircleFilled(c, rad, Col(t.accent, 0.35f * fl));
	FocusRing(dl, ImVec2(c.x - sz / 2, c.y - sz / 2), ImVec2(c.x + sz / 2, c.y + sz / 2), sz / 2, gid);
	if(tip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
		ImGui::SetTooltip("%s", tip);
	ImVec2 ts = TextSize(UiKitFont(false), 18, icon);
	dl->AddText(UiKitFont(false), S(18), ImVec2(std::floor(c.x - ts.x / 2), std::floor(c.y - ts.y / 2)), Col(t.text), icon);
	return clicked;
}

// Row background that lights up under the mouse (settings rows)
static void RowHover(ImDrawList *dl, ImVec2 a, ImVec2 b, ImGuiID id, bool hovered)
{
	float h = Anim(id ^ 0x40F1, hovered ? 1.0f : 0.0f, 18);
	if(h <= 0.01f)
		return;
#ifdef UIKIT_GLASS_ROWS
	// glass, like the secondary buttons: faint see-through fill + hairline that picks up the brand gradient
	const Theme &t = CurrentTheme();
	ImVec2 ra(a.x - S(10), a.y), rb(b.x + S(10), b.y);
	float r = std::floor((rb.y - ra.y) * 0.5f);
	dl->AddRectFilled(ra, rb, Col(ImVec4(1, 1, 1, (t.dark ? 0.05f : 0.35f) * h)), r);
	int v0 = dl->VtxBuffer.Size;
	dl->AddRect(ra, rb, Col(ImVec4(1, 1, 1, 0.55f * h)), r, 0, S(1));
	ShadeGradient(dl, v0, ra, rb, t.accent, t.accent2);
#else
	dl->AddRectFilled(ImVec2(a.x - S(10), a.y), ImVec2(b.x + S(10), b.y), Col(CurrentTheme().surface2, 0.55f * h), S(8));
#endif
}

static void RowLabel(ImDrawList *dl, ImVec2 p, float h, const char *label, const char *help, float alpha = 1)
{
	const Theme &t = CurrentTheme();
	dl->AddText(UiKitFont(false), S(15), ImVec2(p.x, p.y + (help ? S(7) : (h - S(20)) / 2)), Col(t.text, alpha), label);
	if(help)
		dl->AddText(UiKitFont(false), S(13), ImVec2(p.x, p.y + S(29)), Col(t.text_dim, alpha), help);
}

// Windows-style toggle switch with a sliding, stretching knob
static bool Toggle(const char *label, bool *v, const char *help = nullptr, bool enabled = true)
{
	const Theme &t = CurrentTheme();
	ImGui::PushID(label);
	ImVec2 p = ImGui::GetCursorScreenPos();
	float w = ImGui::GetContentRegionAvail().x;
	float h = S(help ? 54 : 40);
	ImGui::BeginDisabled(!enabled);
	bool clicked = ImGui::InvisibleButton("##t", ImVec2(w, h));
	ImGui::EndDisabled();
	ImGuiID gid = ImGui::GetItemID();
	if(clicked)
		*v = !*v;
	ImDrawList *dl = ImGui::GetWindowDrawList();
	float alpha = enabled ? 1.0f : 0.45f;
	RowHover(dl, p, ImVec2(p.x + w, p.y + h), gid, ImGui::IsItemHovered());
	RowLabel(dl, p, h, label, help, alpha);
	float on = Anim(gid, *v ? 1.0f : 0.0f, 18);
	float pr = Anim(gid ^ 0x9E37, ImGui::IsItemActive() ? 1.0f : 0.0f, 30);
	float hov = Anim(gid ^ 0x1234, ImGui::IsItemHovered() ? 1.0f : 0.0f, 20);
	float sw = S(42), sh = S(22);
	ImVec2 sp(p.x + w - sw - S(4), p.y + (h - sh) / 2);
	ImVec2 se(sp.x + sw, sp.y + sh);
	dl->AddRectFilled(sp, se, Col(t.surface2, alpha), sh / 2);
	if(on > 0.01f)
		GradientRect(dl, sp, se, sh / 2, t.accent, t.accent2, alpha * on);
	dl->AddRect(sp, se, Col(t.text_dim, alpha * (1 - on)), sh / 2, 0, S(1.2f));
	float kr = sh / 2 - S(5) + S(1.5f) * hov + S(1) * on;
	float stretch = S(5) * pr;
	float kx = sp.x + sh / 2 + (sw - sh) * on;
	ImVec4 kc = Mix(t.text_dim, t.accent_text, on);
	dl->AddRectFilled(ImVec2(kx - kr - stretch * on, sp.y + sh / 2 - kr), ImVec2(kx + kr + stretch * (1 - on), sp.y + sh / 2 + kr), Col(kc, alpha), kr);
	FocusRing(dl, sp, se, sh / 2, gid);
	ImGui::PopID();
	return clicked;
}

