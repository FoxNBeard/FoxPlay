#include "app.h"
#include "applog.h"
#include "settings.h"
#include "textures.h"
#include "theme.h"

#include <algorithm>
#include <string>
#include <imgui_impl_dx11.h>
#include <imgui_impl_sdl3.h>

#include <chiaki/base64.h>
#include <chiaki/common.h>

#include <avrt.h>
#include <dwmapi.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
}

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace fp {

App &TheApp()
{
	static App app;
	return app;
}

static void SetDarkTitleBar(HWND hwnd, bool dark)
{
	BOOL v = dark;
	DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &v, sizeof(v));
}

bool App::Init()
{
	LogInit();
	Log("FoxPlay %s starting", FOXPLAY_VERSION);
	GetSettings().Load();
	ChiakiDetailedLog(GetSettings().detailed_log);
	LoadConsoles();
	chiaki_lib_init();

	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");        // FoxPlay logo in the title bar / taskbar
	SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
	SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "256");
	SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
	// test instances (env hooks) never read controllers and never connect, so they can't touch a real session
	test_instance = TestEnv("FOXPLAY_TEST_VIDEO") || TestEnv("FOXPLAY_SCREEN");
	if(!test_instance)
		updater.CleanOldDownloads();
	if(TestEnv("FOXPLAY_TEST_PROFILE"))
	{
		// test hook: an in-memory game profile for the made-up console's game (never saved)
		GameProfile gp;
		gp.title_id = "PPSA01325";
		gp.name = "Astro Bot";
		gp.opts = GetSettings().opts;
		gp.opts.fps = 60;
		gp.opts.bitrate_kbps = 80000;
		gp.opts.present = PresentMode::VSync;
		GetSettings().profiles.push_back(gp);
		GetSettings().active_profile = gp.title_id;
		if(!strcmp(TestEnv("FOXPLAY_TEST_PROFILE"), "save"))
			GetSettings().Save();   // test hook: round-trip check (the test restores settings.json afterwards)
	}
	if(const char *te = TestEnv("FOXPLAY_TEST_ENDED"))
	{
		// test hook: pretend a session just ended unexpectedly (1 = PS5 closed it, 2 = connection lost, ...)
		last_end.kind = (EndKind)atoi(te);
		last_end.played_s = 4860;
		last_end.at = NowMs();
	}
	bool vpad_test = TestEnv("FOXPLAY_TEST_VPAD") != nullptr;
	if(vpad_test)
		SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, "0x045E/0x0B13");   // test: only the virtual pad, never a real one
	if(!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | (test_instance && !vpad_test ? 0 : SDL_INIT_GAMEPAD)))
	{
		Log("SDL_Init failed: %s", SDL_GetError());
		return false;
	}
	float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
	ui_scale = scale > 0.5f ? scale : 1.0f;
	window = SDL_CreateWindow(test_instance ? "FoxPlay Test" : "FoxPlay", (int)(1280 * ui_scale), (int)(760 * ui_scale),
		SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
	if(!window)
	{
		Log("SDL_CreateWindow failed: %s", SDL_GetError());
		return false;
	}
	SDL_SetWindowMinimumSize(window, (int)(880 * ui_scale), (int)(600 * ui_scale));
	hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
	RefreshTheme();
	SetDarkTitleBar(hwnd, CurrentTheme().dark);
	if(!renderer.Init(hwnd))
		return false;
	{
		DisplayInfo di = renderer.QueryDisplay();
		Log("Display %s: Windows HDR %s, SDR white %.0f nits, peak %.0f nits", di.name.c_str(), di.hdr ? "on" : "off",
			di.sdr_white_nits, di.max_nits);
	}

	frame_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	tick_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	LoadFonts();
	ApplyImGuiStyle(ui_scale);
	ImGui_ImplSDL3_InitForD3D(window);
	ImGui_ImplDX11_Init(renderer.Device(), renderer.Context());
	LoadUiImages(renderer.Device());

	Settings &s = GetSettings();
	if(!Consoles().empty() && !FindConsole(s.selected_console))
	{
		s.selected_console = Consoles().front().mac;
		s.Save();
	}
	discovery.Start();
	discovery_started = NowMs();

	if(const char *tv = TestEnv("FOXPLAY_TEST_VIDEO"))
		StartTestVideo(tv);
	if(TestEnv("FOXPLAY_TEST_HDR_OUT"))
		renderer.SetHdrOutput(true);
	// test hook: open a screen directly (used for screenshots)
	if(const char *ts = TestEnv("FOXPLAY_SCREEN"))
	{
		if(!strcmp(ts, "settings")) screen = Screen::Settings;
		else if(!strcmp(ts, "register")) screen = Screen::Register;
		else if(!strcmp(ts, "menu")) menu_open = true;
		else if(!strcmp(ts, "streamsettings")) { menu_open = true; settings_return = Screen::Streaming; screen = Screen::Settings; }
		else if(!strcmp(ts, "waking")) { screen = Screen::Waking; status_line = "Waking your PS5"; phase_start = NowMs() + 1e9; }
	}

	DWORD task = 0;
	if(!AvSetMmThreadCharacteristicsW(L"Games", &task))
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
	RenderFrame(false);   // first frame is ready before the window appears (no black flash)
	SDL_ShowWindow(window);
	return true;
}

void App::LoadFonts()
{
	ImGuiIO &io = ImGui::GetIO();
	const char *ui = "C:\\Windows\\Fonts\\SegUIVar.ttf";
	if(GetFileAttributesA(ui) == INVALID_FILE_ATTRIBUTES)
		ui = "C:\\Windows\\Fonts\\segoeui.ttf";
	const char *sb = "C:\\Windows\\Fonts\\seguisb.ttf";
	const char *icons = "C:\\Windows\\Fonts\\SegoeIcons.ttf";
	if(GetFileAttributesA(icons) == INVALID_FILE_ATTRIBUTES)
		icons = "C:\\Windows\\Fonts\\segmdl2.ttf";
	float base = 16.0f * ui_scale;
	ImFontConfig cfg;
	cfg.OversampleH = 2;
	fonts.ui = io.Fonts->AddFontFromFileTTF(ui, base, &cfg);
	ImFontConfig merge;
	merge.MergeMode = true;
	merge.GlyphOffset = ImVec2(0, 2 * ui_scale);
	io.Fonts->AddFontFromFileTTF(icons, base, &merge);
	fonts.strong = io.Fonts->AddFontFromFileTTF(sb, base, &cfg);
	io.Fonts->AddFontFromFileTTF(icons, base, &merge);
	if(!fonts.ui)
		fonts.ui = io.Fonts->AddFontDefault();
	if(!fonts.strong)
		fonts.strong = fonts.ui;
}

Decoder *App::ActiveDecoder()
{
	if(stream)
		return &stream->Dec();
	return test_decoder.get();
}

