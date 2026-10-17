// BSP v2: desempacotadores RTP (secao 5.2) e utilitarios de bitstream. Logica pura.
//  - H.264: RFC 6184, packetization-mode=1 (NAL unica, STAP-A, FU-A) -> access units Annex-B
//  - HEVC:  RFC 7798 (NAL unica, AP, FU) -> access units Annex-B
//  - AAC:   RFC 3640 modo AAC-hbr (sizeLength=13, indexLength=3, indexDeltaLength=3)
//  - Opus:  RFC 7587 (um pacote Opus por pacote RTP)
// Os pacotes chegam AQUI na ordem (a reordenacao e do jitter buffer); um salto de `seq` e perda.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "bsp_crypto.hpp" // Bytes

namespace bdsm::bsp {

// ---- bitstream de video ----------------------------------------------------------------------

enum class NalCodec { H264, Hevc };

// Quebra um buffer Annex-B (00 00 01 / 00 00 00 01) em NAL units cruas (sem start code).
std::vector<Bytes> split_annexb(const uint8_t *data, size_t len);
// Annex-B -> AVCC (cada NAL precedida de 4 bytes de tamanho, big-endian).
Bytes annexb_to_avcc(const uint8_t *data, size_t len);
// AVCC (campo de tamanho de `length_size` bytes) -> Annex-B; vazio se inconsistente.
Bytes avcc_to_annexb(const uint8_t *data, size_t len, int length_size = 4);
// Anexa start code (00 00 00 01) + NAL.
void append_annexb_nal(Bytes &out, const uint8_t *nal, size_t len);
// Tipo da NAL (H.264: 5 bits; HEVC: 6 bits do primeiro byte >> 1).
int nal_type(NalCodec c, uint8_t first_byte);
// A NAL e de quadro-chave? (H.264: IDR=5; HEVC: IRAP 16..23)
bool nal_is_key(NalCodec c, int type);
bool nal_is_param_set(NalCodec c, int type); // H.264: 7,8; HEVC: 32,33,34
// SPS H.264: extrai largura x altura (considerando crop) ou false. Para diagnostico/testes.
bool h264_sps_dimensions(const uint8_t *sps, size_t len, int &width, int &height);

// ---- video -----------------------------------------------------------------------------------

struct VideoAu {
	uint32_t rtp_ts = 0;
	bool key = false;        // contem IDR / IRAP
	Bytes data;              // Annex-B, com start codes de 4 bytes
	int64_t first_arrival_ns = 0;
	int64_t last_arrival_ns = 0;
	int packets = 0;
};

struct VideoDepackStats {
	uint64_t packets = 0;
	uint64_t packets_lost = 0;          // buracos de seq vistos
	uint64_t aus_ok = 0;                // entregues
	uint64_t aus_corrupt = 0;           // descartados por perda dentro do quadro
	uint64_t aus_skipped_waiting_key = 0; // descartados porque o decodificador espera um IDR
	uint64_t nal_unsupported = 0;
	uint64_t malformed = 0;
};

class VideoDepacketizer {
public:
	explicit VideoDepacketizer(NalCodec codec) : codec_(codec) {}

	// SPS/PPS(/VPS) do WELCOME: injetados antes de um quadro-chave que nao os traga.
	void set_param_sets(const Bytes &vps, const Bytes &sps, const Bytes &pps);

	// Entrega um pacote (em ordem). Quadros completos sao anexados a `out`.
	void push(uint16_t seq, uint32_t ts, bool marker, const uint8_t *payload, size_t len, int64_t arrival_ns,
		  std::vector<VideoAu> &out);

	// Fecha o quadro em andamento (ex.: o jitter buffer decidiu que nao ha mais pacotes dele).
	void flush(std::vector<VideoAu> &out);

	// Reinicia (troca de FORMAT/reconexao): exige novo quadro-chave.
	void reset();
	// O decodificador falhou: descarta quadros P ate o proximo IDR (como apos uma perda).
	void require_key() { waiting_key_ = true; }

	// Um quadro foi perdido/corrompido desde a ultima consulta? (zera o indicador)
	bool take_frame_lost();
	// Ha um IDR pendente? (apos perda, os quadros P sao descartados ate chegar o proximo IDR)
	bool waiting_for_key() const { return waiting_key_; }
	const VideoDepackStats &stats() const { return stats_; }

private:
	void finish_au(std::vector<VideoAu> &out);
	void add_nal(const uint8_t *nal, size_t len);
	void abort_fragment();

	NalCodec codec_;
	Bytes vps_, sps_, pps_;
	bool have_seq_ = false;
	uint16_t last_seq_ = 0;
	bool have_au_ = false;
	uint32_t au_ts_ = 0;
	Bytes au_;
	bool au_corrupt_ = false, au_key_ = false, au_has_sps_ = false, au_has_pps_ = false, au_has_vps_ = false;
	bool au_gap_before_ = false; // houve perda logo antes do inicio deste quadro (so um IDR se recupera disso)
	int au_packets_ = 0;
	int64_t au_first_ns_ = 0, au_last_ns_ = 0;
	bool in_fu_ = false;
	bool waiting_key_ = true;
	bool frame_lost_ = false;
	VideoDepackStats stats_;
};

// ---- audio -----------------------------------------------------------------------------------

struct AudioAu {
	uint32_t rtp_ts = 0;
	Bytes data;
	int64_t arrival_ns = 0;
};

struct AscInfo {
	bool ok = false;
	int object_type = 0;  // 2 = AAC-LC
	int sample_rate = 0;
	int channels = 0;     // channelConfiguration (1 = mono, 2 = estereo...)
	int frame_length = 1024; // 1024 ou 960 (frameLengthFlag)
};
// Interpreta o AudioSpecificConfig (ISO 14496-3 1.6.2.1).
AscInfo parse_audio_specific_config(const uint8_t *d, size_t len);
// Monta um AudioSpecificConfig de 2 bytes (AAC-LC, 1024 amostras) quando o WELCOME nao traz um.
Bytes make_audio_specific_config(int object_type, int sample_rate, int channels);

struct AudioDepackStats {
	uint64_t packets = 0, packets_lost = 0, aus = 0, malformed = 0;
};

class AacDepacketizer {
public:
	explicit AacDepacketizer(int frame_length = 1024) : frame_length_(frame_length) {}
	void push(uint16_t seq, uint32_t ts, const uint8_t *payload, size_t len, int64_t arrival_ns,
		  std::vector<AudioAu> &out);
	const AudioDepackStats &stats() const { return stats_; }
	// Perda de pacotes de audio desde a ultima consulta (para o contador de descontinuidades).
	uint32_t take_lost() { uint32_t v = lost_pending_; lost_pending_ = 0; return v; }

private:
	int frame_length_;
	bool have_seq_ = false;
	uint16_t last_seq_ = 0;
	uint32_t lost_pending_ = 0;
	AudioDepackStats stats_;
};

// Opus (RFC 7587): o payload e o proprio pacote Opus. Devolve o numero de amostras (a 48 kHz) do
// pacote conforme o TOC (RFC 6716 3.1), ou 0 se invalido.
int opus_packet_samples(const uint8_t *d, size_t len);

class OpusDepacketizer {
public:
	void push(uint16_t seq, uint32_t ts, const uint8_t *payload, size_t len, int64_t arrival_ns,
		  std::vector<AudioAu> &out);
	const AudioDepackStats &stats() const { return stats_; }

private:
	bool have_seq_ = false;
	uint16_t last_seq_ = 0;
	AudioDepackStats stats_;
};

} // namespace bdsm::bsp
