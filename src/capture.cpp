#include "capture.h"
#include "applog.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
}

#include <windows.h>
#include <shlobj.h>
#include <wincodec.h>

#include <cstring>
#include <map>
#include <ctime>

namespace fp {

static const double kKeyRequestAfterMs = 15000;   // ask the PS5 for a new start point when the newest is older
static const double kKeyRequestEveryMs = 10000;

static std::wstring KnownDir(REFKNOWNFOLDERID id, const wchar_t *fallback_env)
{
	PWSTR p = nullptr;
	std::wstring d;
	if(SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)) && p)
		d = p;
	if(p)
		CoTaskMemFree(p);
	if(d.empty())
	{
		wchar_t b[MAX_PATH];
		GetEnvironmentVariableW(fallback_env, b, MAX_PATH);
		d = b;
	}
	d += L"\\FoxPlay";
	CreateDirectoryW(d.c_str(), nullptr);
	return d;
}

std::wstring ScreenshotDir() { return KnownDir(FOLDERID_Pictures, L"USERPROFILE"); }
std::wstring ClipDir() { return KnownDir(FOLDERID_Videos, L"USERPROFILE"); }

static std::wstring Stamp()
{
	time_t t = time(nullptr);
	tm lt;
	localtime_s(&lt, &t);
	wchar_t b[64];
	wcsftime(b, 64, L"FoxPlay %Y-%m-%d %H-%M-%S", &lt);
	return b;
}

static std::wstring Unique(const std::wstring &dir, const std::wstring &ext)
{
	std::wstring base = dir + L"\\" + Stamp();
	std::wstring p = base + ext;
	for(int i = 2; GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; i++)
		p = base + L" (" + std::to_wstring(i) + L")" + ext;
	return p;
}


// ---------------------------------------------------------------- screenshots

static bool WritePng(const std::wstring &path, const std::vector<uint8_t> &bgra, int w, int h)
{
	// 24-bit: drop the alpha channel (always opaque)
	std::vector<uint8_t> bgr((size_t)w * h * 3);
	for(size_t i = 0, n = (size_t)w * h; i < n; i++)
		memcpy(&bgr[i * 3], &bgra[i * 4], 3);
	IWICImagingFactory *f = nullptr;
	IWICStream *s = nullptr;
	IWICBitmapEncoder *e = nullptr;
	IWICBitmapFrameEncode *fr = nullptr;
	bool ok = false;
	if(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))
		&& SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(path.c_str(), GENERIC_WRITE))
		&& SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &e)) && SUCCEEDED(e->Initialize(s, WICBitmapEncoderNoCache))
		&& SUCCEEDED(e->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h)))
	{
		WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
		ok = SUCCEEDED(fr->SetPixelFormat(&fmt)) && IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR)
			&& SUCCEEDED(fr->WritePixels(h, w * 3, (UINT)bgr.size(), bgr.data())) && SUCCEEDED(fr->Commit()) && SUCCEEDED(e->Commit());
	}
	if(fr) fr->Release();
	if(e) e->Release();
	if(s) s->Release();
	if(f) f->Release();
	if(!ok)
		DeleteFileW(path.c_str());
	return ok;
}

void SaveScreenshotAsync(std::vector<uint8_t> bgra, int w, int h, std::function<void(bool, std::wstring)> done)
{
	std::thread([px = std::move(bgra), w, h, done]() {
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		std::wstring path = Unique(ScreenshotDir(), L".png");
		bool ok = WritePng(path, px, w, h);
		Log("Screenshot %s: %dx%d", ok ? "saved" : "FAILED", w, h);
		CoUninitialize();
		done(ok, path);
	}).detach();
}

// ---------------------------------------------------------------- instant replay

// Does this Annex-B access unit start a new decodable sequence (IDR / IRAP)?
static bool IsKeyframe(const uint8_t *b, size_t n, bool h265)
{
	for(size_t i = 0; i + 4 < n; i++)
	{
		if(b[i] || b[i + 1] || !(b[i + 2] == 1 || (b[i + 2] == 0 && b[i + 3] == 1)))
			continue;
		size_t p = i + (b[i + 2] == 1 ? 3 : 4);
		if(p >= n)
			break;
		if(h265)
		{
			int t = (b[p] >> 1) & 0x3f;
			if(t >= 16 && t <= 21)
				return true;
			if(t < 16)
				return false;   // first picture NAL is not a random access point
		}
		else
		{
			int t = b[p] & 0x1f;
			if(t == 5)
				return true;
			if(t >= 1 && t <= 4)
				return false;
		}
		i = p;
	}
	return false;
}