// Plays a raw H.265 file through the real decoder + presenter at 60 fps (no console needed).
void App::StartTestVideo(const char *path)
{
	std::ifstream f(path, std::ios::binary);
	if(!f)
	{
		Log("Test video not found: %s", path);
		return;
	}
	auto data = std::make_shared<std::vector<uint8_t>>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	test_decoder = std::make_unique<Decoder>();
	if(!test_decoder->Init(&renderer, true, frame_event))
	{
		test_decoder.reset();
		return;
	}
	test_run = true;
	screen = Screen::Streaming;
	last_mouse_move = NowMs() + 4000;   // show the control bar at start (screenshots)
	GetSettings().show_stats = true;   // in memory only
	if(TestEnv("FOXPLAY_TEST_SMOOTH"))
		GetSettings().opts.smooth = true;   // in memory only
	if(TestEnv("FOXPLAY_TEST_FULLSCREEN"))
		SetFullscreen(true);
	pstats.window_start = NowMs();
	Decoder *dec = test_decoder.get();
	replay.Reset(TestEnv("FOXPLAY_TEST_REPLAY") ? atoi(TestEnv("FOXPLAY_TEST_REPLAY")) : GetSettings().replay_seconds);
	replay.SetFormat(true, strstr(path, "hdr") != nullptr, 1920, 1080);
	std::shared_ptr<std::vector<uint8_t>> apk;
	if(const char *ta = TestEnv("FOXPLAY_TEST_AUDIO"))
	{
		// test hook: length-prefixed Opus packets (10 ms each) fed to Instant replay alongside the video
		std::ifstream af(ta, std::ios::binary);
		apk = std::make_shared<std::vector<uint8_t>>((std::istreambuf_iterator<char>(af)), std::istreambuf_iterator<char>());
		replay.PushAudioHeader(2, 48000, 480);
	}
	test_thread = std::thread([this, data, dec, apk] {
		size_t apos = 0;
		double anext = NowMs();
		const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HEVC);
		AVCodecContext *pc = avcodec_alloc_context3(codec);
		AVCodecParserContext *parser = av_parser_init(AV_CODEC_ID_HEVC);
		HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
		double next = NowMs();
		std::vector<uint8_t> pkt;
		while(test_run)
		{
			const uint8_t *in = data->data();
			size_t left = data->size();
			while(test_run && left > 0)
			{
				uint8_t *out = nullptr;
				int out_size = 0;
				int used = av_parser_parse2(parser, pc, &out, &out_size, in, (int)std::min<size_t>(left, 65536), AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
				in += used;
				left -= used;
				if(out_size <= 0)
					continue;
				pkt.assign(out, out + out_size);
				pkt.resize(out_size + AV_INPUT_BUFFER_PADDING_SIZE, 0);
				next += 1000.0 / (TestEnv("FOXPLAY_TEST_FPS") ? atof(TestEnv("FOXPLAY_TEST_FPS")) : 60.0);
				double wait = next - NowMs();
				if(wait < -50)
					next = NowMs();   // started late (decoder setup): don't burst to catch up
				if(wait > 0)
				{
					LARGE_INTEGER due;
					due.QuadPart = -(LONGLONG)(wait * 10000);
					SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
					WaitForSingleObject(timer, 100);
				}
				if(TestEnv("FOXPLAY_TEST_STRIP_PARAMS"))
				{
					// test hook: behave like the PS5 (parameter sets with the first picture only)
					static bool first = true;
					std::vector<uint8_t> o;
					const uint8_t *b = pkt.data();
					size_t n = (size_t)out_size, i = 0;
					std::vector<size_t> st;
					for(size_t j = 0; j + 3 <= n; j++)
						if(!b[j] && !b[j + 1] && b[j + 2] == 1)
						{
							st.push_back(j >= 1 && !b[j - 1] ? j - 1 : j);
							j += 2;
						}
					for(size_t k = 0; k < st.size(); k++)
					{
						size_t a0 = st[k], e = k + 1 < st.size() ? st[k + 1] : n;
						size_t hp = a0 + (b[a0 + 2] == 1 ? 3 : 4);
						int t = (b[hp] >> 1) & 0x3f;
						if(t < 32 || t > 34)
							o.insert(o.end(), b + a0, b + e);
						else if(first)
							replay.PushVideo(b + a0, e - a0);   // like the PS5: parameter sets in their own packet first
					}
					(void)i;
					first = false;
					replay.PushVideo(o.data(), o.size());
				}
				else
					replay.PushVideo(pkt.data(), (size_t)out_size);
				while(apk && NowMs() >= anext)
				{
					if(apos + 2 > apk->size())
						apos = 0;
					size_t n = (*apk)[apos] | ((*apk)[apos + 1] << 8);
					replay.PushAudio(apk->data() + apos + 2, n);
					apos += 2 + n;
					anext += 10.0;
				}
				dec->Push(pkt.data(), (size_t)out_size, 0, false);
			}
			av_parser_close(parser);
			parser = av_parser_init(AV_CODEC_ID_HEVC);
		}
		av_parser_close(parser);
		avcodec_free_context(&pc);
		CloseHandle(timer);
	});
	Log("Test video: %s (%zu bytes)", path, data->size());
}

void App::StopTestVideo()
{
	LogLatencyReport();
	test_run = false;
	if(test_thread.joinable())
		test_thread.join();
	if(test_decoder)
	{
		test_decoder->Shutdown();
		test_decoder.reset();
	}
}

void App::Shutdown()
{
	StopTestVideo();
	if(stream)
		EndStream("", false);
	discovery.Stop();
	if(regist_active)
	{
		chiaki_regist_stop(&regist);
		chiaki_regist_fini(&regist);
	}
	if(current)
		av_frame_free(&current);
	FreeUiImages();
	ImGui_ImplDX11_Shutdown();
	ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
	renderer.Shutdown();
	if(window)
		SDL_DestroyWindow(window);
	SDL_Quit();
	Log("FoxPlay closed");
}

Console *App::SelectedConsole()
{
	if(TestEnv("FOXPLAY_TEST_CONSOLE"))
	{
		// developer hook: a made-up paired PS5 for screenshots (never saved)
		static Console fake = [] { Console f; f.nickname = "PS5"; f.mac = "000000000000"; f.target = 1000100; f.last_ip = "192.0.2.10"; return f; }();
		return &fake;
	}
	Console *c = FindConsole(GetSettings().selected_console);
	if(!c && !Consoles().empty())
		c = &Consoles().front();
	return c;
}

bool App::SelectedHost(FoundHost *out)
{
	Console *c = SelectedConsole();
	if(c && TestEnv("FOXPLAY_TEST_CONSOLE") && !strcmp(TestEnv("FOXPLAY_TEST_CONSOLE"), "away"))
		return false;   // test hook: the PS5 isn't on this network
	if(c && TestEnv("FOXPLAY_TEST_CONSOLE"))
	{
		out->mac = c->mac; out->ip = "192.0.2.10"; out->name = "PS5";
		out->running_titleid = "PPSA01325";
		out->running_app = "Astro Bot";
		out->state = !strcmp(TestEnv("FOXPLAY_TEST_CONSOLE"), "rest") ? HostState::Standby : HostState::Ready;
		return true;
	}
	return c && discovery.Find(c->mac, out);
}

void App::Toast(const std::string &msg, bool error)
{
	toast = msg;
	toast_error = error;
	toast_start = NowMs();
	toast_until = toast_start + (error ? 9000 : 5000);
	Log("%s: %s", error ? "Error" : "Info", msg.c_str());
}

