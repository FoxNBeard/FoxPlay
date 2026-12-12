#include "stream.h"

#include <chiaki/time.h>
#include <chiaki/videoreceiver.h>
#include "applog.h"
#include "renderer.h"
#include "settings.h"
#include "capture.h"

#include <chiaki/streamconnection.h>
#include <chiaki/base64.h>
#include <chiaki/remote/holepunch.h>
#include "psn.h"

#include <cmath>
#include <cstring>

namespace fp {

Stream::~Stream() { Destroy(); }

// decoder + connection info (everything except how to reach the PS5)
bool Stream::Setup(const Console &c, const std::string &ip, Renderer *renderer, Audio *a, HANDLE frame_event, const StreamOpts &o,
	bool want_hdr, std::string *error, Replay *rp, ChiakiConnectInfo *out)
{
	replay = rp;
	const Settings &s = GetSettings();
	audio = a;
	host = ip;
	rumble_mult = s.rumble_strength;
	h265 = o.h265;
	bool ps5 = chiaki_target_is_ps5((ChiakiTarget)c.target);
	if(!ps5)
		h265 = false;   // PS4 only streams H.264
	hdr = h265 && want_hdr;   // HDR10 needs HEVC Main10

	if(!decoder.Init(renderer, h265, frame_event))
	{
		*error = "Hardware video decoding could not start (see log).";
		return false;
	}

	ChiakiConnectInfo info = {};
	info.ps5 = ps5;
	info.host = host.c_str();
	memcpy(info.regist_key, c.regist_key, sizeof(info.regist_key));
	memcpy(info.morning, c.rp_key, sizeof(info.morning));
	chiaki_connect_video_profile_preset(&info.video_profile,
		o.resolution == 720 ? CHIAKI_VIDEO_RESOLUTION_PRESET_720p : CHIAKI_VIDEO_RESOLUTION_PRESET_1080p,
		o.fps == 30 ? CHIAKI_VIDEO_FPS_PRESET_30 : CHIAKI_VIDEO_FPS_PRESET_60);
	info.video_profile.bitrate = (unsigned)o.bitrate_kbps;
	info.video_profile.codec = hdr ? CHIAKI_CODEC_H265_HDR : h265 ? CHIAKI_CODEC_H265 : CHIAKI_CODEC_H264;
	info.video_profile_auto_downgrade = true;
	info.enable_keyboard = false;
	info.enable_dualsense = s.dualsense_features;
	info.audio_video_disabled = CHIAKI_NONE_DISABLED;
	info.auto_regist = false;
	info.holepunch_session = nullptr;
	info.rudp_sock = nullptr;
	info.packet_loss_max = 0.05;
	info.enable_idr_on_fec_failure = true;
	width = (int)info.video_profile.width;
	height = (int)info.video_profile.height;
	fps = (int)info.video_profile.max_fps;
	bitrate_kbps = o.bitrate_kbps;
	*out = info;
	return true;
}

// session from the connection info; started = it's running
bool Stream::Begin(ChiakiConnectInfo &info, std::string *error)
{
	const Settings &s = GetSettings();
	auto *ss = new ChiakiSession();
	ChiakiErrorCode err = chiaki_session_init(ss, &info, ChiakiLogger());
	if(err != CHIAKI_ERR_SUCCESS)
	{
		*error = std::string("Session init failed: ") + chiaki_error_string(err);
		delete ss;
		return false;
	}
	chiaki_opus_decoder_init(&opus, ChiakiLogger());
	chiaki_opus_decoder_set_cb(&opus, AudioSettingsCb, AudioFrameCb, this);
	chiaki_opus_decoder_get_sink(&opus, &opus_sink);
	ChiakiAudioSink sink = {};
	sink.user = this;
	sink.header_cb = AudioHeaderTap;
	sink.frame_cb = AudioFrameTap;
	chiaki_session_set_audio_sink(ss, &sink);
	if(replay)
		replay->SetFormat(h265, hdr, width, height);
	if(s.dualsense_features)
	{
		ChiakiAudioSink hs = {};
		hs.user = this;
		hs.frame_cb = HapticsCb;
		chiaki_session_set_haptics_sink(ss, &hs);
	}
	chiaki_session_set_video_sample_cb(ss, VideoCb, this);
	chiaki_session_set_event_cb(ss, EventCb, this);
	ChiakiControllerState idle;
	chiaki_controller_state_set_idle(&idle);
	chiaki_session_set_controller_state(ss, &idle);

	err = chiaki_session_start(ss);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		*error = std::string("Session start failed: ") + chiaki_error_string(err);
		chiaki_session_fini(ss);   // also frees a holepunch session
		chiaki_opus_decoder_fini(&opus);
		delete ss;
		return false;
	}
	session = ss;
	started = true;
	Log("Connecting to %s: %dx%d@%d, %d kbps, %s", internet ? "the PS5 over the internet" : host.c_str(), width, height, fps, bitrate_kbps,
		hdr ? "H.265 HDR10" : h265 ? "H.265" : "H.264");
	return true;
}

