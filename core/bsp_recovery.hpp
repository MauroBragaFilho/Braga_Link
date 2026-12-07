// BSP v2, Fase 2 (secao 6 e decisoes da 0.2 da especificacao): recuperacao de perda no RECEPTOR.
// - FEC XOR (PT 98, SSRC proprio): interpretacao do pacote de paridade e recuperacao de 1 perda por grupo.
// - Politica de NACK por prazo: so pede o que ainda pode ser usado, ate 2 vezes por pacote, com intervalo
//   minimo de RTT + 10 ms e teto de 200 pacotes/s.
// - Tendencia do atraso de chegada (delayGradUs do REPORT).
// Logica pura: o tempo entra como parametro (ns de um relogio monotonico do chamador).
#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <vector>

#include "bsp_crypto.hpp"   // Bytes
#include "bsp_feedback.hpp" // FbNack

namespace bdsm::bsp {

// ---------------------------------------------------------------- FEC XOR
constexpr uint8_t kFecPayloadType = 98;
constexpr size_t kFecHeaderLen = 10; // baseSeq u16, K u8, lengthRecovery u16, tsRecovery u32, mRecovery u8
constexpr int kFecMaxK = 16;

struct FecHeader {
	uint16_t base_seq = 0;
	uint8_t k = 0;
	uint16_t length_recovery = 0;
	uint32_t ts_recovery = 0;
	uint8_t m_recovery = 0;
};

// Um pacote de video protegido (payload RTP em claro).
struct FecSource {
	uint16_t seq = 0;
	uint32_t ts = 0;
	bool marker = false;
	Bytes payload;
};

// Payload do pacote FEC (texto claro, antes do AEAD) para `group` (seqs consecutivos a partir do 1o).
// Usado por testes e simuladores; a fonte real e o app.
Bytes build_fec_payload(const std::vector<FecSource> &group);
// false se o payload for curto, K fora de 1..16 ou a paridade vazia.
bool parse_fec_payload(const uint8_t *d, size_t n, FecHeader &h, const uint8_t *&parity, size_t &parity_len);

struct FecStats {
	uint64_t fec_packets = 0;   // pacotes FEC validos recebidos
	uint64_t recovered = 0;     // pacotes de video reconstruidos
	uint64_t malformed = 0;
	uint64_t unrecoverable = 0; // grupos descartados com 2 ou mais perdas
};

// Guarda os ultimos 1024 pacotes de video (em claro) e os grupos FEC pendentes; quando um grupo fica com
// exatamente 1 pacote faltando, reconstroi esse pacote. Uma unica thread.
class FecDecoder {
public:
	FecDecoder();
	// Pacote de video autenticado recebido (original ou retransmitido). Pode completar um grupo pendente.
	void on_media(uint16_t seq, uint32_t ts, bool marker, const uint8_t *payload, size_t len,
		      std::vector<FecSource> &recovered);
	// Payload (em claro) de um pacote FEC. false = malformado.
	bool on_fec(const uint8_t *d, size_t n, std::vector<FecSource> &recovered);
	const FecStats &stats() const { return st_; }
	void reset();

	static constexpr size_t kHistory = 1024;
	static constexpr size_t kMaxPending = 64;

private:
	struct Slot {
		bool valid = false;
		uint16_t seq = 0;
		uint32_t ts = 0;
		bool marker = false;
		Bytes payload;
	};
	struct Group {
		FecHeader h;
		Bytes parity;
	};
	const Slot *find(uint16_t seq) const;
	void store(uint16_t seq, uint32_t ts, bool marker, const uint8_t *payload, size_t len);
	// 0 = resolvido (nada faltando ou recuperado), 1 = ainda pendente, 2 = sem chance (velho demais)
	int try_group(const Group &g, std::vector<FecSource> &recovered);