// ---------------------------------------------------------------- flow

void App::Play()
{
	if(screen != Screen::Home || test_instance)
		return;
	last_end = EndInfo();
	Console *c = SelectedConsole();
	if(!c)
	{
		screen = Screen::Register;
		return;
	}
	connect_retries = 2;
	retry_at = 0;
	FoundHost h;
	bool found = discovery.Find(c->mac, &h);
	if(AwayFromHome())
	{
		Connect("", true);   // not on this network: through PlayStation Network
		return;
	}
	if(found && h.state == HostState::Ready)
	{
		Connect(h.ip);
		return;
	}
	std::string ip = found ? h.ip : c->last_ip;
	if(ip.empty())
	{
		Toast("Your PS5 isn't on the network. Turn it on (or put it in rest mode) and try again.", true);
		return;
	}
	uint64_t cred = 0;
	if(!WakeCredential(*c, &cred))
	{
		Toast("This pairing can't wake the PS5. Turn it on with the controller, then press Play.", true);
		return;
	}
	discovery.Wake(ip, cred, chiaki_target_is_ps5((ChiakiTarget)c->target));
	last_wake = NowMs();
	ready_since = -1;
	connect_ip = ip;
	phase_start = NowMs();
	status_line = found ? "Waking your PS5" : "Trying to wake your PS5";
	screen = Screen::Waking;
}

bool App::AwayFromHome()
{
	const Settings &s = GetSettings();
	if(!s.internet_play || !PsnSignedIn())
		return false;
	if(TestEnv("FOXPLAY_FORCE_INTERNET"))
		return true;   // test hook: use the internet route even at home
	Console *c = SelectedConsole();
	FoundHost h;
	return c && !SelectedHost(&h) && NowMs() - discovery_started > 3000;
}

void App::Cancel()
{
	if(screen == Screen::Waking)
		screen = Screen::Home;
	else if(screen == Screen::Connecting)
		EndStream("", false);
}

void App::Connect(const std::string &ip, bool internet)
{
	session_internet = internet;
	Console *c = SelectedConsole();
	if(!c)
		return;
	const Settings &s = GetSettings();
	audio.SetBufferMs(s.audio_buffer_ms);
	if(s.dualsense_features)
		audio.OpenHaptics();
	std::string err;
	bool ok;
	{
		stream = std::make_unique<Stream>();
		DisplayInfo di = renderer.QueryDisplay();
		Log("Display %s: Windows HDR %s, SDR white %.0f nits, peak %.0f nits", di.name.c_str(), di.hdr ? "on" : "off",
			di.sdr_white_nits, di.max_nits);
		replay.Reset(s.replay_seconds);
		renderer.SmoothReset();   // never blend with the previous session's last frame
		smooth_iv = smooth_last = smooth_due = 0;
		// per-game profile: whatever the PS5 reports as running right now
		FoundHost h;
		session_title.clear();
		session_game.clear();
		if(discovery.Find(c->mac, &h))
		{
			session_title = h.running_titleid;
			session_game = h.running_app;
		}
		// the PS5 doesn't announce its game (a PS4 does): use the profile picked on the home screen
		if(!GetSettings().FindProfile(session_title))
			session_title = GetSettings().active_profile;
		GameProfile *gp = GetSettings().FindProfile(session_title);
		const StreamOpts &o = GetSettings().For(session_title);
		Log("Profile: %s", gp ? gp->name.c_str() : "default");
		if(internet)
		{
			StreamOpts io = o;
			io.bitrate_kbps = std::min(o.bitrate_kbps, s.internet_bitrate_kbps);   // home upload is the limit
			ok = stream->StartInternet(*c, &renderer, &audio, frame_event, io, io.hdr && di.hdr, &err, &replay);
		}
		else
			ok = stream->Start(*c, ip, &renderer, &audio, frame_event, o, o.hdr && di.hdr, &err, &replay);
		if(!ok)
			stream.reset();
	}
	if(!ok)
	{
		audio.CloseHaptics();
		screen = Screen::Home;
		Toast(err, true);
		return;
	}
	if(!internet && c->last_ip != ip)
	{
		c->last_ip = ip;
		SaveConsoles();
	}
	discovery.Stop();   // no discovery pings while streaming
	status_line = internet ? "Connecting over the internet" : "Connecting";
	phase_start = NowMs();
	screen = Screen::Connecting;
}

void App::Disconnect(bool rest_mode)
{
	if(!stream || leaving_t > 0)
		return;
	if(disconnect_t == 0)
		disconnect_t = NowMs();
	// leave gracefully: stop sending input, close the menu, then fade picture and sound out (UpdateFlow
	// finishes the job). The game keeps running on the PS5, like with Sony's app.
	leaving_t = NowMs();
	leaving_rest = rest_mode;
	SetMenu(false);
	pin_request = false;
	gamepads.SetSuppressed(true);   // after SetMenu, which un-suppresses
	stream->SetController(gamepads.State());
	gamepads.ClearTriggerEffects();
	gamepads.Rumble(0, 0);
	cursor_hidden = true;
}

float App::LeaveProgress() const
{
	if(leaving_t <= 0)
		return 0;
	return (float)std::clamp((NowMs() - leaving_t) / kLeaveMs, 0.0, 1.0);
}

void App::FinishDisconnect()
{
	bool rest = leaving_rest;
	leaving_t = 0;
	if(!stream)
		return;
	std::string name;
	if(Console *c = SelectedConsole())
		name = c->nickname;
	last_end = EndInfo();
	if(rest)
		stream->GoToBed();
	stream->Stop();
	EndStream(rest ? "PS5 is going into rest mode." : (name.empty() ? "Disconnected." : "Disconnected from " + name + "."), false);
	audio.SetGain(1.0f);
}

// Match DXGI's "this present reached the screen at vblank X" report to the frames we presented.
void App::TrackDisplay()
{
	LatencyStats &L = lstats;
	uint32_t id = 0;
	double vblank = 0;
	bool known = renderer.LastDisplayed(&id, &vblank);
	double now = NowMs();
	for(PendingPresent &p : pending)
	{
		if(p.presented == 0)
			continue;
		if(known && p.id == id)
		{
			// with tearing the flip happens mid-refresh, so the reported vblank can precede Present: that's ~0 wait
			double display = std::clamp(vblank - p.presented, 0.0, 100.0);
			L.s_display += display;
			L.nd++;
			L.ss_display += display;
			L.ss_nd++;
			L.totals.push_back((float)(p.pre_display + display));
			L.session_totals.push_back((float)(p.pre_display + display));
			p.presented = 0;
		}
		else if(now - p.presented > 100 || (known && (int32_t)(id - p.id) > 0))
		{
			// replaced before a refresh showed it, or DXGI can't report. Only count it when DXGI never
			// reports (composed window): otherwise these partial numbers would pull the percentiles down
			if(L.ss_nd == 0)
			{
				L.totals.push_back((float)p.pre_display);
				L.session_totals.push_back((float)p.pre_display);
			}
			p.presented = 0;
		}
	}
}

