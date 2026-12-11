// FoxPlay application: window, main loop, connection flow. UI drawing lives in ui.cpp.
#pragma once

#include "audio.h"
#include "consoles.h"
#include "discovery.h"
#include "gamepad.h"
#include "renderer.h"
#include "stream.h"

#include <SDL3/SDL.h>
#include <chiaki/regist.h>
#include "psn.h"
#include "updater.h"
#include "settings.h"
#include "capture.h"
#include <imgui.h>

#include <atomic>
#include <memory>
#include <vector>
#include <mutex>
#include <string>
#include <thread>

struct AVFrame;

namespace fp {

enum class Screen { Home, Settings, Register, Waking, Connecting, Streaming };

struct Fonts
{
	ImFont *ui = nullptr;      // Segoe UI Variable + Segoe Fluent Icons merged
	ImFont *strong = nullptr;  // semibold
};

struct PresentStats
{
	double fps = 0;
	double latency_ms = 0;     // frame received from network -> Present() returned (avg)
	double latency_max = 0;
	bool direct_flip = false;
	// accumulation
	int count = 0;
	double sum = 0, max = 0, window_start = 0;
};

// Where a frame's time goes, PS5 send -> on screen (1 s averages for the stats overlay)
struct LatencyStats
{
	double network = 0;    // one way, RTT / 2
	double arrive = 0;     // first -> last packet of a frame
	double decode = 0;
	double wait = 0;       // decoded -> handed to the display (Present)
	double display = 0;    // Present -> the refresh that shows it (DXGI frame statistics)
	bool display_known = false;
	double total = 0, total_p95 = 0;
	// accumulation (1 s window)
	int n = 0, nd = 0;
	double s_arrive = 0, s_decode = 0, s_wait = 0, s_display = 0;
	std::vector<float> totals;
	// whole session (logged when the stream ends)
	std::vector<float> session_totals;
	double ss_arrive = 0, ss_decode = 0, ss_wait = 0, ss_display = 0, ss_net = 0;
	uint64_t ss_n = 0, ss_nd = 0;
};

struct PendingPresent
{
	uint32_t id = 0;
	double presented = 0;     // QPC ms when Present() was called
	double pre_display = 0;   // network + arrive + decode + wait for this frame
};

class App
{
public:
	bool Init();
	int Run();
	void Shutdown();

	// ---- actions (UI thread) ----
	void Play();
	void Cancel();
	void Disconnect(bool rest_mode);       // fades picture + sound out, then ends the session
	float LeaveProgress() const;           // 0..1 while that fade runs, else 0
	bool LeavingToRest() const { return leaving_t > 0 && leaving_rest; }
	static constexpr double kLeaveMs = 380;
	void SetMenu(bool open);
	void ToggleFullscreen();
	void StartRegister(const std::string &ip, int target, const std::string &account_b64, const std::string &pin);
	void Toast(const std::string &msg, bool error = false);

	// ---- state read by the UI ----
	Screen screen = Screen::Home;
	Screen settings_return = Screen::Home;
	bool menu_open = false;
	bool pin_request = false;
	bool pin_incorrect = false;
	std::string status_line;          // waking / connecting progress text
	std::string toast;
	bool toast_error = false;
	double toast_until = 0;
	double toast_start = 0;
	double phase_start = 0;
	Console *SelectedConsole();
	bool SelectedHost(FoundHost *out);  // discovery state of the selected console
	double discovery_started = 0;
	std::atomic<int> regist_state{0};  // 0 idle, 1 running, 2 ok, 3 failed
	std::string regist_message;
	Psn psn;                            // "Sign in with PlayStation" + code-free pairing

