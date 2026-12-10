// Follows the Windows app theme (light/dark) and accent colour, re-checked live.
#pragma once

#include <imgui.h>

namespace fp {

struct Theme
{
	bool dark = true;
	ImVec4 accent{0.0f, 0.47f, 0.84f, 1.0f};
	ImVec4 accent_text{1, 1, 1, 1};   // readable text on the accent colour
	ImVec4 accent2{1, 0.18f, 0.47f, 1};  // gradient partner of accent (FoxPlay orange -> pink)
	ImVec4 glow_a, glow_b, glow_c;      // background colour fields
	ImVec4 bg, surface, surface2, text, text_dim, border, good, warn, bad;
};

const Theme &CurrentTheme();
bool RefreshTheme();          // true if it changed since the last call
void ApplyImGuiStyle(float scale);

inline ImU32 Col(const ImVec4 &c, float a = 1.0f) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * a)); }

} // namespace fp