void App::LogLatencyReport()
{
	LatencyStats &L = lstats;
	if(L.ss_n == 0)
		return;
	std::vector<float> &v = L.session_totals;
	auto pct = [&](int q) {
		if(v.empty())
			return 0.0f;
		size_t k = std::min(v.size() - 1, v.size() * q / 100);
		std::nth_element(v.begin(), v.begin() + k, v.end());
		return v[k];
	};
	double n = (double)L.ss_n;
	float p50 = pct(50), p95 = pct(95), p99 = pct(99);
	Log("Latency report (%llu frames, %s): PS5 send -> on screen median %.1f ms, p95 %.1f, p99 %.1f | "
		"avg network %.1f, arrive %.1f, decode %.2f, wait %.2f, display %s",
		(unsigned long long)L.ss_n, Opts().present == PresentMode::LowestLatency ? "lowest latency" : "vsync",
		p50, p95, p99, L.ss_net / n, L.ss_arrive / n, L.ss_decode / n, L.ss_wait / n,
		L.ss_nd ? (std::to_string(L.ss_display / (double)L.ss_nd).substr(0, 4) + " ms").c_str() : "unknown (composed)");
	lstats = LatencyStats();
}

void App::EndUnexpected(ChiakiQuitReason r, const std::string &remote)
{
	EndInfo e;
	e.at = NowMs();
	e.played_s = first_frame_ms > 0 ? (e.at - first_frame_ms) / 1000.0 : 0;
	e.detail = remote;
	switch(r)
	{
		case CHIAKI_QUIT_REASON_STOPPED:
		case CHIAKI_QUIT_REASON_NONE:
			EndStream("", false);   // we asked for it
			return;
		case CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_SHUTDOWN:
		case CHIAKI_QUIT_REASON_STREAM_CONNECTION_REMOTE_DISCONNECTED:
			e.kind = EndKind::PS5Closed;
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_IN_USE:
			e.kind = EndKind::InUse;
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_CRASH:
			e.kind = EndKind::PS5Problem;
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_RP_VERSION_MISMATCH:
			e.kind = EndKind::NeedsUpdate;
			break;
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN:
		case CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED:
		case CHIAKI_QUIT_REASON_CTRL_CONNECT_FAILED:
		case CHIAKI_QUIT_REASON_CTRL_CONNECTION_REFUSED:
			e.kind = stream && stream->Connected() ? EndKind::ConnectionLost : EndKind::NoAnswer;
			break;
		default:
			e.kind = stream && stream->Connected() ? EndKind::ConnectionLost : EndKind::NoAnswer;
			break;
	}
	static const char *names[] = { "none", "ps5-closed", "connection-lost", "no-answer", "in-use", "ps5-problem", "needs-update" };
	Log("Session ended unexpectedly: %s after %.0f s of play (%s)", names[(int)e.kind], e.played_s, remote.empty() ? "-" : remote.c_str());
	last_end = e;
	EndStream("", false);   // the home screen explains it (with a Reconnect button) instead of a toast
}

void App::Screenshot()
{
	if(screen != Screen::Streaming || !current)
		return;
	std::vector<uint8_t> px;
	int w = 0, h = 0;
	if(!renderer.CaptureFrame(current, &px, &w, &h))
	{
		Toast("Couldn't take a screenshot.", true);
		return;
	}
	capture_flash = NowMs();
	SaveScreenshotAsync(std::move(px), w, h, [this](bool ok, std::wstring) {
		PostToast(ok ? "Screenshot saved to Pictures \xE2\x80\xBA FoxPlay" : "Couldn't save the screenshot.", !ok);
	});
}

void App::SaveClip()
{
	if(screen != Screen::Streaming)
		return;
	if(!replay.Enabled())
	{
		Toast("Turn on Instant replay in Settings to save clips.", false);
		return;
	}
	if(replay.Saving())
		return;
	if(replay.BufferedSeconds() < 1.0 || !replay.SaveClip([this](bool ok, std::wstring, double len) {
		char b[96];
		snprintf(b, sizeof(b), "Clip saved (%.0f s) to Videos \xE2\x80\xBA FoxPlay", len);
		PostToast(ok ? b : "Couldn't save the clip.", !ok);
	}))
	{
		Toast("Nothing to save yet. Instant replay starts recording when the picture appears.", false);
		return;
	}
	capture_flash = NowMs();
}

void App::UpdateNow()
{
	if(stream)
		return;   // never in the middle of a session
	update_install = true;
	updater.Download();
}

void App::WatchControllers()
{
	auto st = gamepads.GetStatus();
	int n = (int)st.size();
	bool playing = stream && stream->Connected() && screen == Screen::Streaming;
	if(pads_seen >= 0 && n != pads_seen && playing)
	{
		if(n < pads_seen)
			Toast(n ? "A controller disconnected." : "Controller disconnected. Reconnect it to keep playing.", n == 0);
		else
			Toast(st.back().name + (st.back().wired ? " connected (USB)." : " connected (Bluetooth)."));
	}
	pads_seen = n;
	// battery: warn once at 15% or lower while on battery; re-arm once it charges
	int low = -1;
	bool charging = false;
	for(auto &s : st)
	{
		if(s.power == SDL_POWERSTATE_CHARGING || s.power == SDL_POWERSTATE_CHARGED)
			charging = true;
		else if(s.power == SDL_POWERSTATE_ON_BATTERY && s.battery >= 0 && s.battery <= 15)
			low = s.battery;
	}
	if(charging || (low < 0 && n))
		battery_warned = false;
	if(low >= 0 && !battery_warned && playing)
	{
		battery_warned = true;
		Log("Controller battery low: %d%%", low);
		Toast("Controller battery low (" + std::to_string(low) + "%). Plug it in to keep playing.", true);
	}
}

void App::EndStream(const std::string &message, bool error)
{
	leaving_t = 0;
	double t0 = NowMs();
	bool had_stream = stream != nullptr;
	if(had_stream)
	{
		double li = gamepads.LastInputMs();
		if(li >= 0)
			Log("Controller: last input %.0f s before the session ended", (t0 - li) / 1000.0);
		else
			Log("Controller: no input during this run");
	}
	LogLatencyReport();
	replay.Reset(0);   // free the clip memory
	{
		if(stream)
		{
			stream->Destroy();
			stream.reset();
		}
	}
	if(had_stream)
		Log("End of stream: session closed in %.0f ms", NowMs() - t0);
	if(current)
		av_frame_free(&current);
	renderer.SetHdrOutput(false);
	first_frame_ms = 0;
	hdr_reported = false;
	audio.Close();
	audio.CloseHaptics();
	gamepads.ClearTriggerEffects();
	gamepads.Rumble(0, 0);
	gamepads.SetSuppressed(false);
	SetFullscreen(false);
	menu_open = false;
	pin_request = false;
	cursor_hidden = false;
	screen = Screen::Home;
	discovery.Start();
	discovery_started = NowMs();
	if(!message.empty())
		Toast(message, error);
}

void App::SetMenu(bool open)
{
	if(screen != Screen::Streaming)
		open = false;
	menu_open = open;
	gamepads.SetSuppressed(open);    // the console sees an idle controller while the menu is up
	if(stream && stream->Connected())
		stream->SetController(gamepads.State());
}