bool Stream::Start(const Console &c, const std::string &ip, Renderer *renderer, Audio *a, HANDLE frame_event, const StreamOpts &o,
	bool want_hdr, std::string *error, Replay *rp)
{
	ChiakiConnectInfo info;
	if(!Setup(c, ip, renderer, a, frame_event, o, want_hdr, error, rp, &info))
		return false;
	if(!Begin(info, error))
	{
		decoder.Shutdown();
		return false;
	}
	return true;
}

bool Stream::StartInternet(const Console &c, Renderer *renderer, Audio *a, HANDLE frame_event, const StreamOpts &o,
	bool want_hdr, std::string *error, Replay *rp)
{
	internet = true;
	ChiakiConnectInfo info;
	if(!Setup(c, "0.0.0.0", renderer, a, frame_event, o, want_hdr, error, rp, &info))
		return false;
	prep_state = 0;
	prep_cancel = false;
	prep = std::thread(&Stream::PrepThread, this, c, info);
	return true;
}

static bool UnhexUid(const std::string &s, uint8_t out[32])
{
	if(s.size() != 64)
		return false;
	for(int i = 0; i < 32; i++)
	{
		unsigned v;
		if(sscanf(s.c_str() + i * 2, "%2x", &v) != 1)
			return false;
		out[i] = (uint8_t)v;
	}
	return true;
}

void Stream::PrepThread(Console c, ChiakiConnectInfo info)
{
	auto step = [&](const char *t) {
		std::lock_guard<std::mutex> g(prep_mutex);
		prep_step = t;
	};
	auto fail = [&](const std::string &why) {
		Log("Internet: %s", why.c_str());
		{
			std::lock_guard<std::mutex> g(prep_mutex);
			prep_error = why;
		}
		prep_state = 2;
	};
	double t0 = NowMs();
	step("Signing in to PlayStation Network");
	std::string tok, err;
	if(!PsnAccessToken(&tok, &err))
		return fail(err);
	if(prep_cancel)
		return fail("");

	// which PS5 on the account: remembered, else matched by name (or the only one)
	uint8_t uid[32];
	if(!UnhexUid(c.psn_uid, uid))
	{
		step("Finding your PS5 on PlayStation Network");
		std::vector<PsnDevice> devs;
		if(!PsnListDevices(tok, &devs))
			return fail("PlayStation Network didn't list your consoles. Try again in a moment.");
		const PsnDevice *pick = nullptr;
		for(auto &d : devs)
			if(_stricmp(d.name.c_str(), c.nickname.c_str()) == 0)
				pick = &d;
		if(!pick && devs.size() == 1)
			pick = &devs[0];
		if(!pick)
			return fail(devs.empty() ? "No PS5 is linked to this PlayStation account."
				: "Couldn't tell which PS5 on your account is " + c.nickname + ".");
		memcpy(uid, pick->uid, 32);
		std::lock_guard<std::mutex> g(prep_mutex);
		found_uid = PsnUidHex(uid);
	}
	std::string acc = PsnAccountIdB64();
	uint8_t acc_bytes[16];
	size_t acc_size = sizeof(acc_bytes);
	if(chiaki_base64_decode(acc.c_str(), acc.size(), acc_bytes, &acc_size) == CHIAKI_ERR_SUCCESS && acc_size == CHIAKI_PSN_ACCOUNT_ID_SIZE)
		memcpy(info.psn_account_id, acc_bytes, CHIAKI_PSN_ACCOUNT_ID_SIZE);

	Log("Internet: PS5 id %s... (%s)", PsnUidHex(uid).substr(0, 8).c_str(), c.psn_uid.empty() ? "looked up" : "remembered from pairing");
	ChiakiHolepunchSession hp = chiaki_holepunch_session_init(tok.c_str(), ChiakiLogger());
	if(!hp)
		return fail("Couldn't start a PlayStation Network session.");
	{
		std::lock_guard<std::mutex> g(prep_mutex);
		prep_hp = hp;
	}
	step("Reaching your PS5 through PlayStation Network");
	const char *what = "finding a way through your router";
	ChiakiErrorCode e = chiaki_holepunch_upnp_discover(hp);
	if(e == CHIAKI_ERR_SUCCESS && !prep_cancel)
	{
		what = "setting up the session";
		e = chiaki_holepunch_session_create(hp);
	}
	if(e == CHIAKI_ERR_SUCCESS && !prep_cancel)
		e = holepunch_session_create_offer(hp);
	if(e == CHIAKI_ERR_SUCCESS && !prep_cancel)
	{
		step("Waking your PS5");
		what = "reaching the PS5";
		e = chiaki_holepunch_session_start(hp, uid, CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5);
	}
	if(e == CHIAKI_ERR_SUCCESS && !prep_cancel)
	{
		step("Opening a direct connection");
		what = "opening a direct connection";
		e = chiaki_holepunch_session_punch_hole(hp, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL);
	}
	bool cancelled = prep_cancel.load();
	if(e != CHIAKI_ERR_SUCCESS || cancelled)
	{
		{
			std::lock_guard<std::mutex> g(prep_mutex);
			prep_hp = nullptr;
		}
		chiaki_holepunch_session_fini(hp);
		if(cancelled)
			return fail("");
		std::string why = std::string("Couldn't connect over the internet while ") + what + " (" + chiaki_error_string(e) + ").";
		if(!strcmp(what, "reaching the PS5"))
			why += " Is the PS5 on or in rest mode with Stay Connected to the Internet and Enable Turning On PS5 from Network turned on?";
		else if(!strcmp(what, "opening a direct connection"))
			why += " Some routers and mobile networks block direct connections; try another network.";
		return fail(why);
	}
	Log("Internet: link to the PS5 ready after %.1f s", (NowMs() - t0) / 1000.0);
	step("Connecting");
	info.holepunch_session = hp;   // the session owns it from here
	{
		std::lock_guard<std::mutex> g(prep_mutex);
		prep_hp = nullptr;
	}
	std::string berr;
	if(!Begin(info, &berr))
		return fail(berr);
	prep_state = 1;
}

