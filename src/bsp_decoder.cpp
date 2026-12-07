#include "bsp_decoder.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#ifdef BDSM_HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libavutil/pixfmt.h>
#include <libavutil/samplefmt.h>
#include <libswscale/swscale.h>
}
#endif

#if defined(BDSM_HAVE_FFMPEG) && defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace bdsm_qt {

bool ffmpeg_available()
{
#ifndef BDSM_HAVE_FFMPEG
	return false;
#elif defined(_WIN32)
	// Os mesmos nomes de BDSM_FFMPEG_DELAYLOAD_DLLS no CMakeLists.txt (obs-deps 2026-07-15 = FFmpeg 8.1).
	static const bool ok = [] {
		const wchar_t *dlls[] = {L"avcodec-62.dll", L"avutil-60.dll", L"swscale-9.dll"};
		for (const wchar_t *d : dlls) {
			// mesma regra de busca do os_dlopen do OBS: pasta do aplicativo (bin4bit) incluida
			if (!GetModuleHandleW(d) && !LoadLibraryExW(d, nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS))
				return false;
		}
		return true;
	}();
	return ok;
#else
	return true;
#endif
}

#ifdef BDSM_HAVE_FFMPEG

namespace {

std::string av_err(int err)
{
	char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
	av_strerror(err, buf, sizeof buf);
	return buf;
}

// Copia o pacote para um buffer com o padding exigido pelos decodificadores (AV_INPUT_BUFFER_PADDING_SIZE).
void fill_packet(AVPacket *pkt, std::vector<uint8_t> &buf, const uint8_t *data, size_t len, int64_t pts)
{
	buf.assign(len + AV_INPUT_BUFFER_PADDING_SIZE, 0);
	if (len)
		std::memcpy(buf.data(), data, len);
	pkt->data = buf.data();
	pkt->size = (int)len;
	pkt->pts = pts;
	pkt->dts = pts;
}

} // namespace

// ------------------------------------------------------------------------------ video
struct VideoDecoder::Impl {
	AVCodecContext *ctx = nullptr;
	AVPacket *pkt = nullptr;
	AVFrame *frame = nullptr;
	AVFrame *conv = nullptr;
	SwsContext *sws = nullptr;
	std::vector<uint8_t> padded;

	~Impl() { release(); }
	// As DLLs do FFmpeg sao delay-load: QUALQUER chamada av_*/sws_* sem elas derruba o OBS (excecao
	// 0xC06D007E). Por isso so libera o que foi alocado; sem nada alocado (open nunca chamado ou DLLs
	// ausentes) nao toca no FFmpeg. Um ponteiro nao nulo garante que as DLLs ja estao carregadas.
	void release()
	{
		if (sws) {
			sws_freeContext(sws);
			sws = nullptr;
		}
		if (conv)
			av_frame_free(&conv);
		if (frame)
			av_frame_free(&frame);
		if (pkt)
			av_packet_free(&pkt);
		if (ctx)
			avcodec_free_context(&ctx);
	}
};

VideoDecoder::VideoDecoder() : impl_(new Impl) {}
VideoDecoder::~VideoDecoder() = default;

bool VideoDecoder::is_open() const { return impl_->ctx != nullptr; }

void VideoDecoder::close() { impl_->release(); }

void VideoDecoder::flush()
{
	if (impl_->ctx)
		avcodec_flush_buffers(impl_->ctx);
}

