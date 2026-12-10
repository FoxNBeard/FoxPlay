#include "settings.h"
#include "applog.h"

#include <json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

using nlohmann::json;

namespace fp {

static std::wstring SettingsPath() { return AppDataDir() + L"\\settings.json"; }

Settings &GetSettings()
{
	static Settings s;
	return s;
}

template<typename T> static void Get(const json &j, const char *k, T &v)
{
	if(j.contains(k))
	{
		try { v = j.at(k).get<T>(); } catch(...) {}
	}
}

void Settings::Load()
{
	std::ifstream f{std::filesystem::path(SettingsPath())};
	if(!f)
		return;
	json j;
	try { f >> j; } catch(...) { Log("settings.json is not valid JSON, using defaults"); return; }
	Get(j, "resolution", resolution);
	Get(j, "fps", fps);
	Get(j, "bitrate_kbps", bitrate_kbps);
	Get(j, "h265", h265);
	Get(j, "hdr", hdr);
	int pm = (int)present;
	Get(j, "present_mode", pm);
	present = pm == 1 ? PresentMode::VSync : PresentMode::LowestLatency;
	Get(j, "sharpen", sharpen);
	Get(j, "fullscreen", fullscreen);
	Get(j, "show_stats", show_stats);
	Get(j, "audio_buffer_ms", audio_buffer_ms);
	Get(j, "dualsense_features", dualsense_features);
	Get(j, "rumble_strength", rumble_strength);
	Get(j, "selected_console", selected_console);
	Get(j, "auto_update", auto_update);
	Get(j, "replay_seconds", replay_seconds);
	resolution = resolution == 720 ? 720 : 1080;
	fps = fps == 30 ? 30 : 60;
	bitrate_kbps = std::clamp(bitrate_kbps, 2000, 100000);
	sharpen = std::clamp(sharpen, 0.0f, 1.0f);
	audio_buffer_ms = std::clamp(audio_buffer_ms, 10, 200);
	rumble_strength = std::clamp(rumble_strength, 0.0f, 2.0f);
	if(replay_seconds != 0 && replay_seconds != 15 && replay_seconds != 30 && replay_seconds != 60)
		replay_seconds = 30;
}

void Settings::Save() const
{
	json j = {
		{"resolution", resolution}, {"fps", fps}, {"bitrate_kbps", bitrate_kbps}, {"h265", h265}, {"hdr", hdr},
		{"present_mode", (int)present}, {"sharpen", sharpen}, {"fullscreen", fullscreen},
		{"show_stats", show_stats}, {"audio_buffer_ms", audio_buffer_ms},
		{"dualsense_features", dualsense_features}, {"rumble_strength", rumble_strength},
		{"selected_console", selected_console}, {"auto_update", auto_update}, {"replay_seconds", replay_seconds},
	};
	std::wstring tmp = SettingsPath() + L".tmp";
	{
		std::ofstream f(std::filesystem::path(tmp), std::ios::trunc);
		f << j.dump(2);
	}
	_wremove(SettingsPath().c_str());
	_wrename(tmp.c_str(), SettingsPath().c_str());
}

} // namespace fp