void App::SetFullscreen(bool on)
{
	if(fullscreen == on)
		return;
	fullscreen = on;
	SDL_SetWindowFullscreen(window, on);
}

void App::ToggleFullscreen() { SetFullscreen(!fullscreen); }

void App::RegistCb(ChiakiRegistEvent *e, void *user)
{
	auto *self = (App *)user;
	if(e->type == CHIAKI_REGIST_EVENT_TYPE_FINISHED_SUCCESS && e->registered_host)
	{
		self->regist_result = *e->registered_host;
		self->regist_state = 2;
	}
	else
		self->regist_state = 3;
}

void App::StartRegister(const std::string &ip, int target, const std::string &account_b64, const std::string &pin)
{
	if(regist_active)
		return;
	ChiakiRegistInfo info = {};
	size_t out_size = sizeof(info.psn_account_id);
	uint8_t acc[32];
	out_size = sizeof(acc);
	if(chiaki_base64_decode(account_b64.c_str(), account_b64.size(), acc, &out_size) != CHIAKI_ERR_SUCCESS
		|| out_size != CHIAKI_PSN_ACCOUNT_ID_SIZE)
	{
		regist_state = 3;
		regist_message = "The Account ID must be the 12-character base64 code (8 bytes), e.g. from psn.flipscreen.games.";
		return;
	}
	if(pin.size() != 8)
	{
		regist_state = 3;
		regist_message = "The PIN shown on the PS5 has 8 digits.";
		return;
	}
	memcpy(info.psn_account_id, acc, CHIAKI_PSN_ACCOUNT_ID_SIZE);
	regist_ip = ip;
	info.target = (ChiakiTarget)target;
	info.host = regist_ip.c_str();
	info.broadcast = false;
	info.psn_online_id = nullptr;
	info.pin = (uint32_t)strtoul(pin.c_str(), nullptr, 10);
	info.console_pin = 0;
	info.holepunch_info = nullptr;
	regist_state = 1;
	regist_message = "Pairing";
	if(chiaki_regist_start(&regist, ChiakiLogger(), &info, RegistCb, this) != CHIAKI_ERR_SUCCESS)
	{
		regist_state = 3;
		regist_message = "Pairing could not start.";
		return;
	}
	regist_active = true;
}

void App::HandleStreamEvents()
{
	StreamEvent ev;
	while(stream && stream->PopEvent(&ev))
	{
		switch(ev.type)
		{
			case CHIAKI_EVENT_CONNECTED:
				screen = Screen::Streaming;
				if(GetSettings().fullscreen)
					SetFullscreen(true);
				if(stream->Hdr())
					renderer.SetHdrOutput(true);
				pstats = PresentStats();
				pstats.window_start = NowMs();
				stream->SetController(gamepads.State());
				last_mouse_move = NowMs();
				Toast("Menu: Ctrl+O, or hold L1 + R1 + L3 + R3 on the controller");
				break;
			case CHIAKI_EVENT_QUIT:
			{
				// The PS5 sometimes doesn't answer the very first session request (right after waking, or right
				// after pairing while its Remote Play service restarts): quietly try again a couple of times
				ChiakiQuitReason r = ev.ev.quit.reason;
				bool request_failed = r == CHIAKI_QUIT_REASON_SESSION_REQUEST_UNKNOWN || r == CHIAKI_QUIT_REASON_SESSION_REQUEST_CONNECTION_REFUSED
					|| r == CHIAKI_QUIT_REASON_CTRL_CONNECT_FAILED || r == CHIAKI_QUIT_REASON_CTRL_UNKNOWN;
				if(stream && !stream->Connected() && request_failed && connect_retries > 0)
				{
					connect_retries--;
					Log("Session request failed (%s), retrying in 3 s (%d left)", ev.text.c_str(), connect_retries);
					stream->Destroy();
					stream.reset();
					audio.CloseHaptics();
					status_line = "Waiting for the PS5 to accept the connection";
					retry_at = NowMs() + 3000;
					return;
				}
				EndUnexpected(r, ev.remote);
				return;
			}
			case CHIAKI_EVENT_RUMBLE:
				gamepads.Rumble(ev.ev.rumble.left, ev.ev.rumble.right);
				break;
			case CHIAKI_EVENT_TRIGGER_EFFECTS:
				gamepads.TriggerEffects(ev.ev.trigger_effects.type_left, ev.ev.trigger_effects.left,
					ev.ev.trigger_effects.type_right, ev.ev.trigger_effects.right);
				break;
			case CHIAKI_EVENT_LED_COLOR:
				gamepads.Led(ev.ev.led_state);
				break;
			case CHIAKI_EVENT_PLAYER_INDEX:
				gamepads.PlayerIndex(ev.ev.player_index);
				break;
			case CHIAKI_EVENT_MOTION_RESET:
				gamepads.ResetMotion();
				break;
			case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
				pin_request = true;
				pin_incorrect = ev.ev.login_pin_request.pin_incorrect;
				break;
			default:
				break;
		}
	}
}