	SDL_Window *window = nullptr;
	Renderer renderer;
	Discovery discovery;
	Gamepads gamepads;
	Updater updater;
	// game profile in use for this session (title id + name as the PS5 reported them at connect time)
	std::string session_title, session_game;
	const StreamOpts &Opts() { return GetSettings().For(stream ? session_title : std::string()); }
	Replay replay;
	void Screenshot();
	void SaveClip();
	double capture_flash = 0;           // when a screenshot/clip was taken (UI flash)
	std::mutex post_mutex;
	std::vector<std::pair<std::string, bool>> posted_toasts;   // from worker threads
	void PostToast(const std::string &msg, bool error) { std::lock_guard<std::mutex> l(post_mutex); posted_toasts.push_back({ msg, error }); }
	// why the last session ended, when it wasn't the user's choice (home shows it + a Reconnect button)
	enum class EndKind { None, PS5Closed, ConnectionLost, NoAnswer, InUse, PS5Problem, NeedsUpdate };
	struct EndInfo
	{
		EndKind kind = EndKind::None;
		std::string detail;        // extra words from the PS5, if any
		double played_s = 0;       // how long the session ran (0 = never got a picture)
		double at = 0;
	};
	EndInfo last_end;
	void EndUnexpected(ChiakiQuitReason r, const std::string &remote);
	bool update_install = false;        // user pressed Update: install as soon as the download is ready
	void UpdateNow();
	void WatchControllers();            // toasts: controller lost / back, battery low (while streaming)
	int pads_seen = -1;
	bool battery_warned = false;
	Audio audio;
	std::unique_ptr<Stream> stream;
	PresentStats pstats;
	LatencyStats lstats;
	Fonts fonts;
	float ui_scale = 1.0f;
	HWND hwnd = nullptr;
	bool InStreamSettings() const { return screen == Screen::Settings && settings_return == Screen::Streaming; }
	Decoder *ActiveDecoder();           // live stream's decoder, or the test-video decoder
	bool TestVideo() const { return test_decoder != nullptr; }
	bool IsFullscreen() const { return fullscreen; }
	double LastMouseMove() const { return last_mouse_move; }
	bool bar_hovered = false;
	double first_frame_ms = 0;          // when this session's first frame was shown
	bool hdr_reported = false;
	bool test_instance = false;           // mouse over the in-stream control bar (keeps it and the cursor visible)
	static constexpr double kBarShowMs = 2500;   // control bar + cursor stay this long after the mouse stops

private:
	void PumpEvents();
	void OnMouseMotion(float dx, float dy);
	void HandleKey(const SDL_KeyboardEvent &k);
	void UpdateFlow();
	void HandleStreamEvents();
	void Connect(const std::string &ip, bool internet = false);
public:
	bool session_internet = false;   // this session goes through PlayStation Network
	bool AwayFromHome();             // the selected PS5 isn't on this network, but can be reached over the internet
private:
	void EndStream(const std::string &message, bool error);
	void FinishDisconnect();
	void RenderFrame(bool streaming_frame);
	void LoadFonts();
	void SetFullscreen(bool on);
	static void RegistCb(ChiakiRegistEvent *e, void *user);
	void StartTestVideo(const char *path);
	void StopTestVideo();
	std::unique_ptr<Decoder> test_decoder;
	std::thread test_thread;
	std::atomic<bool> test_run{false};

	HANDLE frame_event = nullptr;
	HANDLE tick_timer = nullptr;
	AVFrame *current = nullptr;       // frame on screen
	double current_t = 0;
public:
	// smooth motion: an in-between frame is shown when a frame arrives, the real one half a frame later
	int smooth_phase = 0;        // what RenderFrame shows: 1 = in-between frame, else the real frame
	double smooth_due = 0;       // when to show the pending real frame (0 = none)
	double smooth_iv = 0;        // average time between decoded frames (ms)
	double smooth_last = 0;
	bool smooth_was = false;
	int smooth_gen = 0;          // generated frames this second (stats)
	double smooth_fps = 0;
	int RefreshHz();
	bool SmoothActive();
	void SmoothTestDump();
private:
	FrameTiming current_timing;
	PendingPresent pending[8];
	int pending_next = 0;
	void TrackDisplay();
	void LogLatencyReport();
	bool quit = false;
	double last_wake = 0;
	double ready_since = -1;
	std::string connect_ip;
	int connect_retries = 0;            // session request retries left for the current Play press
	double retry_at = 0;
	double disconnect_t = 0;            // live-check timing
	double leaving_t = 0;               // Disconnect fade start (ms), 0 = not leaving
	bool leaving_rest = false;                // when to retry (ms), 0 = none
	double last_mouse_move = 0;
	double motion_start = 0;
	float motion_acc = 0;
	bool cursor_hidden = false;
	bool fullscreen = false;
	ChiakiRegist regist{};
	bool regist_active = false;
	ChiakiRegisteredHost regist_result{};
	std::string regist_ip;
	double last_theme_check = 0;
};

App &TheApp();

// ui.cpp
void DrawUI(App &app);
void DrawStreamOverlay(App &app);

} // namespace fp
