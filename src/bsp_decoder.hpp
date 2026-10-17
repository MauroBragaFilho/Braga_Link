// Decodificacao do BSP com libavcodec (FFmpeg n8.1.2 do obs-deps; as DLLs vem do proprio OBS):
// H.264 / HEVC (video) e AAC / Opus (audio), em modo de BAIXA LATENCIA (flags low_delay, poucos
// threads, sem reordenacao). Sem OBS e sem Qt aqui; os quadros decodificados saem como "views" validas
// so durante o callback. Se o plugin for compilado sem FFmpeg (BDSM_HAVE_FFMPEG indefinido) as classes
// existem mas open() falha com uma mensagem clara.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "bsp_crypto.hpp" // Bytes
#include "bsp_depack.hpp"
#include "bsp_proto.hpp"

namespace bdsm_qt {

enum class PixFmt { None, I420, NV12, I444 };

struct VideoFrameView {
	int width = 0, height = 0;
	PixFmt fmt = PixFmt::None;
	const uint8_t *data[4] = {nullptr, nullptr, nullptr, nullptr};
	int linesize[4] = {0, 0, 0, 0};
	bool full_range = false;
	bool bt709 = true; // false = BT.601
	int64_t pts = 0;
};

struct AudioFrameView {
	int frames = 0;
	int channels = 0;
	int sample_rate = 0;
	const float *planes[8] = {nullptr};
	int64_t pts = 0;
};

// O plugin foi compilado COM FFmpeg e as DLLs (avcodec/avutil/swscale) estao carregaveis agora? No Windows o
// plugin as importa por delay-load (/DELAYLOAD): se o OBS em uso trouxer outra versao do FFmpeg, o plugin e o
// dock continuam carregando e so a fonte BSP avisa que nao ha decodificador.
bool ffmpeg_available();

class VideoDecoder {
public:
	VideoDecoder();
	~VideoDecoder();
	VideoDecoder(const VideoDecoder &) = delete;
	VideoDecoder &operator=(const VideoDecoder &) = delete;

	bool open(bdsm::bsp::NalCodec codec);
	void close();
	bool is_open() const;
	// Descarta o estado interno (apos perda/troca de formato).
	void flush();
	// Decodifica um access unit Annex-B. Chama `cb` para cada quadro produzido. false = erro do decodificador.
	bool decode(const uint8_t *annexb, size_t len, int64_t pts, const std::function<void(const VideoFrameView &)> &cb);
	const std::string &error() const { return error_; }
	uint64_t frames_out() const { return frames_out_; }
	uint64_t errors() const { return errors_; }

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	std::string error_;
	uint64_t frames_out_ = 0, errors_ = 0;
};

class AudioDecoder {
public:
	AudioDecoder();
	~AudioDecoder();
	AudioDecoder(const AudioDecoder &) = delete;
	AudioDecoder &operator=(const AudioDecoder &) = delete;

	// `config`: AudioSpecificConfig (AAC); vazio no Opus (o OpusHead e sintetizado).
	bool open(bdsm::bsp::AudioCodec codec, int sample_rate, int channels, const bdsm::bsp::Bytes &config);
	void close();
	bool is_open() const;
	void flush();
	bool decode(const uint8_t *data, size_t len, int64_t pts, const std::function<void(const AudioFrameView &)> &cb);
	const std::string &error() const { return error_; }
	uint64_t frames_out() const { return frames_out_; }
	uint64_t errors() const { return errors_; }

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	std::string error_;
	uint64_t frames_out_ = 0, errors_ = 0;
};

} // namespace bdsm_qt