void App::UpdateFlow()
{
	double now = NowMs();
	if(leaving_t > 0)
	{
		float k = LeaveProgress();
		audio.SetGain(1.0f - k);
		if(k >= 1.0f)
			FinishDisconnect();
	}
	if(retry_at > 0 && now >= retry_at && screen == Screen::Connecting)
	{
		retry_at = 0;
		if(Console *c = SelectedConsole())
			Connect(c->last_ip, session_internet);
	}
	if(now - last_theme_check > 1000)
	{
		last_theme_check = now;
		if(RefreshTheme())
		{
			ApplyImGuiStyle(ui_scale);
			SetDarkTitleBar(hwnd, CurrentTheme().dark);
		}
	}

	if(stream && stream->Internet())
	{
		std::string why;
		if(screen == Screen::Connecting && stream->PrepFailed(&why))
			EndStream(why, !why.empty());   // empty: cancelled
		else if(screen == Screen::Connecting && stream->Preparing())
		{
			std::string st = stream->PrepStep();
			if(!st.empty())
				status_line = st;
		}
		else if(Console *c = SelectedConsole(); c && c->psn_uid.empty())
		{
			std::string uid = stream->FoundPsnUid();
			if(!uid.empty())
			{
				c->psn_uid = uid;   // next time: straight to this PS5
				SaveConsoles();
			}
		}
	}

	if(screen == Screen::Waking)
	{
		FoundHost h;
		if(SelectedHost(&h) && h.state == HostState::Ready)
		{
			if(ready_since < 0)
			{
				ready_since = now;
				status_line = "PS5 is awake, starting Remote Play";
			}
			if(now - ready_since > 2500)   // Remote Play needs a moment after the console reports ready
				Connect(h.ip);
		}
		else if(now - last_wake > 2000)
		{
			Console *c = SelectedConsole();
			uint64_t cred;
			if(c && WakeCredential(*c, &cred))
				discovery.Wake(SelectedHost(&h) ? h.ip : connect_ip, cred, chiaki_target_is_ps5((ChiakiTarget)c->target));
			last_wake = now;
		}
		if(screen == Screen::Waking && now - phase_start > 60000)
		{
			screen = Screen::Home;
			Toast("The PS5 didn't wake up. Check Settings > System > Power Saving > Features Available in Rest Mode on the PS5.", true);
		}
	}

	if(regist_active && regist_state >= 2)
	{
		chiaki_regist_fini(&regist);
		regist_active = false;
		if(regist_state == 2)
		{
			Console c = ConsoleFromRegistered(regist_result);
			c.last_ip = regist_ip;
			AddConsole(c);
			SaveConsoles();
			GetSettings().selected_console = c.mac;
			GetSettings().Save();
			regist_state = 0;
			screen = Screen::Home;
			Toast("Paired with " + c.nickname + ". Press Play.");
		}
		else
			regist_message = "Pairing failed. Check the PIN (it changes every few minutes) and the Account ID.";
	}

	{
		// code-free pairing finished (Psn worker): save it exactly like a PIN pairing
		ChiakiRegisteredHost h;
		std::string ip, uid;
		if(psn.TakeResult(&h, &ip, &uid))
		{
			Console c = ConsoleFromRegistered(h);
			c.psn_uid = uid;
			FoundHost fh;
			if(ip.empty() && discovery.Find(c.mac, &fh))
				ip = fh.ip;
			c.last_ip = ip;
			AddConsole(c);
			SaveConsoles();
			GetSettings().selected_console = c.mac;
			GetSettings().Save();
			psn.Reset();
			screen = Screen::Home;
			Toast("Paired with " + c.nickname + ". Press Play.");
		}
	}

	if(stream)
	{
		HandleStreamEvents();
		if(stream && stream->Ended())
			EndStream("", false);
	}
	gamepads.Tick(now);
	if(stream && stream->Connected())
	{
		if(screen == Screen::Streaming && !menu_open && gamepads.TakeMenuChord(now))
			SetMenu(true);
		if(gamepads.TakeChanged())
			stream->SetController(gamepads.State());
		bool changed = false;
		uint16_t hs = stream->TakeHapticStrength(&changed);
		if(changed)
			gamepads.HapticRumble(hs);
	}
	else
		gamepads.TakeChanged();
	WatchControllers();

	// cursor: hidden while playing (after 1.5 s without movement), always visible in menus
	bool want_hidden = screen == Screen::Streaming && !menu_open && !pin_request && !bar_hovered
		&& now - last_mouse_move > kBarShowMs;
	if(want_hidden != cursor_hidden)
	{
		cursor_hidden = want_hidden;
		if(want_hidden)
			::SetCursor(nullptr);   // take effect now, not on the next mouse move
	}
}

// ---------------------------------------------------------------- loop

void App::HandleKey(const SDL_KeyboardEvent &k)
{
	if(k.repeat)
		return;
	bool ctrl = (k.mod & SDL_KMOD_CTRL) != 0;
	if(k.key == SDLK_F11)
		ToggleFullscreen();
	if(screen != Screen::Streaming)
		return;
	if(ctrl && k.key == SDLK_O)
		SetMenu(!menu_open);
	else if(k.key == SDLK_ESCAPE && menu_open)
		SetMenu(false);
	else if(k.key == SDLK_F12)
		Screenshot();
	else if(k.key == SDLK_F10)
	{
		Log("F10: save clip");
		SaveClip();
	}
	else if(k.key == SDLK_F1)
	{
		GetSettings().show_stats = !GetSettings().show_stats;
		GetSettings().Save();
	}
}

// While playing, a nudge of the desk shouldn't pop up the bar: it needs ~30 px of travel within 0.3 s.
// Once it's showing, any movement keeps it up. Other screens react to every movement.
void App::OnMouseMotion(float dx, float dy)
{
	double now = NowMs();
	bool playing = screen == Screen::Streaming && !menu_open && !pin_request;
	if(dx == 0 && dy == 0)
		return;   // SDL's cursor re-syncs (focus, full screen changes) aren't real movement
	if(!playing || now - last_mouse_move < kBarShowMs)
	{
		last_mouse_move = now;
		motion_acc = 0;
		return;
	}
	if(now - motion_start > 300)
	{
		motion_start = now;
		motion_acc = 0;
	}
	motion_acc += std::sqrt(dx * dx + dy * dy);
	if(motion_acc >= 30.0f * ui_scale)
	{
		last_mouse_move = now;
		motion_acc = 0;
	}
}

void App::PumpEvents()
{
	SDL_Event e;
	while(SDL_PollEvent(&e))
	{
		ImGui_ImplSDL3_ProcessEvent(&e);
		gamepads.HandleEvent(e);
		switch(e.type)
		{
			case SDL_EVENT_QUIT:
				quit = true;
				break;
			case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
				renderer.Resize();
				break;
			case SDL_EVENT_KEY_DOWN:
				HandleKey(e.key);
				break;
			case SDL_EVENT_MOUSE_MOTION:
				OnMouseMotion(e.motion.xrel, e.motion.yrel);
				break;
			case SDL_EVENT_MOUSE_BUTTON_DOWN:
			case SDL_EVENT_MOUSE_WHEEL:
				last_mouse_move = NowMs();
				break;
			default:
				break;
		}
	}
}

int App::RefreshHz()
{
	const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
	return m && m->refresh_rate > 0 ? (int)std::lround(m->refresh_rate) : 60;
}

// Smooth motion needs a screen that can show twice the stream's frame rate
bool App::SmoothActive()
{
	if(!Opts().smooth)
		return false;
	double fps = smooth_iv > 0 ? 1000.0 / smooth_iv : (stream ? stream->Fps() : 60);
	return RefreshHz() >= fps * 2 * 0.95;
}

// test hook: FOXPLAY_TEST_SMOOTH_DUMP=N saves the in-between frames N and N+1 (raw BGRA) to the scratch folder
void App::SmoothTestDump()
{
	const char *n = TestEnv("FOXPLAY_TEST_SMOOTH_DUMP");
	if(!n)
		return;
	static int count = 0;
	count++;
	int want = atoi(n);
	if(count != want && count != want + 1)
		return;
	std::vector<uint8_t> px;
	int w = 0, h = 0;
	if(!renderer.SmoothCapture(!TestEnv("FOXPLAY_TEST_SMOOTH_REAL"), &px, &w, &h))
		return;
	char path[512];
	snprintf(path, sizeof(path), "%s\\smooth_%d_%dx%d.bgra", TestEnv("FOXPLAY_TEST_SMOOTH_OUT"), count, w, h);
	FILE *f = fopen(path, "wb");
	if(f)
	{
		fwrite(px.data(), 1, px.size(), f);
		fclose(f);
		Log("Smooth test: saved in-between frame %d", count);
	}
}