// Collects the stream's parameter sets (H.265 VPS/SPS/PPS, H.264 SPS/PPS) from an access unit as Annex-B.
// The PS5 sends them with the very first picture only; later start points (requested IDR frames) come without,
// so a clip needs them added back or no player can decode it.
static std::vector<uint8_t> ParamSets(const uint8_t *b, size_t n, bool h265, std::map<int, std::vector<uint8_t>> *by_type = nullptr)
{
	std::vector<uint8_t> out;
	std::vector<size_t> starts;   // payload starts
	std::vector<size_t> heads;    // start-code starts
	for(size_t i = 0; i + 3 <= n; i++)
		if(!b[i] && !b[i + 1] && (b[i + 2] == 1 || (i + 3 < n && !b[i + 2] && b[i + 3] == 1)))
		{
			size_t p = i + (b[i + 2] == 1 ? 3 : 4);
			heads.push_back(i);
			starts.push_back(p);
			if(p < n)
			{
				int t = h265 ? (b[p] >> 1) & 0x3f : b[p] & 0x1f;
				if(h265 ? t < 32 : (t >= 1 && t <= 5))
					break;   // the picture starts here: nothing more to find (keeps this cheap for every frame)
			}
			i = p - 1;
		}
	for(size_t k = 0; k < starts.size(); k++)
	{
		size_t p = starts[k];
		if(p >= n)
			break;
		int t = h265 ? (b[p] >> 1) & 0x3f : b[p] & 0x1f;
		bool vcl = h265 ? t < 32 : (t >= 1 && t <= 5);
		if(vcl)
			break;   // parameter sets come before the picture; don't scan the picture data
		bool ps = h265 ? (t >= 32 && t <= 34) : (t == 7 || t == 8);
		if(!ps)
			continue;
		size_t end = k + 1 < heads.size() ? heads[k + 1] : n;
		static const uint8_t sc[4] = { 0, 0, 0, 1 };
		out.insert(out.end(), sc, sc + 4);
		out.insert(out.end(), b + p, b + end);
		if(by_type)
			(*by_type)[t] = std::vector<uint8_t>(b + p, b + end);
	}
	return out;
}

Replay::~Replay()
{
	if(worker.joinable())
		worker.join();
}

void Replay::SetFormat(bool is_h265, bool is_hdr, int w, int h)
{
	std::lock_guard<std::mutex> l(mutex);
	h265 = is_h265;
	hdr = is_hdr;
	width = w;
	height = h;
}

void Replay::Reset(int secs)
{
	std::lock_guard<std::mutex> l(mutex);
	video.clear();
	audio.clear();
	params.clear();
	param_nals.clear();
	seconds = secs;
	last_key_ms = last_request_ms = key_gap_logged_ms = -1;
	keys_seen = 0;
	diag_packets = 0;
}

void Replay::Prune(double now)
{
	// keep everything back to the newest start point that is at least `seconds` old
	double cutoff = now - seconds * 1000.0;
	size_t drop = 0;
	for(size_t i = 0; i < video.size() && video[i].ms <= cutoff; i++)
		if(video[i].key)
			drop = i;
	// safety net: never hold more than seconds + 60 s, start point or not
	while(drop < video.size() && video[drop].ms < now - (seconds + 60) * 1000.0)
		drop++;
	if(drop)
		video.erase(video.begin(), video.begin() + (long)drop);
	double first = video.empty() ? now : video.front().ms;
	while(!audio.empty() && audio.front().ms < first - 200)
		audio.pop_front();
}

void Replay::PushVideo(const uint8_t *buf, size_t size)
{
	if(seconds <= 0 || !size)
		return;
	double now = NowMs();
	bool key = IsKeyframe(buf, size, h265);
	if(diag_packets < 3)
	{
		// one-time diagnostics: what the first packets of a session contain (NAL unit types)
		std::string types;
		for(size_t i = 0; i + 4 < size && types.size() < 60; i++)
			if(!buf[i] && !buf[i + 1] && buf[i + 2] == 1)
			{
				types += std::to_string(h265 ? (buf[i + 3] >> 1) & 0x3f : buf[i + 3] & 0x1f) + " ";
				i += 2;
			}
		Log("Replay: packet %d, %zu bytes, NAL types %s%s", diag_packets, size, types.c_str(), key ? "(start point)" : "");
		diag_packets++;
	}
	auto data = std::make_shared<std::vector<uint8_t>>(buf, buf + size);
	// any packet may carry them (the PS5 can send them in their own packet ahead of the picture)
	std::map<int, std::vector<uint8_t>> found;
	ParamSets(buf, size, h265, &found);
	std::lock_guard<std::mutex> l(mutex);
	if(!found.empty())
	{
		// keep the newest of each kind (they may arrive one per packet); stored in decoding order by type number
		for(auto &f : found)
			param_nals[f.first] = std::move(f.second);
		std::vector<uint8_t> all;
		static const uint8_t sc[4] = { 0, 0, 0, 1 };
		for(auto &pn : param_nals)
		{
			all.insert(all.end(), sc, sc + 4);
			all.insert(all.end(), pn.second.begin(), pn.second.end());
		}
		bool complete = h265 ? param_nals.size() >= 3 : param_nals.size() >= 2;
		if(complete && params.empty())
			Log("Replay: parameter sets found (%zu bytes)", all.size());
		if(complete)
			params = std::move(all);
	}
	if(key)
	{
		if(last_key_ms >= 0 && keys_seen < 6)
			Log("Replay: start point after %.1f s", (now - last_key_ms) / 1000.0);
		keys_seen++;
		last_key_ms = now;
	}
	if(video.empty() && !key)
		return;   // a clip can only begin at a start point
	video.push_back({ now, key, std::move(data) });
	Prune(now);
}

