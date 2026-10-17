// BSP v2 (secao 6.1): pacotes de RETORNO receptor -> fonte (UDP para `feedbackPort`), binarios
// little-endian com cabecalho comum de 6 bytes: 'B','F', version(u8)=2, type(u8), len(u16 LE) =
// tamanho do corpo em bytes. (A spec nao fixa o tamanho de `len`; esta e a decisao do receptor.)
#pragma once

#include <cstdint>

#include "bsp_crypto.hpp" // Bytes

namespace bdsm::bsp {

constexpr uint8_t kFeedbackVersion = 2;
constexpr size_t kFeedbackHeaderLen = 6;
constexpr size_t kFeedbackMaxLen = 64; // maior corpo aceito pelo parser

enum class FeedbackType : uint8_t { Report = 1, Nack = 2, Pli = 3, SrEcho = 4 };

struct FbReport {
	uint32_t ts_ms = 0;
	uint16_t highest_seq_v = 0;
	uint8_t loss_frac_v = 0; // 0..255
	uint16_t jitter_ms = 0;
	int16_t delay_grad_us = 0;
	uint16_t buffer_ms = 0;
	uint16_t recv_kbps = 0;
	uint8_t loss_frac_a = 0;
};

struct FbNack {
	uint32_t ssrc = 0;
	uint16_t base_seq = 0;
	uint16_t bitmask = 0;
};

struct FbMessage {
	FeedbackType type = FeedbackType::Pli;
	FbReport report;
	FbNack nack;
	uint32_t pli_ssrc = 0;
	Bytes echo;
};

Bytes build_feedback_report(const FbReport &r);
Bytes build_feedback_nack(const FbNack &n);
Bytes build_feedback_pli(uint32_t ssrc);
Bytes build_feedback_sr_echo(const Bytes &opaque);

// Interpretador com limites (usado em testes e por quem implementa a fonte em C++).
// false se magic/versao/tamanho estiverem errados.
bool parse_feedback(const uint8_t *d, size_t n, FbMessage &out);

} // namespace bdsm::bsp
