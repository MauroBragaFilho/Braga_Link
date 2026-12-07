// BSP v2 (secoes 8 e 9): reordenacao (janela de 64), jitter buffer adaptativo, relogio de reproducao
// comum para video e audio (SR NTP<->RTP) e medidores. Logica pura: o tempo entra como parametro
// (nanossegundos de um relogio monotonico do chamador), nada aqui le o relogio do sistema.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <vector>

#include "bsp_crypto.hpp" // Bytes
#include "bsp_recovery.hpp" // MissingPacket
#include "bsp_rtp.hpp"

namespace bdsm::bsp {

constexpr int64_t kNsPerMs = 1000000LL;
constexpr int64_t kNsPerSec = 1000000000LL;

// ---------------------------------------------------------------- reordenacao de pacotes
struct BufferedPacket {
	uint16_t seq = 0;
	uint32_t ts = 0;
	bool marker = false;
	Bytes payload;
	int64_t arrival_ns = 0;
	int64_t index = 0; // seq estendido (preenchido pelo ReorderBuffer)
};

struct ReorderStats {
	uint64_t received = 0;
	uint64_t duplicates = 0;
	uint64_t late = 0;       // chegaram depois de a lacuna ter sido dada como perdida
	uint64_t lost = 0;       // pacotes dados como perdidos (lacunas puladas)
	uint64_t reordered = 0;  // chegaram fora de ordem mas a tempo
	uint64_t resets = 0;     // salto grande no seq (fonte reiniciou): buffer reiniciado
};

// Entrega os pacotes de UM SSRC em ordem. Uma lacuna e esperada ate `max_wait` (contado da chegada do
// primeiro pacote depois da lacuna) ou ate o intervalo passar de `window` pacotes; depois e dada como
// perdida. Pacote que chega depois disso e descartado ("atrasado alem do instante de reproducao").
class ReorderBuffer {
public:
	explicit ReorderBuffer(size_t window = 64) : window_(window) {}

	enum class Insert { Ok, Duplicate, Late, Reset };
	Insert push(BufferedPacket &&p);
	// Move para `out` os pacotes prontos, na ordem.
	void pop_ready(int64_t now_ns, int64_t max_wait_ns, std::vector<BufferedPacket> &out);
	// Quando o proximo pacote retido vence a espera (para o chamador dormir ate la); -1 se nada retido.
	int64_t next_deadline_ns(int64_t max_wait_ns) const;
	// Pacotes faltando entre o proximo a entregar e o maior recebido, com o instante em que cada lacuna
	// sera dada como perdida (chegada do 1o pacote depois dela + `max_wait_ns`; nunca antes da lacuna
	// anterior). Para a politica de NACK. No maximo `max_out` itens, em ordem crescente.
	void missing(int64_t max_wait_ns, std::vector<MissingPacket> &out, size_t max_out = 512) const;
	// Indice estendido do proximo pacote a entregar (os anteriores ja sairam ou foram dados como perdidos).
	int64_t next_index() const { return next_; }
	// Indice estendido do ultimo pacote aceito por push() (Ok/Reset).
	int64_t last_index() const { return last_index_; }
	size_t pending() const { return buf_.size(); }
	uint16_t highest_seq() const { return ext_.highest_seq(); }
	const ReorderStats &stats() const { return stats_; }
	void reset();

private:
	size_t window_;
	SeqExtender ext_;
	bool started_ = false;
	int64_t next_ = 0;
	int64_t last_index_ = -1;
	std::map<int64_t, BufferedPacket> buf_;
	ReorderStats stats_;
};

// ---------------------------------------------------------------- jitter buffer adaptativo
enum class LatencyPreset { Low = 0, Balanced = 1, Stable = 2 };
int preset_min_delay_ms(LatencyPreset p);   // 40 / 80 / 150
LatencyPreset preset_from_int(int v);       // fora da faixa -> Balanced

// Jitter de chegada (RFC 3550 6.4.1), em milissegundos.
class JitterEstimator {
public:
	explicit JitterEstimator(uint32_t clock_hz) : hz_(clock_hz) {}
	void on_packet(uint32_t rtp_ts, int64_t arrival_ns);
	double jitter_ms() const { return jitter_ms_; }
	void reset() { have_ = false; jitter_ms_ = 0; }

private:
	uint32_t hz_;
	bool have_ = false;
	int64_t last_arrival_ns_ = 0;
	uint32_t last_ts_ = 0;
	double jitter_ms_ = 0;
};

// Alvo = max(minDelay, 2*jitter + 5 ms), limitado a [40, 250] ms; sobe na hora, desce no maximo
// `down_ms_per_s` por segundo (evita oscilacao). O atraso efetivo e o maior entre o alvo e o
// `latencyMs` do WELCOME (secao 8).
class AdaptiveDelay {
public:
	AdaptiveDelay(LatencyPreset preset, int welcome_latency_ms = 0);
	void set_preset(LatencyPreset p);
	void set_welcome_latency(int ms) { welcome_ms_ = std::clamp(ms, 0, 250); }
	void update(double jitter_ms, int64_t now_ns);
	double target_ms() const { return target_ms_; }
	// atraso de reproducao em uso (ms)
	double delay_ms() const { return std::max(target_ms_, (double)welcome_ms_); }
	int64_t delay_ns() const { return (int64_t)(delay_ms() * 1e6); }

