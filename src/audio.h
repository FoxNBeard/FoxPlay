// Game audio (Opus -> PCM -> default output) and DualSense haptics (USB: the controller's audio channels 3+4).
#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace fp {

class Audio
{
public:
	void SetBufferMs(int ms) { buffer_ms = ms; }
	void Configure(int channels, int rate);          // from the Opus decoder's settings callback
	void Push(const int16_t *pcm, size_t frames);    // interleaved
	void Close();
	void SetGain(float g);                           // game audio + haptics volume (fades)
	float QueuedMs();
	uint64_t Drops() const { return drops.load(); }

	bool OpenHaptics();                               // DualSense over USB; false if not present
	void PushHaptics(const uint8_t *buf, size_t size); // 3 kHz stereo s16 from the console
	void CloseHaptics();
	bool HapticsActive() const { return haptics != nullptr; }

private:
	std::mutex mutex;
	SDL_AudioStream *out = nullptr;
	int channels = 2, rate = 48000;
	int buffer_ms = 30;
	bool catching_up = false;
	std::atomic<uint64_t> drops{0};
	SDL_AudioStream *haptics = nullptr;
};

} // namespace fp
