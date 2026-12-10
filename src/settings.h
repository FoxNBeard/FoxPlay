// User settings, stored as JSON in %APPDATA%\FoxPlay\settings.json.
#pragma once

#include <string>

namespace fp {

enum class PresentMode { LowestLatency = 0, VSync = 1 };

struct Settings
{
	// stream
	int resolution = 1080;          // 1080 or 720
	int fps = 60;                   // 60 or 30
	int bitrate_kbps = 60000;
	bool h265 = true;               // HEVC: better quality per bit than H.264
	bool hdr = true;                // Auto: HDR10 stream when Windows HDR is on for the game's screen
	// display
	PresentMode present = PresentMode::LowestLatency;
	float sharpen = 0.0f;           // 0 = off, 1 = strong (contrast-adaptive, luma only)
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
	int replay_seconds = 0;         // instant replay length (0 = off, 15 / 30 / 60): keeps the stream to save clips        // check GitHub releases for a newer FoxPlay (at start, then every 6 hours)

	void Load();
	void Save() const;
};

Settings &GetSettings();

} // namespace fp
