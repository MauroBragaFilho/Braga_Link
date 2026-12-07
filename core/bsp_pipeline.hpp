// BSP v2: PIPELINE DO RECEPTOR (puro, sem rede, sem relogio proprio, sem decodificador).
// datagrama UDP -> (AEAD) -> reordenacao (janela de 64) -> desempacotador -> quadros/AUs de audio com o
// instante de reproducao (jitter buffer adaptativo + relogio comum A/V) -> poll().
// Tambem decide quando pedir PLI (>= 500 ms entre pedidos, so se o proximo IDR esta a > 300 ms) e monta
// o REPORT de 250 ms. O chamador fornece `now_ns` (relogio monotonico) em todas as chamadas.
// Uma unica thread por vez (a thread de midia do plugin).
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "bsp_crypto.hpp"
#include "bsp_depack.hpp"
#include "bsp_feedback.hpp"
#include "bsp_jitter.hpp"
#include "bsp_proto.hpp"
#include "bsp_recovery.hpp"
#include "bsp_rtp.hpp"

namespace bdsm::bsp {

constexpr int64_t kPliMinIntervalNs = 500 * kNsPerMs;   // secao 6.4
constexpr int64_t kPliIdrSoonNs = 300 * kNsPerMs;       // secao 6.4: IDR agendado em <= 300 ms: nao pede
constexpr int64_t kReportIntervalNs = 250 * kNsPerMs;   // secao 6.1
constexpr int64_t kStartupKeyGraceNs = 300 * kNsPerMs;  // sem IDR ha 300 ms depois do 1o pacote: pede

struct PipelineConfig {
	Welcome welcome;      // da fonte (ou o FORMAT mais recente)
	Bytes nonce_r;        // nonce do HELLO (para a chave AEAD)
	Bytes kt;             // SHA-256(token); vazio = sem chave (so valido com aead=false)
	LatencyPreset preset = LatencyPreset::Balanced;
};

struct TimedVideo {
	VideoAu au;
	int64_t playout_ns = 0; // instante local em que o quadro deve sair
};
struct TimedAudio {
	AudioAu au;
	int64_t playout_ns = 0;
};

struct PipelineStats {
	uint64_t datagrams = 0, bytes = 0;
	uint64_t video_packets = 0, audio_packets = 0;
	uint64_t video_lost = 0, audio_lost = 0;
	uint64_t video_late = 0, video_duplicates = 0, video_reordered = 0;
	uint64_t frames_ok = 0, frames_corrupt = 0, frames_skipped = 0;
	uint64_t audio_aus = 0;
	uint64_t auth_failures = 0, replays = 0, malformed = 0, unknown_ssrc = 0;
	uint64_t plis = 0;
	// Fase 2: recuperacao de perda
	bool nack = false, fec = false;         // negociados no WELCOME
	uint64_t nack_packets = 0, nack_messages = 0, nack_recovered = 0;
	uint64_t fec_packets = 0, fec_recovered = 0, fec_unrecoverable = 0;
	uint32_t kbps = 0;
	uint32_t fps = 0;
	double jitter_ms = 0;
	double delay_ms = 0;
	double buffer_ms = 0;   // quanto tempo de video ja decodificavel esta retido
	double loss_pct = 0;    // perda de video acumulada (%)
	bool aead = false;
	bool shared_clock = false; // A/V alinhados por SR
};

class ReceiverPipeline {
public:
	// `crypto` precisa viver mais que o pipeline.
	ReceiverPipeline(ICrypto &crypto, const PipelineConfig &cfg);

	bool ok() const { return error_.empty(); }
	const std::string &error() const { return error_; }
	bool aead() const { return aead_; }

	// Novo formato (FORMAT da fonte): reinicia os fluxos mantendo a chave de sessao.
	void reconfigure(const Welcome &w);
	void set_preset(LatencyPreset p) { delay_.set_preset(p); }
	// RTT suavizado do HEARTBEAT (ms); <= 0 = ainda sem medida. Usado pela politica de NACK.
	void set_rtt_ms(double ms) { rtt_ms_ = ms; }

