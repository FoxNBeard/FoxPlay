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

void StreamOpts::Clamp()
{
	resolution = resolution == 720 ? 720 : 1080;
	fps = fps == 30 ? 30 : 60;
	bitrate_kbps = std::clamp(bitrate_kbps, 2000, 100000);
	sharpen = std::clamp(sharpen, 0.0f, 1.0f);
}

static void ReadOpts(const json &j, StreamOpts &o)
{
	Get(j, "resolution", o.resolution);
	Get(j, "fps", o.fps);
	Get(j, "bitrate_kbps", o.bitrate_kbps);
	Get(j, "h265", o.h265);
	Get(j, "hdr", o.hdr);
	int pm = (int)o.present;
	Get(j, "present_mode", pm);
	o.present = pm == 1 ? PresentMode::VSync : PresentMode::LowestLatency;
	Get(j, "sharpen", o.sharpen);
	Get(j, "smooth_motion", o.smooth);
	o.Clamp();
}

static void WriteOpts(json &j, const StreamOpts &o)
{
	j["resolution"] = o.resolution;
	j["fps"] = o.fps;
	j["bitrate_kbps"] = o.bitrate_kbps;
	j["h265"] = o.h265;
	j["hdr"] = o.hdr;
	j["present_mode"] = (int)o.present;
	j["sharpen"] = o.sharpen;
	j["smooth_motion"] = o.smooth;
}

GameProfile *Settings::FindProfile(const std::string &title_id)
{
	if(title_id.empty())
		return nullptr;
	for(auto &p : profiles)
		if(p.title_id == title_id)
			return &p;
	return nullptr;
}

const StreamOpts &Settings::For(const std::string &title_id)
{
	GameProfile *p = FindProfile(title_id);
	return p ? p->opts : opts;
}

void Settings::Load()
{
	std::ifstream f{std::filesystem::path(SettingsPath())};
	if(!f)
		return;
	json j;
	try { f >> j; } catch(...) { Log("settings.json is not valid JSON, using defaults"); return; }
	ReadOpts(j, opts);
	profiles.clear();
	if(j.contains("game_profiles") && j["game_profiles"].is_array())
		for(auto &pj : j["game_profiles"])
		{
			GameProfile p;
			p.opts = opts;
			Get(pj, "title_id", p.title_id);
			Get(pj, "name", p.name);
			ReadOpts(pj, p.opts);
			if(!p.title_id.empty() && !FindProfile(p.title_id))
				profiles.push_back(p);
		}
	Get(j, "fullscreen", fullscreen);
	Get(j, "show_stats", show_stats);
	Get(j, "audio_buffer_ms", audio_buffer_ms);
	Get(j, "dualsense_features", dualsense_features);
	Get(j, "rumble_strength", rumble_strength);
	Get(j, "selected_console", selected_console);
	Get(j, "auto_update", auto_update);
	Get(j, "replay_seconds", replay_seconds);
	Get(j, "internet_play", internet_play);
	Get(j, "view_button", view_button);
	Get(j, "detailed_logging", detailed_log);
	view_button = view_button == 1 ? 1 : 0;
	Get(j, "internet_bitrate_kbps", internet_bitrate_kbps);
	internet_bitrate_kbps = std::clamp(internet_bitrate_kbps, 3000, 50000);
	Get(j, "active_profile", active_profile);
	audio_buffer_ms = std::clamp(audio_buffer_ms, 10, 200);
	rumble_strength = std::clamp(rumble_strength, 0.0f, 2.0f);
	if(replay_seconds != 0 && replay_seconds != 15 && replay_seconds != 30 && replay_seconds != 60)
		replay_seconds = 30;
}

void Settings::Save() const
{
	json j = {
		{"fullscreen", fullscreen},
		{"show_stats", show_stats}, {"audio_buffer_ms", audio_buffer_ms},
		{"dualsense_features", dualsense_features}, {"rumble_strength", rumble_strength},
		{"selected_console", selected_console}, {"auto_update", auto_update}, {"replay_seconds", replay_seconds}, {"active_profile", active_profile},
		{"internet_play", internet_play}, {"view_button", view_button}, {"detailed_logging", detailed_log}, {"internet_bitrate_kbps", internet_bitrate_kbps},
	};
	WriteOpts(j, opts);
	json pa = json::array();
	for(auto &p : profiles)
	{
		json pj = { {"title_id", p.title_id}, {"name", p.name} };
		WriteOpts(pj, p.opts);
		pa.push_back(pj);
	}
	j["game_profiles"] = pa;
	std::wstring tmp = SettingsPath() + L".tmp";
	{
		std::ofstream f(std::filesystem::path(tmp), std::ios::trunc);
		f << j.dump(2);
	}
	_wremove(SettingsPath().c_str());
	_wrename(tmp.c_str(), SettingsPath().c_str());
}

} // namespace fp