void App::RenderFrame(bool streaming_frame)
{
	const Settings &s = GetSettings();
	bool streaming = screen == Screen::Streaming || InStreamSettings();
	bool drew = false;
	if(streaming && current)
	{
		if(SmoothActive() && renderer.SmoothHas())
			drew = renderer.SmoothDraw(smooth_phase == 1);
		else
			drew = renderer.DrawVideo(current, Opts().sharpen);
	}
	if(!drew)
	{
		const Theme &t = CurrentTheme();
		if(streaming || screen == Screen::Connecting)
			renderer.BeginFrame(0, 0, 0);
		else
			renderer.BeginFrame(t.bg.x, t.bg.y, t.bg.z);
	}

	ImGuiIO &io = ImGui::GetIO();
	bool nav_pad = screen == Screen::Settings || screen == Screen::Register || menu_open;
	if(nav_pad)
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
	else
		io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
	if(test_instance && TestEnv("FOXPLAY_TEST_WHEEL"))
	{
		// test hook: one wheel notch over the window centre, 1.5 s after start
		static double start = NowMs();
		static bool done = false;
		if(!done && NowMs() - start > 1500)
		{
			done = true;
			ImGui::GetIO().AddMousePosEvent(io.DisplaySize.x / 2, io.DisplaySize.y / 2);
			ImGui::GetIO().AddMouseWheelEvent(0, -1);
		}
	}
	ImGui_ImplDX11_NewFrame();
	ImGui_ImplSDL3_NewFrame();
	ImGui::NewFrame();
	if(cursor_hidden)
		ImGui::SetMouseCursor(ImGuiMouseCursor_None);   // the SDL backend re-shows the cursor every frame otherwise
	if(screen == Screen::Streaming)
		DrawStreamOverlay(*this);
	else
	{
		if(InStreamSettings())   // full settings page over the paused-looking stream
		{
			const Theme &t = CurrentTheme();
			ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, Col(t.bg, 0.93f));
		}
		DrawUI(*this);
	}
	ImGui::Render();
	{
		// nothing on screen (bar faded, no stats/menu/toast): skip the UI pass entirely, so the
		// game picture is presented exactly as decoded
		ImDrawData *dd = ImGui::GetDrawData();
		if(dd && dd->TotalVtxCount > 0)
		{
			std::lock_guard<std::recursive_mutex> g(renderer.Lock());
			ID3D11RenderTargetView *rtv = renderer.UiTarget();
			renderer.Context()->OMSetRenderTargets(1, &rtv, nullptr);
			ImGui_ImplDX11_RenderDrawData(dd);
			renderer.CompositeUi();
		}
	}
	gamepads.EndFrame();

	bool vsync = !streaming || menu_open || pin_request || Opts().present == PresentMode::VSync;
	double t_present = NowMs();
	renderer.Present(vsync);
	if(streaming_frame)
	{
		// remember this frame until DXGI reports the refresh that showed it (TrackDisplay)
		LatencyStats &L = lstats;
		double net = stream ? stream->RttMs() / 2 : 0;
		double decoded = current_timing.received + current_timing.decode_ms;
		double wait = std::max(0.0, t_present - decoded);
		PendingPresent &pp = pending[pending_next++ % 8];
		pp.id = renderer.LastPresentId();
		pp.presented = t_present;
		pp.pre_display = net + current_timing.arrive_ms + current_timing.decode_ms + wait;
		L.n++;
		L.s_arrive += current_timing.arrive_ms;
		L.s_decode += current_timing.decode_ms;
		L.s_wait += wait;
		L.network = net;
		L.ss_n++;
		L.ss_net += net;
		L.ss_arrive += current_timing.arrive_ms;
		L.ss_decode += current_timing.decode_ms;
		L.ss_wait += wait;
	}
	if(streaming)
		TrackDisplay();
	if(disconnect_t > 0 && !streaming)
	{
		Log("Disconnect: home screen %.0f ms after the button", NowMs() - disconnect_t);
		disconnect_t = 0;
	}

	if(streaming_frame)
	{
		double now = NowMs();
		double lat = now - current_t;
		pstats.count++;
		pstats.sum += lat;
		if(lat > pstats.max)
			pstats.max = lat;
		if(now - pstats.window_start >= 1000)
		{
			double secs = (now - pstats.window_start) / 1000.0;
			pstats.fps = pstats.count / secs;
			smooth_fps = smooth_gen / secs;
			smooth_gen = 0;
			pstats.latency_ms = pstats.count ? pstats.sum / pstats.count : 0;
			pstats.latency_max = pstats.max;
			pstats.direct_flip = renderer.FullscreenOptimized();
			LatencyStats &L = lstats;
			if(L.n)
			{
				L.arrive = L.s_arrive / L.n;
				L.decode = L.s_decode / L.n;
				L.wait = L.s_wait / L.n;
			}
			L.display_known = L.nd > 0;
			L.display = L.nd ? L.s_display / L.nd : 0;
			L.total = L.network + L.arrive + L.decode + L.wait + L.display;
			if(!L.totals.empty())
			{
				size_t k = L.totals.size() * 95 / 100;
				std::nth_element(L.totals.begin(), L.totals.begin() + k, L.totals.end());
				L.total_p95 = L.totals[k];
			}
			L.n = L.nd = 0;
			L.s_arrive = L.s_decode = L.s_wait = L.s_display = 0;
			L.totals.clear();
			pstats.count = 0;
			pstats.sum = 0;
			pstats.max = 0;
			pstats.window_start = now;
		}
	}
}

