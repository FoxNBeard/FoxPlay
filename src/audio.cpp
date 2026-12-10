#include "audio.h"
#include "applog.h"

#include <cstring>
#include <vector>

namespace fp {

void Audio::Configure(int ch, int r)
{
	std::lock_guard<std::mutex> g(mutex);
	if(out && ch == channels && r == rate)
		return;
	if(out)
		SDL_DestroyAudioStream(out);
	channels = ch;
	rate = r;
	SDL_AudioSpec spec = { SDL_AUDIO_S16, channels, rate };
	out = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
	if(!out)
	{
		Log("Audio output failed: %s", SDL_GetError());
		return;
	}
	SDL_ResumeAudioStreamDevice(out);
	Log("Audio: %d ch @ %d Hz, target buffer %d ms", channels, rate, buffer_ms);
}

void Audio::Push(const int16_t *pcm, size_t frames)
{
	std::lock_guard<std::mutex> g(mutex);
	if(!out)
		return;
	const int bytes_per_ms = rate / 1000 * channels * 2;
	int queued = SDL_GetAudioStreamQueued(out);
	// keep latency bounded: if the queue grew past 2x the target (clock drift, a hiccup), skip
	// incoming audio until it has drained back to the target
	if(queued > bytes_per_ms * buffer_ms * 2)
		catching_up = true;
	else if(queued <= bytes_per_ms * buffer_ms)
		catching_up = false;
	if(catching_up)
	{
		drops++;
		return;
	}
	SDL_PutAudioStreamData(out, pcm, (int)(frames * channels * 2));
}

float Audio::QueuedMs()
{
	std::lock_guard<std::mutex> g(mutex);
	if(!out)
		return 0;
	return SDL_GetAudioStreamQueued(out) / (float)(rate / 1000 * channels * 2);
}

void Audio::SetGain(float g)
{
	std::lock_guard<std::mutex> lock(mutex);
	if(out)
		SDL_SetAudioStreamGain(out, g);
	if(haptics)
		SDL_SetAudioStreamGain(haptics, g);
}

void Audio::Close()
{
	std::lock_guard<std::mutex> g(mutex);
	if(out)
		SDL_DestroyAudioStream(out);
	out = nullptr;
}

bool Audio::OpenHaptics()
{
	std::lock_guard<std::mutex> g(mutex);
	if(haptics)
		return true;
	int count = 0;
	SDL_AudioDeviceID *devs = SDL_GetAudioPlaybackDevices(&count);
	for(int i = 0; devs && i < count && !haptics; i++)
	{
		const char *name = SDL_GetAudioDeviceName(devs[i]);
		if(!name || !strstr(name, "DualSense"))
			continue;
		SDL_AudioSpec dev_spec;
		int frames = 0;
		if(SDL_GetAudioDeviceFormat(devs[i], &dev_spec, &frames) && dev_spec.channels < 4)
		{
			Log("DualSense audio device has %d channels, haptics need 4", dev_spec.channels);
			continue;
		}
		SDL_AudioSpec src = { SDL_AUDIO_S16, 4, 3000 };
		haptics = SDL_OpenAudioDeviceStream(devs[i], &src, nullptr, nullptr);
		if(haptics)
		{
			SDL_ResumeAudioStreamDevice(haptics);
			Log("Haptics: DualSense audio device '%s'", name);
		}
		else
			Log("Haptics device '%s' failed: %s", name, SDL_GetError());
	}
	SDL_free(devs);
	return haptics != nullptr;
}

void Audio::PushHaptics(const uint8_t *buf, size_t size)
{
	std::lock_guard<std::mutex> g(mutex);
	if(!haptics)
		return;
	// stereo -> 4 channels: front L/R silent, haptic motors on channels 3+4
	size_t frames = size / 4;
	int16_t tmp[4 * 64];
	if(frames > 64)
		frames = 64;
	const int16_t *in = (const int16_t *)buf;
	for(size_t i = 0; i < frames; i++)
	{
		tmp[i * 4 + 0] = 0;
		tmp[i * 4 + 1] = 0;
		tmp[i * 4 + 2] = in[i * 2 + 0];
		tmp[i * 4 + 3] = in[i * 2 + 1];
	}
	// stay close to real time (60 ms at most queued)
	if(SDL_GetAudioStreamQueued(haptics) > 3000 / 1000 * 4 * 2 * 60)
		SDL_ClearAudioStream(haptics);
	SDL_PutAudioStreamData(haptics, tmp, (int)(frames * 8));
}

void Audio::CloseHaptics()
{
	std::lock_guard<std::mutex> g(mutex);
	if(haptics)
		SDL_DestroyAudioStream(haptics);
	haptics = nullptr;
}

} // namespace fp