	// Um datagrama UDP de midia recebido em `now_ns`.
	void on_datagram(const uint8_t *d, size_t n, int64_t now_ns);
	// SR do canal de controle (mapeamento NTP<->RTP).
	void on_sr(const SrMsg &sr);

	// Move para as saidas o que ja pode sair em `now_ns` (video e audio, em ordem).
	void poll(int64_t now_ns, std::vector<TimedVideo> &video, std::vector<TimedAudio> &audio);
	// Proximo instante em que vale chamar poll() (ns); -1 se nada a esperar.
	int64_t next_wakeup_ns() const;

	// O decodificador nao conseguiu decodificar: exige um IDR (descarta P ate la) e passa a pedir PLI.
	void need_keyframe();

	// Politica do PLI. true = enviar agora (e registra o instante).
	bool take_pli_request(int64_t now_ns);
	// REPORT de 250 ms: true quando e hora de enviar `out`.
	bool take_report(int64_t now_ns, FbReport &out);
	// NACKs a enviar agora (secao 6.2 e 0.2 item 4); nada se a fonte nao negociou NACK.
	void take_nacks(int64_t now_ns, std::vector<FbNack> &out);

	// Ultimo instante em que chegou um datagrama valido de midia (-1 = nunca).
	int64_t last_media_ns() const { return last_media_ns_; }
	uint32_t video_ssrc() const { return video_ssrc_; }
	PipelineStats stats(int64_t now_ns);

private:
	struct Stream;
	void handle_rtcp(const uint8_t *d, size_t n);
	void handle_fec(const uint8_t *d, size_t n, int64_t now_ns);
	// Poe no buffer de reordenacao um pacote de video reconstruido pelo FEC.
	void push_recovered(std::vector<FecSource> &rec, int64_t now_ns);
	void pump(int64_t now_ns);
	int64_t reorder_wait_ns() const;
	static int64_t sane_playout(int64_t computed, int64_t arrival_ns, int64_t now_ns, int64_t delay_ns);
	void setup_streams();

	ICrypto &crypto_;
	PipelineConfig cfg_;
	std::string error_;
	bool aead_ = false;
	SessionKeys keys_;
	std::unique_ptr<IGcm> gcm_;

	uint32_t video_ssrc_ = 0, audio_ssrc_ = 0;
	bool has_audio_ = false;
	NalCodec nal_codec_ = NalCodec::H264;
	bool audio_opus_ = false;
	int audio_frame_len_ = 1024;

	std::unique_ptr<RtpDecryptor> dec_v_, dec_a_, dec_f_;
	ReorderBuffer reo_v_, reo_a_;
	std::unique_ptr<VideoDepacketizer> dep_v_;
	AacDepacketizer dep_aac_;
	OpusDepacketizer dep_opus_;
	JitterEstimator jit_v_, jit_a_;
	AdaptiveDelay delay_;
	MediaSync sync_;
	FrameScheduler<TimedVideo> sch_v_;
	FrameScheduler<TimedAudio> sch_a_;

	BitrateMeter rate_, fps_;
	IntervalLoss loss_v_, loss_a_; // perda ANTES da recuperacao (0.2 item 6)

	// Fase 2
	bool nack_enabled_ = false, fec_enabled_ = false;
	uint32_t fec_ssrc_ = 0;
	FecDecoder fec_;
	NackGenerator nack_v_, nack_a_;
	NackBudget nack_budget_;
	DelayGradient grad_;
	double rtt_ms_ = 0;
	uint64_t accepted_v_ = 0, accepted_a_ = 0;   // pacotes aceitos no buffer (originais + recuperados)
	uint64_t recovered_v_ = 0, recovered_a_ = 0; // recuperados por NACK ou FEC
	uint64_t lost_carry_v_ = 0, lost_carry_a_ = 0; // perdas dos buffers anteriores (FORMAT recria os buffers)
	bool have_last_vts_ = false;
	uint32_t last_vts_ = 0;

	int64_t last_media_ns_ = -1;
	int64_t first_video_ns_ = -1;
	int64_t last_key_ns_ = -1;
	int64_t last_pli_ns_ = -1;
	int64_t last_report_ns_ = -1;
	bool key_pending_ = false; // perdemos um quadro: precisamos de um IDR
	PipelineStats st_;
};

} // namespace bdsm::bsp
