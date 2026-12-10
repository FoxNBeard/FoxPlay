#include "decoder.h"
#include "applog.h"
#include "renderer.h"

#include <d3d11.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/pixdesc.h>
}

namespace fp {

static void LockFn(void *c) { static_cast<std::recursive_mutex *>(c)->lock(); }
static void UnlockFn(void *c) { static_cast<std::recursive_mutex *>(c)->unlock(); }

static AVPixelFormat GetFormat(AVCodecContext *c, const AVPixelFormat *fmts)
{
	for(const AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
	{
		if(*p != AV_PIX_FMT_D3D11)
			continue;
		AVBufferRef *frames = nullptr;
		if(avcodec_get_hw_frames_parameters(c, c->hw_device_ctx, AV_PIX_FMT_D3D11, &frames) < 0)
			break;
		auto *fc = (AVHWFramesContext *)frames->data;
		auto *f = (AVD3D11VAFramesContext *)fc->hwctx;
		f->BindFlags |= D3D11_BIND_SHADER_RESOURCE;   // the presenter samples decoder surfaces directly
		fc->initial_pool_size += 3;                    // mailbox + frame on screen + spare
		if(av_hwframe_ctx_init(frames) < 0)
		{
			av_buffer_unref(&frames);
			break;
		}
		av_buffer_unref(&c->hw_frames_ctx);
		c->hw_frames_ctx = frames;
		Log("Decoder surfaces: %dx%d, %s, pool %d", fc->width, fc->height, av_get_pix_fmt_name(fc->sw_format), fc->initial_pool_size);
		return AV_PIX_FMT_D3D11;
	}
	Log("D3D11VA hardware decoding is not available for this stream");
	return AV_PIX_FMT_NONE;
}

bool Decoder::Init(Renderer *r, bool h265, HANDLE frame_event)
{
	renderer = r;
	event = frame_event;
	const AVCodec *codec = avcodec_find_decoder(h265 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
	if(!codec)
	{
		Log("FFmpeg has no %s decoder", h265 ? "HEVC" : "H.264");
		return false;
	}
	ctx = avcodec_alloc_context3(codec);
	ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;   // output each frame as soon as it's decoded
	ctx->thread_count = 1;                    // no frame threading: it adds a frame of delay per thread
	ctx->get_format = GetFormat;

	hw_device = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
	auto *dc = (AVHWDeviceContext *)hw_device->data;
	auto *d = (AVD3D11VADeviceContext *)dc->hwctx;
	d->device = renderer->Device();
	d->device->AddRef();                      // FFmpeg releases it on uninit
	d->lock = LockFn;
	d->unlock = UnlockFn;
	d->lock_ctx = &renderer->Lock();
	if(av_hwdevice_ctx_init(hw_device) < 0)
	{
		Log("av_hwdevice_ctx_init failed");
		Shutdown();
		return false;
	}
	ctx->hw_device_ctx = av_buffer_ref(hw_device);
	if(avcodec_open2(ctx, codec, nullptr) < 0)
	{
		Log("avcodec_open2 failed");
		Shutdown();
		return false;
	}
	scratch = av_frame_alloc();
	hw_name = h265 ? "HEVC / D3D11VA" : "H.264 / D3D11VA";
	Log("Decoder ready: %s", hw_name);
	return true;
}

void Decoder::Shutdown()
{
	{
		std::lock_guard<std::mutex> g(mailbox_mutex);
		if(mailbox)
			av_frame_free(&mailbox);
	}
	if(scratch)
		av_frame_free(&scratch);
	if(ctx)
		avcodec_free_context(&ctx);
	if(hw_device)
		av_buffer_unref(&hw_device);
}

bool Decoder::Push(uint8_t *buf, size_t size, int32_t frames_lost, bool, double arrive_ms)
{
	if(!ctx)
		return false;
	double t0 = NowMs();
	stats.bytes += size;
	if(frames_lost > 0)
		stats.lost += (uint64_t)frames_lost;
	AVPacket *pkt = av_packet_alloc();
	pkt->data = buf;
	pkt->size = (int)size;
	int r = avcodec_send_packet(ctx, pkt);
	if(r == AVERROR(EAGAIN))
	{
		// shouldn't happen with LOW_DELAY: drain and retry once
		while(avcodec_receive_frame(ctx, scratch) == 0)
			av_frame_unref(scratch);
		r = avcodec_send_packet(ctx, pkt);
	}
	av_packet_free(&pkt);
	if(r < 0)
	{
		char e[128];
		av_make_error_string(e, sizeof(e), r);
		if(stats.errors++ < 20)
			Log("Decode error: %s", e);
		return false;
	}
	while(true)
	{
		r = avcodec_receive_frame(ctx, scratch);
		if(r == AVERROR(EAGAIN) || r == AVERROR_EOF)
			break;
		if(r < 0)
		{
			stats.errors++;
			return false;
		}
		AVFrame *f = av_frame_alloc();
		av_frame_move_ref(f, scratch);
		{
			std::lock_guard<std::mutex> g(mailbox_mutex);
			if(mailbox)
			{
				av_frame_free(&mailbox);
				stats.dropped++;
			}
			mailbox = f;
			mailbox_t = t0;
			mailbox_timing.received = t0;
			mailbox_timing.arrive_ms = arrive_ms;
			mailbox_timing.decode_ms = NowMs() - t0;
		}
		stats.frames++;
		stats.decode_ms = NowMs() - t0;
		SetEvent(event);
	}
	return true;
}

AVFrame *Decoder::Take(double *t_received_ms, FrameTiming *timing)
{
	std::lock_guard<std::mutex> g(mailbox_mutex);
	AVFrame *f = mailbox;
	mailbox = nullptr;
	if(t_received_ms)
		*t_received_ms = mailbox_t;
	if(timing)
		*timing = mailbox_timing;
	return f;
}

} // namespace fp