bool Stream::PrepFailed(std::string *why)
{
	if(prep_state.load() != 2)
		return false;
	std::lock_guard<std::mutex> g(prep_mutex);
	*why = prep_error;
	return true;
}

std::string Stream::PrepStep()
{
	std::lock_guard<std::mutex> g(prep_mutex);
	return prep_step;
}

std::string Stream::FoundPsnUid()
{
	std::lock_guard<std::mutex> g(prep_mutex);
	return found_uid;
}

void Stream::Stop()
{
	prep_cancel = true;
	{
		std::lock_guard<std::mutex> g(prep_mutex);
		if(prep_hp)
			chiaki_holepunch_main_thread_cancel((ChiakiHolepunchSession)prep_hp, false);
	}
	if(session && started)
		chiaki_session_stop(session);
}

void Stream::Destroy()
{
	if(prep.joinable())
	{
		Stop();
		prep.join();
	}
	ChiakiSession *ss = session;
	if(!ss)
	{
		decoder.Shutdown();
		return;
	}
	if(started)
	{
		chiaki_session_stop(ss);
		chiaki_session_join(ss);
	}
	chiaki_session_fini(ss);
	chiaki_opus_decoder_fini(&opus);
	delete ss;
	session = nullptr;
	decoder.Shutdown();
	started = false;
}

void Stream::SetController(const ChiakiControllerState &s)
{
	if(!session)
		return;
	ChiakiControllerState c = s;
	chiaki_session_set_controller_state(session, &c);
}

void Stream::SetLoginPin(const std::string &pin)
{
	if(session)
		chiaki_session_set_login_pin(session, (const uint8_t *)pin.data(), pin.size());
}

void Stream::GoToBed()
{
	if(session)
		chiaki_session_goto_bed(session);
}

bool Stream::PopEvent(StreamEvent *e)
{
	std::lock_guard<std::mutex> g(event_mutex);
	if(events.empty())
		return false;
	*e = std::move(events.front());
	events.pop_front();
	return true;
}

double Stream::RttMs() const { ChiakiSession *ss = session; return ss ? ss->rtt_us / 1000.0 : 0; }
double Stream::MeasuredMbps() const { ChiakiSession *ss = session; return ss ? ss->stream_connection.measured_bitrate : 0; }

uint16_t Stream::TakeHapticStrength(bool *changed)
{
	uint32_t seq = haptic_seq.load();
	*changed = seq != haptic_seen;
	haptic_seen = seq;
	return haptic_strength.load();
}

