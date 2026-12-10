// Hardware H.264/H.265 decoding with FFmpeg D3D11VA on the renderer's own D3D11 device (zero copy).
// Decoding runs on libchiaki's video thread as soon as a frame arrives; the newest decoded frame
// is handed to the render loop through a one-slot mailbox (older undisplayed frames are dropped).
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <windows.h>

struct AVCodecContext;
struct AVFrame;
struct AVBufferRef;

namespace fp {

class Renderer;

// When/how long each step took for one frame (QPC milliseconds)
struct FrameTiming
{
	double received = 0;    // last packet of the frame arrived (frame complete)
	double arrive_ms = 0;   // first packet -> last packet of the frame
	double decode_ms = 0;   // complete -> decoded
};

struct DecodeStats
{
	std::atomic<uint64_t> frames{0};
	std::atomic<uint64_t> dropped{0};      // decoded but replaced before it was shown
	std::atomic<uint64_t> lost{0};         // frames the network lost
	std::atomic<uint64_t> errors{0};
	std::atomic<uint64_t> bytes{0};
	std::atomic<double> decode_ms{0};     // last receive -> decoded time
};

class Decoder
{
public:
	bool Init(Renderer *renderer, bool h265, HANDLE frame_event);
	void Shutdown();
	// libchiaki video callback (network thread). Returns false if the frame couldn't be decoded.
	bool Push(uint8_t *buf, size_t size, int32_t frames_lost, bool recovered, double arrive_ms = 0);
	// Render loop: takes the newest frame (caller owns it: av_frame_free). nullptr if nothing new.
	AVFrame *Take(double *t_received_ms, FrameTiming *timing = nullptr);
	DecodeStats &Stats() { return stats; }
	const char *HwName() const { return hw_name; }

private:
	Renderer *renderer = nullptr;
	AVCodecContext *ctx = nullptr;
	AVBufferRef *hw_device = nullptr;
	HANDLE event = nullptr;
	std::mutex mailbox_mutex;
	AVFrame *mailbox = nullptr;
	double mailbox_t = 0;
	FrameTiming mailbox_timing;
	AVFrame *scratch = nullptr;
	DecodeStats stats;
	const char *hw_name = "none";
};

} // namespace fp