bool VideoDecoder::open(bdsm::bsp::NalCodec codec)
{
	if (!ffmpeg_available()) { // antes de qualquer chamada ao FFmpeg (delay-load)
		error_ = "DLLs do FFmpeg (avcodec-62/avutil-60/swscale-9) nao encontradas no OBS em uso";
		return false;
	}
	close();
	const AVCodec *c = avcodec_find_decoder(codec == bdsm::bsp::NalCodec::Hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
	if (!c) {
		error_ = "decodificador de video nao encontrado no FFmpeg do OBS";
		return false;
	}
	impl_->ctx = avcodec_alloc_context3(c);
	impl_->pkt = av_packet_alloc();
	impl_->frame = av_frame_alloc();
	if (!impl_->ctx || !impl_->pkt || !impl_->frame) {
		error_ = "sem memoria";
		close();
		return false;
	}
	// Baixa latencia: sem reordenacao de saida, atalhos rapidos permitidos, poucos threads e
	// paralelismo por FATIA (o por-quadro acrescenta thread_count quadros de atraso).
	impl_->ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
	impl_->ctx->flags2 |= AV_CODEC_FLAG2_FAST;
	impl_->ctx->thread_count = 2;
	impl_->ctx->thread_type = FF_THREAD_SLICE;
	int r = avcodec_open2(impl_->ctx, c, nullptr);
	if (r < 0) {
		error_ = "avcodec_open2: " + av_err(r);
		close();
		return false;
	}
	error_.clear();
	return true;
}

bool VideoDecoder::decode(const uint8_t *annexb, size_t len, int64_t pts, const std::function<void(const VideoFrameView &)> &cb)
{
	if (!impl_->ctx || !len)
		return false;
	fill_packet(impl_->pkt, impl_->padded, annexb, len, pts);
	int r = avcodec_send_packet(impl_->ctx, impl_->pkt);
	if (r < 0) {
		error_ = "avcodec_send_packet: " + av_err(r);
		++errors_;
		return false;
	}
	for (;;) {
		r = avcodec_receive_frame(impl_->ctx, impl_->frame);
		if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
			break;
		if (r < 0) {
			error_ = "avcodec_receive_frame: " + av_err(r);
			++errors_;
			return false;
		}
		AVFrame *f = impl_->frame;
		VideoFrameView v;
		v.width = f->width;
		v.height = f->height;
		v.pts = f->pts;
		v.full_range = f->color_range == AVCOL_RANGE_JPEG;
		switch (f->colorspace) {
		case AVCOL_SPC_BT709:
			v.bt709 = true;
			break;
		case AVCOL_SPC_BT470BG:
		case AVCOL_SPC_SMPTE170M:
			v.bt709 = false;
			break;
		default:
			v.bt709 = f->width >= 1280; // sem sinalizacao: HD em diante e BT.709
		}
		const AVFrame *src = f;
		AVPixelFormat pf = (AVPixelFormat)f->format;
		if (pf == AV_PIX_FMT_YUVJ420P) {
			pf = AV_PIX_FMT_YUV420P;
			v.full_range = true;
		} else if (pf == AV_PIX_FMT_YUVJ444P) {
			pf = AV_PIX_FMT_YUV444P;
			v.full_range = true;
		}
		if (pf == AV_PIX_FMT_YUV420P) {
			v.fmt = PixFmt::I420;
		} else if (pf == AV_PIX_FMT_NV12) {
			v.fmt = PixFmt::NV12;
		} else if (pf == AV_PIX_FMT_YUV444P) {
			v.fmt = PixFmt::I444;
		} else { // outro formato (10 bits, 4:2:2...): converte para I420 com o swscale
			if (!impl_->conv)
				impl_->conv = av_frame_alloc();
			if (!impl_->conv) {
				++errors_;
				av_frame_unref(f);
				continue;
			}
			av_frame_unref(impl_->conv);
			impl_->conv->format = AV_PIX_FMT_YUV420P;
			impl_->conv->width = f->width;
			impl_->conv->height = f->height;
			if (av_frame_get_buffer(impl_->conv, 32) < 0) {
				++errors_;
				av_frame_unref(f);
				continue;
			}
			impl_->sws = sws_getCachedContext(impl_->sws, f->width, f->height, pf, f->width, f->height,
							  AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
			if (!impl_->sws || sws_scale_frame(impl_->sws, impl_->conv, f) < 0) {
				++errors_;
				av_frame_unref(f);
				continue;
			}
			src = impl_->conv;
			v.fmt = PixFmt::I420;
		}
		for (int i = 0; i < 4; ++i) {
			v.data[i] = src->data[i];
			v.linesize[i] = src->linesize[i];
		}
		++frames_out_;
		cb(v);
		av_frame_unref(impl_->frame);
	}
	return true;
}

// ------------------------------------------------------------------------------ audio
struct AudioDecoder::Impl {
	AVCodecContext *ctx = nullptr;
	AVPacket *pkt = nullptr;
	AVFrame *frame = nullptr;
	std::vector<uint8_t> padded;
	std::vector<float> planar[8];

	~Impl() { release(); }
	// Mesma regra do video: so toca no FFmpeg (delay-load) para liberar o que foi alocado.
	void release()
	{
		if (frame)
			av_frame_free(&frame);
		if (pkt)
			av_packet_free(&pkt);
		if (ctx)
			avcodec_free_context(&ctx);
	}
};

AudioDecoder::AudioDecoder() : impl_(new Impl) {}
AudioDecoder::~AudioDecoder() = default;

bool AudioDecoder::is_open() const { return impl_->ctx != nullptr; }
void AudioDecoder::close() { impl_->release(); }
void AudioDecoder::flush()
{
	if (impl_->ctx)
		avcodec_flush_buffers(impl_->ctx);
}

bool AudioDecoder::open(bdsm::bsp::AudioCodec codec, int sample_rate, int channels, const bdsm::bsp::Bytes &config)
{
	if (!ffmpeg_available()) { // antes de qualquer chamada ao FFmpeg (delay-load)
		error_ = "DLLs do FFmpeg (avcodec-62/avutil-60/swscale-9) nao encontradas no OBS em uso";
		return false;
	}
	close();
	if (channels < 1 || channels > 8) {
		error_ = "numero de canais de audio nao suportado";
		return false;
	}
	const bool opus = codec == bdsm::bsp::AudioCodec::Opus;
	const AVCodec *c = avcodec_find_decoder(opus ? AV_CODEC_ID_OPUS : AV_CODEC_ID_AAC);
	if (!c) {
		error_ = "decodificador de audio nao encontrado no FFmpeg do OBS";
		return false;
	}
	impl_->ctx = avcodec_alloc_context3(c);
	impl_->pkt = av_packet_alloc();
	impl_->frame = av_frame_alloc();
	if (!impl_->ctx || !impl_->pkt || !impl_->frame) {
		error_ = "sem memoria";
		close();
		return false;
	}
	impl_->ctx->sample_rate = opus ? 48000 : sample_rate;
	av_channel_layout_default(&impl_->ctx->ch_layout, channels);
	bdsm::bsp::Bytes extra = config;
	if (opus && extra.empty()) { // OpusHead (RFC 7845 5.1), mapeamento de canais familia 0
		extra = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, (uint8_t)channels, 0, 0};
		for (int i = 0; i < 4; ++i)
			extra.push_back((uint8_t)((48000u >> (8 * i)) & 0xFF));
		extra.push_back(0);
		extra.push_back(0);
		extra.push_back(0);
	}
	if (!extra.empty()) {
		impl_->ctx->extradata = (uint8_t *)av_mallocz(extra.size() + AV_INPUT_BUFFER_PADDING_SIZE);
		if (!impl_->ctx->extradata) {
			error_ = "sem memoria";
			close();
			return false;
		}
		std::memcpy(impl_->ctx->extradata, extra.data(), extra.size());
		impl_->ctx->extradata_size = (int)extra.size();
	}
	impl_->ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
	impl_->ctx->thread_count = 1;
	int r = avcodec_open2(impl_->ctx, c, nullptr);
	if (r < 0) {
		error_ = "avcodec_open2 (audio): " + av_err(r);
		close();
		return false;
	}
	error_.clear();
	return true;
}

bool AudioDecoder::decode(const uint8_t *data, size_t len, int64_t pts, const std::function<void(const AudioFrameView &)> &cb)
{
	if (!impl_->ctx || !len)
		return false;
	fill_packet(impl_->pkt, impl_->padded, data, len, pts);
	int r = avcodec_send_packet(impl_->ctx, impl_->pkt);
	if (r < 0) {
		error_ = "avcodec_send_packet (audio): " + av_err(r);
		++errors_;
		return false;
	}
	for (;;) {
		r = avcodec_receive_frame(impl_->ctx, impl_->frame);
		if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
			break;
		if (r < 0) {
			error_ = "avcodec_receive_frame (audio): " + av_err(r);
			++errors_;
			return false;
		}
		AVFrame *f = impl_->frame;
		int ch = f->ch_layout.nb_channels;
		if (ch < 1 || ch > 8 || f->nb_samples <= 0) {
			av_frame_unref(f);
			continue;
		}
		AudioFrameView a;
		a.frames = f->nb_samples;
		a.channels = ch;
		a.sample_rate = f->sample_rate;
		a.pts = f->pts;
		const AVSampleFormat fmt = (AVSampleFormat)f->format;
		if (fmt == AV_SAMPLE_FMT_FLTP) {
			for (int c = 0; c < ch; ++c)
				a.planes[c] = (const float *)f->extended_data[c];
		} else { // FLT, S16, S16P, S32...: converte para float planar
			for (int c = 0; c < ch; ++c) {
				auto &pl = impl_->planar[c];
				pl.resize((size_t)f->nb_samples);
				for (int i = 0; i < f->nb_samples; ++i) {
					float v = 0.f;
					switch (fmt) {
					case AV_SAMPLE_FMT_FLT:
						v = ((const float *)f->data[0])[(size_t)i * ch + c];
						break;
					case AV_SAMPLE_FMT_S16:
						v = ((const int16_t *)f->data[0])[(size_t)i * ch + c] / 32768.0f;
						break;
					case AV_SAMPLE_FMT_S16P:
						v = ((const int16_t *)f->extended_data[c])[i] / 32768.0f;
						break;
					case AV_SAMPLE_FMT_S32:
						v = (float)(((const int32_t *)f->data[0])[(size_t)i * ch + c] / 2147483648.0);
						break;
					case AV_SAMPLE_FMT_S32P:
						v = (float)(((const int32_t *)f->extended_data[c])[i] / 2147483648.0);
						break;
					case AV_SAMPLE_FMT_FLTP:
					default:
						break;
					}
					pl[(size_t)i] = v;
				}
				a.planes[c] = pl.data();
			}
		}
		++frames_out_;
		cb(a);
		av_frame_unref(f);
	}
	return true;
}

#else // sem FFmpeg: so o esqueleto (o plugin informa a limitacao e a fonte nao decodifica)

struct VideoDecoder::Impl {};
struct AudioDecoder::Impl {};
VideoDecoder::VideoDecoder() : impl_(new Impl) {}
VideoDecoder::~VideoDecoder() = default;
bool VideoDecoder::open(bdsm::bsp::NalCodec)
{
	error_ = "plugin compilado sem FFmpeg (libavcodec)";
	return false;
}
void VideoDecoder::close() {}
bool VideoDecoder::is_open() const { return false; }
void VideoDecoder::flush() {}
bool VideoDecoder::decode(const uint8_t *, size_t, int64_t, const std::function<void(const VideoFrameView &)> &)
{
	return false;
}
AudioDecoder::AudioDecoder() : impl_(new Impl) {}
AudioDecoder::~AudioDecoder() = default;
bool AudioDecoder::open(bdsm::bsp::AudioCodec, int, int, const bdsm::bsp::Bytes &)
{
	error_ = "plugin compilado sem FFmpeg (libavcodec)";
	return false;
}
void AudioDecoder::close() {}
bool AudioDecoder::is_open() const { return false; }
void AudioDecoder::flush() {}
bool AudioDecoder::decode(const uint8_t *, size_t, int64_t, const std::function<void(const AudioFrameView &)> &)
{
	return false;
}

#endif

} // namespace bdsm_qt
