#include "stream.h"

#include <chiaki/time.h>
#include <chiaki/videoreceiver.h>
#include "applog.h"
#include "renderer.h"
#include "settings.h"
#include "capture.h"

#include <chiaki/streamconnection.h>

#include <cmath>
#include <cstring>

namespace fp {

Stream::~Stream() { Destroy(); }

bool Stream::Start(const Console &c, const std::string &ip, Renderer *renderer, Audio *a, HANDLE frame_event, const StreamOpts &o,
	bool want_hdr, std::string *error, Replay *rp)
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

	session = new ChiakiSession();
	ChiakiErrorCode err = chiaki_session_init(session, &info, ChiakiLogger());
	if(err != CHIAKI_ERR_SUCCESS)
	{
		*error = std::string("Session init failed: ") + chiaki_error_string(err);
		delete session;
		session = nullptr;
		decoder.Shutdown();
		return false;
	}
	chiaki_opus_decoder_init(&opus, ChiakiLogger());
	chiaki_opus_decoder_set_cb(&opus, AudioSettingsCb, AudioFrameCb, this);
	chiaki_opus_decoder_get_sink(&opus, &opus_sink);
	ChiakiAudioSink sink = {};
	sink.user = this;
	sink.header_cb = AudioHeaderTap;
	sink.frame_cb = AudioFrameTap;
	chiaki_session_set_audio_sink(session, &sink);
	if(replay)
		replay->SetFormat(h265, hdr, width, height);
	if(s.dualsense_features)
	{
		ChiakiAudioSink hs = {};
		hs.user = this;
		hs.frame_cb = HapticsCb;
		chiaki_session_set_haptics_sink(session, &hs);
	}
	chiaki_session_set_video_sample_cb(session, VideoCb, this);
	chiaki_session_set_event_cb(session, EventCb, this);
	ChiakiControllerState idle;
	chiaki_controller_state_set_idle(&idle);
	chiaki_session_set_controller_state(session, &idle);

	err = chiaki_session_start(session);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		*error = std::string("Session start failed: ") + chiaki_error_string(err);
		chiaki_session_fini(session);
		chiaki_opus_decoder_fini(&opus);
		delete session;
		session = nullptr;
		decoder.Shutdown();
		return false;
	}
	started = true;
	Log("Connecting to %s: %dx%d@%d, %d kbps, %s", host.c_str(), width, height, fps, o.bitrate_kbps, hdr ? "H.265 HDR10" : h265 ? "H.265" : "H.264");
	return true;
}

void Stream::Stop()
{
	if(session && started)
		chiaki_session_stop(session);
}

void Stream::Destroy()
{
	if(!session)
		return;
	if(started)
	{
		chiaki_session_stop(session);
		chiaki_session_join(session);
	}
	chiaki_session_fini(session);
	chiaki_opus_decoder_fini(&opus);
	delete session;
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

double Stream::RttMs() const { return session ? session->rtt_us / 1000.0 : 0; }
double Stream::MeasuredMbps() const { return session ? session->stream_connection.measured_bitrate : 0; }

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
	ChiakiVideoReceiver *vr = self->session ? self->session->stream_connection.video_receiver : nullptr;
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
