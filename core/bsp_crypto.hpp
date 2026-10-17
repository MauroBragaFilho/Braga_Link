// Criptografia do BSP v2 (secoes 4.1 e 5.3 da especificacao): SHA-256, HMAC-SHA256, HKDF-SHA256
// (RFC 5869) e AES-128-GCM, atras da interface ICrypto.
//
// Implementacoes:
//  - Windows: CNG (bcrypt.dll) em bsp_crypto_win.cpp  -> make_system_crypto() (producao)
//  - Portatil de referencia (C++ puro, lenta, so para testes e como cruzamento): bsp_crypto_ref.cpp
// NUNCA registre em log o token, o Kt ou a chave de sessao.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bdsm::bsp {

using Bytes = std::vector<uint8_t>;

constexpr size_t kSha256Len = 32;
constexpr size_t kGcmTagLen = 16;
constexpr size_t kGcmNonceLen = 12;
constexpr size_t kAesKeyLen = 16;

// Uma chave AES-128-GCM pronta (criada uma vez por sessao; uso em UMA thread por vez).
class IGcm {
public:
	virtual ~IGcm() = default;
	// Decifra `ct` (sem a tag) para `out` (mesmo tamanho) e verifica a tag; false se a tag nao confere.
	virtual bool open(const uint8_t nonce[kGcmNonceLen], const uint8_t *aad, size_t aad_len, const uint8_t *ct,
			  size_t ct_len, const uint8_t tag[kGcmTagLen], uint8_t *out) = 0;
	// Cifra `pt` para `out_ct` (mesmo tamanho) e escreve a tag.
	virtual bool seal(const uint8_t nonce[kGcmNonceLen], const uint8_t *aad, size_t aad_len, const uint8_t *pt,
			  size_t pt_len, uint8_t *out_ct, uint8_t out_tag[kGcmTagLen]) = 0;
};

class ICrypto {
public:
	virtual ~ICrypto() = default;
	virtual const char *name() const = 0;
	virtual Bytes sha256(const uint8_t *data, size_t len) = 0;
	virtual Bytes hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len) = 0;
	// `key` com exatamente 16 bytes; nullptr se falhar.
	virtual std::unique_ptr<IGcm> make_aes128_gcm(const uint8_t *key, size_t key_len) = 0;
	virtual bool random_bytes(uint8_t *out, size_t len) = 0;
};

// Referencia portatil (so std). Sempre disponivel.
std::unique_ptr<ICrypto> make_reference_crypto();
// CNG no Windows; nullptr nos outros sistemas.
std::unique_ptr<ICrypto> make_system_crypto();
// Preferencia: CNG se existir, senao a referencia.
std::unique_ptr<ICrypto> make_default_crypto();

// ---- conveniencias sobre ICrypto -------------------------------------------------------------

Bytes to_bytes(const std::string &s);
std::string to_string(const Bytes &b);
std::string hex_encode(const Bytes &b);
bool hex_decode(const std::string &hex, Bytes &out);

inline Bytes sha256(ICrypto &c, const Bytes &d) { return c.sha256(d.data(), d.size()); }
inline Bytes hmac_sha256(ICrypto &c, const Bytes &key, const Bytes &d)
{
	return c.hmac_sha256(key.data(), key.size(), d.data(), d.size());
}

// HKDF-SHA256 (RFC 5869): Extract(salt, ikm) + Expand(info, length). length <= 255*32.
// Salt vazio = 32 bytes zero (como o RFC).
Bytes hkdf_sha256(ICrypto &c, const Bytes &ikm, const Bytes &salt, const Bytes &info, size_t length);

// Kt = SHA-256(token em UTF-8) (32 bytes). A fonte guarda so este hash (LinkAuthManager).
Bytes derive_kt(ICrypto &c, const std::string &token);

// Prova da FONTE no WELCOME (extensao opcional do app: `auth.proof`): HMAC-SHA256(Kt, nonceR || nonceS ||
// "BSP-WELCOME"). Quem a confere sabe que a fonte conhece o Kt (autenticacao mutua; impede uma fonte falsa).
Bytes welcome_proof(ICrypto &c, const Bytes &kt, const Bytes &nonce_r, const Bytes &nonce_s);

// proof = HMAC-SHA256(Kt, nonceR || "BSP-HELLO") (secao 4.1). `legacy_label` troca por "HELLO".
Bytes hello_proof(ICrypto &c, const Bytes &kt, const Bytes &nonce_r, bool legacy_label = false);
// Comparacao em tempo constante.
bool constant_time_equal(const Bytes &a, const Bytes &b);

// Chave de sessao (secao 5.3): HKDF(ikm=Kt, salt=nonceR||nonceS, info="BSP v2 key"||sessionId[4 bytes BE],
// L=20): chave AES-128 = OKM[0..16), salt32 = OKM[16..20).
struct SessionKeys {
	std::array<uint8_t, kAesKeyLen> key{};
	std::array<uint8_t, 4> salt32{};
};
SessionKeys derive_session_keys(ICrypto &c, const Bytes &kt, const Bytes &nonce_r, const Bytes &nonce_s,
				uint32_t session_id);

// Nonce GCM de 12 bytes: salt32(4) || ssrc(u32 BE) || extseq(u32 BE), extseq = rollover*65536 + seq.
std::array<uint8_t, kGcmNonceLen> make_gcm_nonce(const std::array<uint8_t, 4> &salt32, uint32_t ssrc,
						  uint32_t ext_seq);

} // namespace bdsm::bsp
