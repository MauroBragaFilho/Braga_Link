// BSP v2: pacote RTP (RFC 3550, 12 bytes), extensao do numero de sequencia (rollover de 32 bits),
// janela anti-repeticao (1024) e decifragem AEAD AES-128-GCM do payload (secao 5). Logica pura.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "bsp_crypto.hpp"

namespace bdsm::bsp {

constexpr size_t kRtpHeaderLen = 12;
constexpr size_t kMaxDatagram = 1252;        // 12 RTP + 1200 payload + 16 tag (secao 5.1)
constexpr size_t kReplayWindow = 1024;       // secao 5.3

struct RtpHeader {
	bool marker = false;
	uint8_t pt = 0;
	uint16_t seq = 0;
	uint32_t ts = 0;
	uint32_t ssrc = 0;
	size_t payload_off = kRtpHeaderLen; // inicio do payload dentro do datagrama
	size_t payload_len = 0;             // tamanho do payload (sem padding)
	bool has_ext = false;
	uint8_t cc = 0;
	bool padding = false;
};

// Interpreta o cabecalho. Exige V=2. Sem `strict`, aceita CC>0, extensao e padding (e os remove do
// payload); com `strict` (usado com AEAD, onde o AAD sao exatamente os 12 primeiros bytes) so aceita
// P=0, X=0, CC=0. Devolve false se malformado ou truncado.
bool parse_rtp(const uint8_t *d, size_t n, RtpHeader &h, bool strict = false);

// Monta um datagrama RTP (12 bytes + payload). Usado por testes e simuladores em C++.
Bytes build_rtp(uint8_t pt, bool marker, uint16_t seq, uint32_t ts, uint32_t ssrc, const uint8_t *payload,
		size_t payload_len);

// RTCP (RFC 3550 sec. 6): distingue de RTP pelo byte do PT (192..223, RFC 5761).
bool is_rtcp(const uint8_t *d, size_t n);
struct RtcpSr {
	uint32_t ssrc = 0;
	uint64_t ntp = 0;   // 32.32 desde 1900
	uint32_t rtp_ts = 0;
	int64_t unix_ms() const; // milissegundos desde a epoca Unix
};
// Procura um SR (PT 200) dentro de um pacote RTCP composto.
bool parse_rtcp_sr(const uint8_t *d, size_t n, RtcpSr &out);
Bytes build_rtcp_sr(uint32_t ssrc, int64_t unix_ms, uint32_t rtp_ts, uint32_t packets, uint32_t octets);

// Extensao do numero de sequencia de 16 para 32 bits (RFC 3711 3.3.1: estima o rollover).
class SeqExtender {
public:
	// Devolve o indice estendido (rollover*65536+seq) estimado para `seq`, SEM atualizar o estado;
	// -1 se o pacote e anterior ao primeiro (antes do primeiro rollover).
	int64_t estimate(uint16_t seq) const;
	// Registra um pacote aceito (autenticado) com o indice devolvido por estimate().
	void commit(int64_t index);
	bool initialized() const { return init_; }
	uint32_t rollover() const { return roc_; }
	uint16_t highest_seq() const { return s_l_; }

private:
	bool init_ = false;
	uint32_t roc_ = 0;
	uint16_t s_l_ = 0;
};

// Janela deslizante anti-repeticao sobre indices estendidos.
class ReplayWindow {
public:
	explicit ReplayWindow(size_t size = kReplayWindow) : size_(size), bits_(size, false) {}
	// true se `index` ainda NAO foi visto e nao e velho demais (nao altera o estado).
	bool acceptable(uint64_t index) const;
	// Marca como visto (so apos a autenticacao do pacote).
	void commit(uint64_t index);
	uint64_t highest() const { return highest_; }

private:
	size_t size_;
	std::vector<bool> bits_; // bits_[i % size_] = visto
	bool any_ = false;
	uint64_t highest_ = 0;
};

enum class DecryptResult { Ok, Malformed, Replay, AuthFail };

// Decifra os pacotes de UM SSRC com a chave de sessao (compartilhada). Mantem a extensao do seq e a
// janela anti-repeticao deste SSRC. Uso em uma unica thread.
class RtpDecryptor {
public:
	RtpDecryptor(IGcm *gcm, const std::array<uint8_t, 4> &salt32, uint32_t ssrc)
		: gcm_(gcm), salt32_(salt32), ssrc_(ssrc)
	{
	}
	// `pkt`: datagrama inteiro (cabecalho + ciphertext + tag). Em Ok, `payload` recebe o texto claro e
	// `hdr` o cabecalho (payload_off/len referem-se ao texto claro: off=0).
	DecryptResult decrypt(const uint8_t *pkt, size_t n, Bytes &payload, RtpHeader &hdr);
	uint64_t replays() const { return replays_; }
	uint64_t auth_failures() const { return auth_fail_; }
	uint32_t ssrc() const { return ssrc_; }

private:
	IGcm *gcm_;
	std::array<uint8_t, 4> salt32_;
	uint32_t ssrc_;
	SeqExtender ext_;
	ReplayWindow win_;
	uint64_t replays_ = 0, auth_fail_ = 0;
};

// Cifra um payload e monta o datagrama (cabecalho(12) || ct || tag) como a fonte faz. `ext_seq` e o
// indice estendido (rollover*65536+seq) usado no nonce. Para testes/simuladores.
Bytes seal_rtp(IGcm &gcm, const std::array<uint8_t, 4> &salt32, uint8_t pt, bool marker, uint32_t ext_seq,
	       uint32_t ts, uint32_t ssrc, const uint8_t *payload, size_t payload_len);

} // namespace bdsm::bsp
