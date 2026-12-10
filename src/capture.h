// Screenshots and clips from the stream.
//  - Screenshot: the current video frame at full stream resolution (no UI), saved as PNG in Pictures\FoxPlay.
//  - Instant replay: the stream's own video packets (H.264/H.265, exactly as the PS5 sent them) and Opus
//    audio packets are kept in memory for the last N seconds. "Save clip" writes them into an MP4 in
//    Videos\FoxPlay without re-encoding, so it costs no quality and almost no CPU/GPU.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fp {

std::wstring ScreenshotDir();   // Pictures\FoxPlay
std::wstring ClipDir();         // Videos\FoxPlay

// Writes BGRA pixels to a PNG on a worker thread; done(ok, path) runs on that thread.
void SaveScreenshotAsync(std::vector<uint8_t> bgra, int w, int h, std::function<void(bool, std::wstring)> done);

class Replay
{
public:
	~Replay();
	// new session: forget everything. seconds = 0 turns the buffer off.
	void Reset(int seconds);
	void SetFormat(bool h265, bool hdr, int width, int height);
	bool Enabled() const { return seconds > 0; }

	// from libchiaki's threads
	void PushVideo(const uint8_t *buf, size_t size);
	void PushAudioHeader(int channels, int rate, int frame_size);
	void PushAudio(const uint8_t *buf, size_t size);

	// main thread
	bool WantsKeyframe(double now_ms);   // true at most every few seconds when the buffer needs a fresh start point
	double BufferedSeconds();            // how much a clip saved now would hold
	// Saves the buffer to an MP4 on a worker thread; false if there's nothing to save yet
	bool SaveClip(std::function<void(bool, std::wstring, double)> done);
	bool Saving() const { return saving.load(); }

private:
	struct Packet
	{
		double ms;
		bool key;
		std::shared_ptr<std::vector<uint8_t>> data;
	};
	void Prune(double now_ms);

	std::mutex mutex;
	std::deque<Packet> video, audio;
	int seconds = 0;
	bool h265 = true, hdr = false;
	int width = 0, height = 0;
	int a_channels = 2, a_rate = 48000, a_frame = 480;
	double last_key_ms = -1, last_request_ms = -1, key_gap_logged_ms = -1;
	int keys_seen = 0;
	int diag_packets = 0;
	std::vector<uint8_t> params;   // latest complete parameter sets (Annex-B), see ParamSets()
	std::map<int, std::vector<uint8_t>> param_nals;   // newest NAL per parameter-set type
	std::atomic<bool> saving{false};
	std::thread worker;
};

} // namespace fp
