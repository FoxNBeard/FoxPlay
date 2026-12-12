// User settings, stored as JSON in %APPDATA%\FoxPlay\settings.json.
#pragma once

#include <string>
#include <vector>

namespace fp {

enum class PresentMode { LowestLatency = 0, VSync = 1 };

// The settings a game profile can change: everything about the picture and how it's shown
struct StreamOpts
{
	int resolution = 1080;          // 1080 or 720
	int fps = 60;                   // 60 or 30
	int bitrate_kbps = 60000;
	bool h265 = true;               // HEVC: better quality per bit than H.264
	bool hdr = true;                // Auto: HDR10 stream when Windows HDR is on for the game's screen
	PresentMode present = PresentMode::LowestLatency;
	float sharpen = 0.0f;           // 0 = off, 1 = strong (contrast-adaptive, luma only)
	bool smooth = false;            // smooth motion: generated in-between frames (2x frame rate)
	void Clamp();
};

// Per-game settings, used automatically when that game is running on the PS5 at connect time
struct GameProfile
{
	std::string title_id;           // id: a PS title id if the console reports one (PS4 does), else made up
	std::string name;               // shown in the UI
	StreamOpts opts;
};

struct Settings
{
	StreamOpts opts;                // default stream settings (all games without a profile)
	std::vector<GameProfile> profiles;
	std::string active_profile;     // the profile Play uses (id), "" = default settings
	GameProfile *FindProfile(const std::string &title_id);
	const StreamOpts &For(const std::string &title_id);   // the profile's settings, or the defaults
	// display
	bool fullscreen = true;
	bool show_stats = false;
	// audio
	int audio_buffer_ms = 30;       // target queue; frames beyond 2x are dropped
	// controller
	bool dualsense_features = true; // haptics, adaptive triggers, lightbar
	float rumble_strength = 1.0f;   // haptics -> rumble fallback (wireless / non-DualSense)
	// misc
	std::string selected_console;   // MAC of the console the Play button uses
	bool auto_update = true;
	bool detailed_log = false;      // full connection detail in foxplay.log (for troubleshooting); off by default
	int view_button = 0;            // Xbox / other pads: View sends 0 = touchpad click, 1 = Create
	bool internet_play = true;      // connect through PlayStation Network when the PS5 isn't on this network
	int internet_bitrate_kbps = 15000;   // upper limit away from home (home upload speeds are the bottleneck)
	int replay_seconds = 0;         // instant replay length (0 = off, 15 / 30 / 60): keeps the stream to save clips        // check GitHub releases for a newer FoxPlay (at start, then every 6 hours)

	void Load();
	void Save() const;
};

Settings &GetSettings();

} // namespace fp