void Stream::EventCb(ChiakiEvent *e, void *user)
{
	auto *self = (Stream *)user;
	StreamEvent se;
	se.type = e->type;
	se.ev = *e;
	switch(e->type)
	{
		case CHIAKI_EVENT_CONNECTED:
			self->connected = true;
			Log("Connected");
			break;
		case CHIAKI_EVENT_QUIT:
			se.text = e->quit.reason_str ? e->quit.reason_str : chiaki_quit_reason_string(e->quit.reason);
			if(!e->quit.reason_str)
				se.text = chiaki_quit_reason_string(e->quit.reason);
			se.error = chiaki_quit_reason_is_error(e->quit.reason);
			Log("Session ended: %s (%s)", chiaki_quit_reason_string(e->quit.reason), e->quit.reason_str ? e->quit.reason_str : "-");
			se.text = chiaki_quit_reason_string(e->quit.reason);
			if(e->quit.reason_str && *e->quit.reason_str)
			{
				se.text += std::string(" (") + e->quit.reason_str + ")";
				se.remote = e->quit.reason_str;
			}
			self->ended = true;
			break;
		case CHIAKI_EVENT_LOGIN_PIN_REQUEST:
			Log("Console asks for its login passcode");
			break;
		default:
			break;
	}
	std::lock_guard<std::mutex> g(self->event_mutex);
	self->events.push_back(std::move(se));
}

bool Stream::VideoCb(uint8_t *buf, size_t size, int32_t lost, bool recovered, void *user)
{
	auto *self = (Stream *)user;
	// runs synchronously inside libchiaki's frame flush, so the receiver's first-packet time is this frame's
	double arrive_ms = 0;
	ChiakiVideoReceiver *vr = self->session ? self->session.load()->stream_connection.video_receiver : nullptr;
	if(vr && vr->frame_first_packet_us)
		arrive_ms = (double)(chiaki_time_now_monotonic_us() - vr->frame_first_packet_us) / 1000.0;
	if(self->replay)
		self->replay->PushVideo(buf, size);
	return self->decoder.Push(buf, size, lost, recovered, arrive_ms);
}

void Stream::AudioHeaderTap(ChiakiAudioHeader *h, void *user)
{
	auto *self = (Stream *)user;
	if(self->replay)
		self->replay->PushAudioHeader(h->channels, (int)h->rate, (int)h->frame_size);
	if(self->opus_sink.header_cb)
		self->opus_sink.header_cb(h, self->opus_sink.user);
}

void Stream::AudioFrameTap(uint8_t *buf, size_t size, void *user)
{
	auto *self = (Stream *)user;
	if(self->replay)
		self->replay->PushAudio(buf, size);
	if(self->opus_sink.frame_cb)
		self->opus_sink.frame_cb(buf, size, self->opus_sink.user);
}

void Stream::RequestKeyframe()
{
	if(session && connected.load())
		chiaki_session_request_idr(session);
}

void Stream::AudioSettingsCb(uint32_t channels, uint32_t rate, void *user)
{
	auto *self = (Stream *)user;
	self->audio->Configure((int)channels, (int)rate);
}

void Stream::AudioFrameCb(int16_t *buf, size_t frames, void *user)
{
	((Stream *)user)->audio->Push(buf, frames);
}

void Stream::HapticsCb(uint8_t *buf, size_t size, void *user)
{
	auto *self = (Stream *)user;
	if(size < 4 || size % 4)
		return;
	if(self->audio->HapticsActive())
	{
		self->audio->PushHaptics(buf, size);
		return;
	}
	// no USB DualSense: turn the haptic waveform into plain rumble (average amplitude per 10 ms packet)
	const int16_t *s = (const int16_t *)buf;
	size_t n = size / 4;
	uint64_t sl = 0, sr = 0;
	for(size_t i = 0; i < n; i++)
	{
		sl += (uint64_t)std::abs((int)s[i * 2]) * 2;
		sr += (uint64_t)std::abs((int)s[i * 2 + 1]) * 2;
	}
	double v = (double)std::max(sl, sr) / (double)n;
	if(v < 100)
		v = 0;
	v *= self->rumble_mult;
	if(v > 65535)
		v = 65535;
	if(v > 0 && v < 512)
		v = 512;
	uint16_t strength = (uint16_t)v;
	if(strength != self->haptic_strength.load())
	{
		self->haptic_strength = strength;
		self->haptic_seq++;
	}
}

} // namespace fp