int App::Run()
{
	double autoplay_at = TestEnv("FOXPLAY_AUTOPLAY") ? NowMs() + 2500 : 0;   // live-check hook: press Play
	double autodisc_s = TestEnv("FOXPLAY_AUTODISCONNECT_S") ? atof(TestEnv("FOXPLAY_AUTODISCONNECT_S")) : 0;
	if(test_instance && TestEnv("FOXPLAY_TEST_PSNLOGIN"))
		psn.SignIn(hwnd);   // test hook: open the sign-in window right away
	if(test_instance && TestEnv("FOXPLAY_TEST_STATS"))
		GetSettings().show_stats = true;   // test hook: in memory only, never saved
	while(!quit)
	{
		bool live = screen == Screen::Streaming && !menu_open && !pin_request;
		if(!live && (SDL_GetWindowFlags(window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)))
			SDL_WaitEventTimeout(nullptr, 50);   // nothing to draw: don't spin
		if(live)
		{
			// sleep until a new video frame is decoded, input arrives, or 1 ms passes (controller polling)
			LARGE_INTEGER due;
			due.QuadPart = -10000;
			SetWaitableTimer(tick_timer, &due, 0, nullptr, nullptr, FALSE);
			HANDLE hs[2] = { frame_event, tick_timer };
			MsgWaitForMultipleObjectsEx(2, hs, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
		}
		PumpEvents();
		UpdateFlow();
		if(!test_instance || TestEnv("FOXPLAY_TEST_UPDATE_URL"))
			updater.Tick();
		{
			std::vector<std::pair<std::string, bool>> pt;
			{
				std::lock_guard<std::mutex> l(post_mutex);
				pt.swap(posted_toasts);
			}
			for(auto &p : pt)
				Toast(p.first, p.second);
		}
		if(stream && stream->Connected() && replay.WantsKeyframe(NowMs()))
		{
			Log("Replay: asking the PS5 for a new start point");
			stream->RequestKeyframe();
		}
		if(const char *ca = TestEnv("FOXPLAY_TEST_CAPTURE_AT"))
		{
			// test hook: screenshot + clip once, N seconds after start
			static double t0 = NowMs();
			static bool done = false;
			if(!done && NowMs() - t0 > atof(ca) * 1000)
			{
				done = true;
				Screenshot();
				SaveClip();
			}
		}
		if(TestEnv("FOXPLAY_TEST_VPAD"))
		{
			// test hook: a virtual Xbox controller pressing a script of buttons; logs what the PS5 would get
			static double t0 = NowMs();
			static SDL_Joystick *vj = nullptr;
			static int step = 0;
			static uint32_t last = 0xffffffff;
			double t = NowMs() - t0;
			struct Act { double at; int button; bool down; };
			static const Act acts[] = {
				{ 1500, SDL_GAMEPAD_BUTTON_BACK, true }, { 1550, SDL_GAMEPAD_BUTTON_BACK, false },          // quick View tap
				{ 2000, SDL_GAMEPAD_BUTTON_BACK, true }, { 2500, SDL_GAMEPAD_BUTTON_BACK, false },          // View held
				{ 3000, SDL_GAMEPAD_BUTTON_BACK, true }, { 3050, SDL_GAMEPAD_BUTTON_START, true },          // View + Menu
				{ 3500, SDL_GAMEPAD_BUTTON_START, false }, { 3520, SDL_GAMEPAD_BUTTON_BACK, false },
				{ 4000, SDL_GAMEPAD_BUTTON_START, true }, { 4100, SDL_GAMEPAD_BUTTON_START, false },        // Menu alone
				{ 4300, SDL_GAMEPAD_BUTTON_SOUTH, true }, { 4400, SDL_GAMEPAD_BUTTON_SOUTH, false },        // A
				{ 4600, SDL_GAMEPAD_BUTTON_MISC1, true }, { 4700, SDL_GAMEPAD_BUTTON_MISC1, false },        // Share
				{ 4900, SDL_GAMEPAD_BUTTON_GUIDE, true }, { 5000, SDL_GAMEPAD_BUTTON_GUIDE, false },        // Xbox button
			};
			if(!vj && t > 500)
			{
				SDL_VirtualJoystickDesc d;
				SDL_INIT_INTERFACE(&d);
				d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
				d.vendor_id = 0x045E;    // Microsoft
				d.product_id = 0x0B13;   // Xbox Series controller
				d.naxes = SDL_GAMEPAD_AXIS_COUNT;
				d.nbuttons = SDL_GAMEPAD_BUTTON_MISC1 + 1;
				d.button_mask = (1u << (SDL_GAMEPAD_BUTTON_MISC1 + 1)) - 1;
				d.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
				d.name = "Virtual Xbox";
				SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
				vj = id ? SDL_OpenJoystick(id) : nullptr;
				Log("Vpad: attached %s", vj ? "ok" : SDL_GetError());
			}
			while(vj && step < (int)(sizeof(acts) / sizeof(acts[0])) && t >= acts[step].at)
			{
				SDL_SetJoystickVirtualButton(vj, acts[step].button, acts[step].down);
				step++;
			}
			static bool said = false;
			if(!said && t > 5500)
			{
				said = true;
				Log("Vpad: end, %d pad(s): %s", gamepads.Count(), gamepads.Summary().c_str());
			}
			uint32_t b = gamepads.State().buttons;
			if(b != last)
			{
				Log("Vpad: t=%.0f ms  PS5 buttons 0x%05x  (%s)", t, b, gamepads.Summary().c_str());
				last = b;
			}
		}
		if(TestEnv("FOXPLAY_TEST_UPDATE_AUTO") && updater.GetState() == Updater::State::Available && !update_install)
			UpdateNow();   // test hook: press Update by itself
		if(update_install)
		{
			Updater::State us = updater.GetState();
			if(us == Updater::State::Failed)
			{
				update_install = false;
				Toast("Update failed: " + updater.Error(), true);
			}
			else if(us == Updater::State::Ready && !stream)
			{
				update_install = false;
				if(updater.StartInstaller())
					quit = true;   // the installer waits for FoxPlay to close, updates it and starts it again
				else
					Toast("Update failed: " + updater.Error(), true);
			}
		}
		if(quit)
			break;
		if(autoplay_at > 0 && NowMs() >= autoplay_at && screen == Screen::Home)
		{
			autoplay_at = 0;
			Log("Live check: pressing Play");
			Play();
		}
		if(autodisc_s > 0 && screen == Screen::Streaming && first_frame_ms > 0 && NowMs() - first_frame_ms > autodisc_s * 1000)
		{
			autodisc_s = 0;
			Log("Live check: Disconnect");
			disconnect_t = NowMs();
			Disconnect(false);
		}

		if((screen == Screen::Streaming || InStreamSettings()) && ActiveDecoder())
		{
			double t = 0;
			FrameTiming ft;
			AVFrame *f = ActiveDecoder()->Take(&t, &ft);
			if(f)
			{
				if(current)
					av_frame_free(&current);
				current = f;
				current_t = t;
				current_timing = ft;
				bool sm = SmoothActive();
				if(sm != smooth_was)
				{
					renderer.SmoothReset();
					smooth_due = 0;
					smooth_was = sm;
					Log("Smooth motion %s (screen %d Hz)", sm ? "on" : "off", RefreshHz());
				}
				double now = NowMs();
				if(smooth_last > 0)
				{
					double iv = std::clamp(now - smooth_last, 4.0, 50.0);
					smooth_iv = smooth_iv > 0 ? smooth_iv * 0.9 + iv * 0.1 : iv;
				}
				smooth_last = now;
				if(sm && renderer.SmoothPush(current, Opts().sharpen) && smooth_iv > 0)
				{
					// in-between frame now, this frame half a frame later (a late previous one is simply skipped)
					smooth_phase = 1;
					RenderFrame(false);
					smooth_gen++;
					smooth_due = now + smooth_iv / 2;
					SmoothTestDump();
				}
				else
				{
					smooth_phase = 2;
					smooth_due = 0;
					RenderFrame(true);
				}
				if(first_frame_ms == 0)
					first_frame_ms = NowMs();
				if(!hdr_reported && stream && NowMs() - first_frame_ms > 1500)
				{
					hdr_reported = true;
					if(renderer.HdrOutput() && renderer.LastFrameHdr())
						Toast("HDR10 is on: the PS5's HDR picture goes straight to your screen.");
					else if(stream->Hdr())
						Toast("The PS5 is sending SDR. For HDR, set PS5 Settings > Screen and Video > HDR to On.");
				}
			}
			else if(smooth_due > 0 && NowMs() >= smooth_due)
			{
				smooth_due = 0;
				smooth_phase = 2;
				RenderFrame(true);   // the real frame, half a frame after its in-between frame
			}
			else if(!live)
			{
				smooth_phase = 2;
				RenderFrame(false);   // menu / PIN dialog over the last frame
			}
		}
		else
		{
			// home, settings, waking, connecting: a normal vsynced UI
			if(stream && screen == Screen::Connecting)
			{
				double t;
				AVFrame *f = stream->Dec().Take(&t);
				if(f)
					av_frame_free(&f);
			}
			RenderFrame(false);
		}
	}
	return 0;
}

} // namespace fp