void Replay::PushAudioHeader(int channels, int rate, int frame_size)
{
	std::lock_guard<std::mutex> l(mutex);
	a_channels = channels > 0 ? channels : 2;
	a_rate = rate > 0 ? rate : 48000;
	a_frame = frame_size > 0 ? frame_size : 480;
}

void Replay::PushAudio(const uint8_t *buf, size_t size)
{
	if(seconds <= 0 || !size)
		return;
	double now = NowMs();
	std::lock_guard<std::mutex> l(mutex);
	if(video.empty())
		return;
	audio.push_back({ now, false, std::make_shared<std::vector<uint8_t>>(buf, buf + size) });
}

bool Replay::WantsKeyframe(double now)
{
	if(seconds <= 0)
		return false;
	std::lock_guard<std::mutex> l(mutex);
	if(last_key_ms < 0)
		return false;   // the session's first picture is a start point anyway
	double age = now - last_key_ms;
	if(age < kKeyRequestAfterMs || (last_request_ms >= 0 && now - last_request_ms < kKeyRequestEveryMs))
		return false;
	last_request_ms = now;
	return true;
}

double Replay::BufferedSeconds()
{
	std::lock_guard<std::mutex> l(mutex);
	if(video.empty())
		return 0;
	return std::min((double)seconds, (NowMs() - video.front().ms) / 1000.0);
}