	std::vector<Slot> hist_;
	std::deque<Group> pending_;
	bool have_newest_ = false;
	uint16_t newest_ = 0;
	FecStats st_;
};

// ---------------------------------------------------------------- NACK
// Pacote faltando no buffer de reordenacao: indice estendido do seq e o instante em que o receptor desiste
// dele (depois disso ele ja nao serve: e o "instante de reproducao" da secao 6.2 para este receptor).
struct MissingPacket {
	int64_t index = 0;
	int64_t deadline_ns = 0;
};

// Teto de 200 pacotes/s de NACK, compartilhado entre os fluxos (janela deslizante de 1 s).
class NackBudget {
public:
	explicit NackBudget(int per_second = 200) : per_s_(per_second) {}
	int available(int64_t now_ns);
	void spend(int n, int64_t now_ns);

private:
	int per_s_;
	std::deque<std::pair<int64_t, int>> used_;
	int sum_ = 0;
	void prune(int64_t now_ns);
};

struct NackStats {
	uint64_t packets = 0;   // pedidos de pacote (um pacote pedido 2 vezes conta 2)
	uint64_t messages = 0;  // datagramas NACK
	uint64_t recovered = 0; // pacotes que chegaram depois de pedidos
	uint64_t skipped_deadline = 0, skipped_budget = 0;
};

// Estado de NACK de UM SSRC.
class NackGenerator {
public:
	static constexpr int kMaxPerPacket = 2;
	static constexpr int64_t kSafetyNs = 5 * 1000000LL;     // RTT/2 + 5 ms
	static constexpr int64_t kRetryExtraNs = 10 * 1000000LL; // RTT + 10 ms entre pedidos
	static constexpr double kDefaultRttMs = 10.0;

	explicit NackGenerator(uint32_t ssrc = 0) : ssrc_(ssrc) {}
	void set_ssrc(uint32_t ssrc) { ssrc_ = ssrc; }
	// `missing` em ordem crescente de indice; `rtt_ms` <= 0 = ainda sem medida (usa 10 ms).
	void take(const std::vector<MissingPacket> &missing, double rtt_ms, int64_t now_ns, NackBudget &budget,
		  std::vector<FbNack> &out);
	// Chegou (ou foi reconstruido) o pacote `index`. true se ele tinha sido pedido por NACK.
	bool on_arrival(int64_t index);
	// O pacote `index` foi reconstruido por outro meio (FEC): esquece o pedido sem contar como recuperado.
	void forget(int64_t index) { state_.erase(index); }
	// Esquece o estado de indices anteriores a `first_index` (ja entregues ou dados como perdidos).
	void forget_before(int64_t first_index);
	const NackStats &stats() const { return st_; }
	void reset();

private:
	struct State {
		int count = 0;
		int64_t last_ns = 0;
	};
	uint32_t ssrc_;
	std::map<int64_t, State> state_;
	NackStats st_;
};

// Agrupa seqs (em ordem crescente de indice) em mensagens Generic NACK (PID + BLP de 16 bits).
void pack_nacks(uint32_t ssrc, const std::vector<int64_t> &indices, std::vector<FbNack> &out);

// ---------------------------------------------------------------- tendencia do atraso (delayGradUs)
// Atraso relativo = chegada - tempo RTP do 1o pacote de cada quadro de video NOVO (quadros antigos, p.ex.
// retransmissoes, nao contam). A cada REPORT: media desta janela - media da anterior, suavizada (EWMA 1/2),
// em us; abaixo de +-1000 us vai 0 (ruido); limitada a +-32767. Sem quadros na janela: 0 e recomeca.
class DelayGradient {
public:
	explicit DelayGradient(uint32_t clock_hz = 90000) : hz_(clock_hz) {}
	void on_packet(uint32_t rtp_ts, int64_t arrival_ns);
	int16_t take();
	void reset();

	static constexpr double kDeadBandUs = 1000.0;

private:
	uint32_t hz_;
	bool have_ts_ = false;
	uint32_t last_ts_ = 0;
	int64_t ext_ts_ = 0;     // timestamp estendido (relativo ao 1o quadro)
	int64_t arrival0_ = 0;
	double sum_ns_ = 0;
	int n_ = 0;
	bool have_prev_ = false;
	double prev_mean_ns_ = 0;
	double smooth_ns_ = 0;
};

} // namespace bdsm::bsp
