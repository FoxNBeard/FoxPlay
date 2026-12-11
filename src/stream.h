// One Remote Play session (libchiaki): video -> Decoder, audio/haptics -> Audio, events -> main thread.
#pragma once

#include "audio.h"
#include "consoles.h"
#include "decoder.h"

#include <chiaki/opusdecoder.h>
#include <chiaki/session.h>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace fp {

class Renderer;

struct StreamEvent
{
	ChiakiEventType type;
	ChiakiEvent ev;          // copy (pointers inside are not valid)
	std::string text;        // quit reason
	std::string remote;      // the PS5's own words, e.g. "Server shutting down" (may be empty)
	bool error = false;
};

class Stream
{
public:
	~Stream();
	bool Start(const Console &c, const std::string &ip, Renderer *renderer, Audio *audio, HANDLE frame_event, const struct StreamOpts &opts,
		bool hdr, std::string *error,
		class Replay *replay = nullptr);
	// Over the internet: PlayStation Network sets up a direct link to the PS5 (on a worker thread; the
	// app polls Preparing()/PrepFailed()). Same settings as a local session otherwise.
	bool StartInternet(const Console &c, Renderer *renderer, Audio *audio, HANDLE frame_event, const struct StreamOpts &opts,
		bool hdr, std::string *error, class Replay *replay = nullptr);
	bool Internet() const { return internet; }
	bool Preparing() const { return prep_state.load() == 0 && prep.joinable(); }
	bool PrepFailed(std::string *why);
	std::string PrepStep();
	std::string FoundPsnUid();   // the PS5's PSN id found while connecting (to remember it)
	void RequestKeyframe();  // ask the PS5 for a fresh IDR frame (clip start point)
	void Stop();             // ask the session to end (non-blocking)
	void Destroy();          // join + free (main thread, never from a chiaki callback)
	bool Running() const { return started && !ended.load(); }
	bool Connected() const { return connected.load(); }
	bool Ended() const { return ended.load(); }

	void SetController(const ChiakiControllerState &s);
	void SetLoginPin(const std::string &pin);
	void GoToBed();
	bool PopEvent(StreamEvent *e);

	Decoder &Dec() { return decoder; }
	double RttMs() const;
	double MeasuredMbps() const;
	uint16_t TakeHapticStrength(bool *changed);
	std::string Host() const { return host; }
	int Width() const { return width; }
	int Height() const { return height; }
	int Fps() const { return fps; }
	bool H265() const { return h265; }
	bool Hdr() const { return hdr; }

private:
	bool Setup(const Console &c, const std::string &ip, Renderer *renderer, Audio *audio, HANDLE frame_event, const struct StreamOpts &opts,
		bool hdr, std::string *error, class Replay *replay, ChiakiConnectInfo *info);
	bool Begin(ChiakiConnectInfo &info, std::string *error);
	void PrepThread(Console c, ChiakiConnectInfo info);
	bool internet = false;
	std::thread prep;
	std::atomic<int> prep_state{0};   // 0 working, 1 started, 2 failed
	std::atomic<bool> prep_cancel{false};
	std::mutex prep_mutex;
	std::string prep_error, prep_step, found_uid;
	void *prep_hp = nullptr;          // ChiakiHolepunchSession while connecting (for cancel)
	static void EventCb(ChiakiEvent *e, void *user);
	static bool VideoCb(uint8_t *buf, size_t size, int32_t lost, bool recovered, void *user);
	static void AudioSettingsCb(uint32_t channels, uint32_t rate, void *user);
	static void AudioFrameCb(int16_t *buf, size_t frames, void *user);
	static void HapticsCb(uint8_t *buf, size_t size, void *user);
	static void AudioHeaderTap(ChiakiAudioHeader *h, void *user);
	static void AudioFrameTap(uint8_t *buf, size_t size, void *user);
	ChiakiAudioSink opus_sink{};   // the Opus decoder's own sink; the taps copy packets for clips, then forward
	class Replay *replay = nullptr;

	std::atomic<ChiakiSession *> session{nullptr};
	ChiakiOpusDecoder opus{};
	Decoder decoder;
	Audio *audio = nullptr;
	std::string host;
	std::atomic<bool> started{false};
	std::atomic<bool> connected{false};
	std::atomic<bool> ended{false};
	std::mutex event_mutex;
	std::deque<StreamEvent> events;
	std::atomic<uint16_t> haptic_strength{0};
	std::atomic<uint32_t> haptic_seq{0};
	uint32_t haptic_seen = 0;
	float rumble_mult = 1.0f;
	int width = 0, height = 0, fps = 0, bitrate_kbps = 0;
	bool h265 = true;
	bool hdr = false;
};

} // namespace fp