	static constexpr double kMinMs = 40, kMaxMs = 250, kDownMsPerS = 10;

private:
	double raw_target(double jitter_ms) const;
	int min_ms_;
	int welcome_ms_;
	double target_ms_;
	bool init_ = false;
	int64_t last_ns_ = 0;
};

// ---------------------------------------------------------------- tempo de midia e reproducao comum
enum class StreamKind { Video = 0, Audio = 1 };

// Mapeia o timestamp RTP (32 bits, com volta) para tempo de midia em ns. Com SR (NTP<->RTP): tempo de
// parede da fonte; sem SR: relativo ao primeiro pacote do fluxo.
class StreamTimeline {
public:
	explicit StreamTimeline(uint32_t clock_hz) : hz_(clock_hz) {}
	int64_t unwrap(uint32_t ts); // extensao de 32 bits (volta a cada ~13 h em 90 kHz)
	void on_sr(int64_t ntp_ms, uint32_t rtp_ts);
	bool has_sr() const { return has_sr_; }
	// Tempo de midia (ns) de um timestamp estendido.
	// `use_sr`: usar o tempo de parede da fonte (se houver SR); senao relativo ao 1o pacote.
	int64_t media_ns(int64_t ext_ts, bool use_sr) const;
	uint32_t clock_hz() const { return hz_; }

private:
	uint32_t hz_;
	bool have_ = false;
	int64_t base_ext_ = 0;     // 1o timestamp estendido visto
	uint32_t last_raw_ = 0;
	int64_t last_ext_ = 0;
	bool has_sr_ = false;
	int64_t sr_ext_ = 0;
	int64_t sr_wall_ns_ = 0;
};

// Menor "transito" (chegada local - tempo de midia) numa janela deslizante: referencia do caminho sem
// fila. O instante de reproducao de uma amostra e media + offset + atraso.
class OffsetTracker {
public:
	explicit OffsetTracker(int buckets = 10, int64_t bucket_ns = kNsPerSec) : n_(buckets), bucket_ns_(bucket_ns) {}
	void observe(int64_t media_ns, int64_t arrival_ns);
	bool ready() const { return !mins_.empty(); }
	int64_t offset_ns() const;
	void reset() { mins_.clear(); }

private:
	int n_;
	int64_t bucket_ns_;
	std::deque<std::pair<int64_t, int64_t>> mins_; // (indice do balde, menor transito)
};

// Relogio de reproducao comum a video e audio. Quando os DOIS fluxos (ou o unico existente) tem SR,
// usa o tempo de parede da fonte e UM offset compartilhado: o audio e o video ficam alinhados pelo
// instante de captura. Sem SR, cada fluxo usa o proprio offset (alinhamento aproximado pela chegada).
class MediaSync {
public:
	MediaSync(uint32_t video_hz, uint32_t audio_hz, bool has_audio);
	void on_sr(int64_t ntp_ms, bool has_v, uint32_t vrtp, bool has_a, uint32_t artp);
	// Registra a chegada de um pacote (antes do jitter buffer).
	void observe(StreamKind s, uint32_t rtp_ts, int64_t arrival_ns);
	// Instante local (ns) em que a amostra/quadro deve sair. `ext_ts` vem de unwrap(). -1 se ainda nao ha
	// referencia no dominio de tempo em uso (o chamador usa chegada + atraso).
	int64_t playout_ns(StreamKind s, int64_t ext_ts, int64_t delay_ns) const;
	int64_t unwrap(StreamKind s, uint32_t ts) { return tl_[(int)s].unwrap(ts); }
	bool shared_domain() const;
	bool has_sr(StreamKind s) const { return tl_[(int)s].has_sr(); }
	void reset();

private:
	StreamTimeline tl_[2];
	OffsetTracker off_shared_, off_[2];
	bool has_audio_;
};

// ---------------------------------------------------------------- fila de quadros por instante de saida
template<class T> class FrameScheduler {
public:
	// Instante de saida nao decrescente (um atraso menor nao ultrapassa o quadro anterior).
	void push(T &&item, int64_t playout_ns)
	{
		playout_ns = std::max(playout_ns, last_playout_);
		last_playout_ = playout_ns;
		q_.push_back({std::move(item), playout_ns});
	}
	// Entrega, em ordem, tudo cujo instante ja chegou; se a fila passar de `max_items`, entrega o excesso
	// imediatamente (limite de memoria/latencia).
	void pop_due(int64_t now_ns, std::vector<T> &out, size_t max_items = 120)
	{
		while (!q_.empty() && (q_.front().due <= now_ns || q_.size() > max_items)) {
			out.push_back(std::move(q_.front().item));
			q_.pop_front();
		}
	}
	int64_t next_due_ns() const { return q_.empty() ? -1 : q_.front().due; }
	int64_t last_due_ns() const { return q_.empty() ? -1 : q_.back().due; }
	size_t size() const { return q_.size(); }
	void clear()
	{
		q_.clear();
		last_playout_ = 0;
	}

private:
	struct Entry {
		T item;
		int64_t due;
	};
	std::deque<Entry> q_;
	int64_t last_playout_ = 0;
};

// ---------------------------------------------------------------- medidores
// Taxa de bits recebida (janela de 1 s em 10 divisoes de 100 ms).
class BitrateMeter {
public:
	void add(size_t bytes, int64_t now_ns);
	// kbps na ultima janela de 1 s (ate `now_ns`)
	uint32_t kbps(int64_t now_ns);
	// soma bruta da janela de 1 s (para contar eventos por segundo, p.ex. quadros)
	uint64_t sum(int64_t now_ns);
	void reset();

private:
	void advance(int64_t now_ns);
	int64_t bin_start_ns_ = 0;
	bool init_ = false;
	uint64_t bins_[10] = {0};
	int cur_ = 0;
};

// Fracao de perda por intervalo (como o RR do RTCP), em 0..255.
class IntervalLoss {
public:
	void add(uint64_t received_total, uint64_t lost_total);
	// fracao desde a ultima chamada (0..255) e reinicia o intervalo
	uint8_t take();

private:
	uint64_t cur_recv_ = 0, cur_lost_ = 0, last_recv_ = 0, last_lost_ = 0;
};

} // namespace bdsm::bsp