bool Replay::SaveClip(std::function<void(bool, std::wstring, double)> done)
{
	if(seconds <= 0 || saving.load())
		return false;
	std::deque<Packet> v, a;
	std::vector<uint8_t> ps;
	bool is265, ishdr;
	int w, h, ach, arate, aframe;
	{
		std::lock_guard<std::mutex> l(mutex);
		if(video.empty())
			return false;
		double cutoff = NowMs() - seconds * 1000.0;
		size_t start = 0;
		for(size_t i = 0; i < video.size() && video[i].ms <= cutoff; i++)
			if(video[i].key)
				start = i;
		v.assign(video.begin() + (long)start, video.end());
		a = audio;
		ps = params;
		is265 = h265;
		ishdr = hdr;
		w = width;
		h = height;
		ach = a_channels;
		arate = a_rate;
		aframe = a_frame;
	}
	if(v.size() < 2)
		return false;
	if(worker.joinable())
		worker.join();
	saving = true;
	if(ps.empty())
	{
		Log("Clip: no parameter sets seen yet");
		return false;
	}
	worker = std::thread([this, v = std::move(v), a = std::move(a), ps = std::move(ps), is265, ishdr, w, h, ach, arate, aframe, done]() {
		std::wstring path = Unique(ClipDir(), L".mp4");
		std::string u8 = Utf8(path);
		double t0 = v.front().ms;
		double len = (v.back().ms - t0) / 1000.0;
		AVFormatContext *oc = nullptr;
		bool ok = avformat_alloc_output_context2(&oc, nullptr, "mp4", u8.c_str()) >= 0 && oc;
		AVStream *vs = nullptr, *as = nullptr;
		if(ok)
		{
			vs = avformat_new_stream(oc, nullptr);
			vs->time_base = AVRational{ 1, 1000 };
			AVCodecParameters *p = vs->codecpar;
			p->codec_type = AVMEDIA_TYPE_VIDEO;
			p->codec_id = is265 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
			if(is265)
				p->codec_tag = MKTAG('h', 'v', 'c', '1');   // the tag Windows and Apple players expect
			p->width = w;
			p->height = h;
			// parameter sets as Annex-B extradata: the MP4 writer turns them into the hvcC/avcC box players need
			p->extradata = (uint8_t *)av_mallocz(ps.size() + AV_INPUT_BUFFER_PADDING_SIZE);
			memcpy(p->extradata, ps.data(), ps.size());
			p->extradata_size = (int)ps.size();
			p->color_range = AVCOL_RANGE_MPEG;
			if(ishdr)
			{
				p->color_primaries = AVCOL_PRI_BT2020;
				p->color_trc = AVCOL_TRC_SMPTE2084;
				p->color_space = AVCOL_SPC_BT2020_NCL;
			}
			else
			{
				p->color_primaries = AVCOL_PRI_BT709;
				p->color_trc = AVCOL_TRC_BT709;
				p->color_space = AVCOL_SPC_BT709;
			}
			if(!a.empty())
			{
				as = avformat_new_stream(oc, nullptr);
				as->time_base = AVRational{ 1, arate };
				AVCodecParameters *q = as->codecpar;
				q->codec_type = AVMEDIA_TYPE_AUDIO;
				q->codec_id = AV_CODEC_ID_OPUS;
				q->sample_rate = arate;
				av_channel_layout_default(&q->ch_layout, ach);
				q->frame_size = aframe;
				// OpusHead: version 1, channels, pre-skip 0, input rate, gain 0, mapping family 0
				q->extradata = (uint8_t *)av_mallocz(19 + AV_INPUT_BUFFER_PADDING_SIZE);
				q->extradata_size = 19;
				memcpy(q->extradata, "OpusHead", 8);
				q->extradata[8] = 1;
				q->extradata[9] = (uint8_t)ach;
				uint32_t r = (uint32_t)arate;
				memcpy(q->extradata + 12, &r, 4);
			}
			AVDictionary *opt = nullptr;
			av_dict_set(&opt, "movflags", "+faststart", 0);
			ok = avio_open(&oc->pb, u8.c_str(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(oc, &opt) >= 0;
			av_dict_free(&opt);
		}
		if(ok)
		{
			// interleave video (ms) and audio (continuous sample clock, anchored to its arrival) by time
			size_t vi = 0, ai = 0;
			while(ai < a.size() && a[ai].ms < t0)
				ai++;
			int64_t apts = ai < a.size() ? (int64_t)((a[ai].ms - t0) * arate / 1000.0) : 0;
			int64_t last_v = -1;
			AVPacket *pk = av_packet_alloc();
			while(ok && (vi < v.size() || ai < a.size()))
			{
				double vt = vi < v.size() ? v[vi].ms - t0 : 1e18;
				double at = ai < a.size() ? apts * 1000.0 / arate : 1e18;
				bool is_video = vt <= at;
				const Packet &src = is_video ? v[vi] : a[ai];
				// the first picture also carries the parameter sets in-band (some players only look there)
				bool lead = is_video && vi == 0 && ParamSets(src.data->data(), src.data->size(), is265).empty();
				size_t extra = lead ? ps.size() : 0;
				av_new_packet(pk, (int)(src.data->size() + extra));
				if(extra)
					memcpy(pk->data, ps.data(), extra);
				memcpy(pk->data + extra, src.data->data(), src.data->size());
				if(is_video)
				{
					int64_t t = std::max(last_v + 1, (int64_t)std::llround(vt));
					last_v = t;
					pk->pts = pk->dts = t;
					pk->duration = vi + 1 < v.size() ? std::max<int64_t>(1, std::llround(v[vi + 1].ms - v[vi].ms)) : 16;
					pk->stream_index = vs->index;
					if(src.key)
						pk->flags |= AV_PKT_FLAG_KEY;
					av_packet_rescale_ts(pk, AVRational{ 1, 1000 }, vs->time_base);
					vi++;
				}
				else
				{
					pk->pts = pk->dts = apts;
					pk->duration = aframe;
					pk->stream_index = as->index;
					av_packet_rescale_ts(pk, AVRational{ 1, arate }, as->time_base);
					apts += aframe;
					ai++;
				}
				if(av_interleaved_write_frame(oc, pk) < 0)
					ok = false;
			}
			av_packet_free(&pk);
			if(av_write_trailer(oc) < 0)
				ok = false;
		}
		if(oc)
		{
			if(oc->pb)
				avio_closep(&oc->pb);
			avformat_free_context(oc);
		}
		if(!ok)
			DeleteFileW(path.c_str());
		Log("Clip %s: %.1f s, %zu video + %zu audio packets%s", ok ? "saved" : "FAILED", len, v.size(), a.size(), ishdr ? ", HDR10" : "");
		saving = false;
		done(ok, path, len);
	});
	return true;
}

} // namespace fp
