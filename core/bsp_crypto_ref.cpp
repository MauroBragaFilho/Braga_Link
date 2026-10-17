// Implementacao PORTATIL de referencia (so std): SHA-256 (FIPS 180-4), HMAC (RFC 2104/4231),
// AES-128 (FIPS 197) e GCM (NIST SP 800-38D, IV de 96 bits). E curta e clara, NAO e otimizada nem
// resistente a canal lateral: serve para os testes (com vetores oficiais) e como cruzamento da
// implementacao CNG do Windows. A producao usa make_system_crypto() (bsp_crypto_win.cpp).
#include <algorithm>
#include <cstring>
#include <random>

#include "bsp_crypto.hpp"

namespace bdsm::bsp {

namespace {

// ------------------------------------------------------------------------------------ SHA-256
struct Sha256 {
	uint32_t h[8];
	uint8_t buf[64];
	uint64_t total = 0;
	size_t fill = 0;

	Sha256()
	{
		static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
						 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
		std::memcpy(h, init, sizeof h);
	}
	static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
	void block(const uint8_t *p)
	{
		static const uint32_t k[64] = {
			0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
			0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
			0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
			0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
			0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
			0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
			0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
			0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
		uint32_t w[64];
		for (int i = 0; i < 16; ++i)
			w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) |
			       p[4 * i + 3];
		for (int i = 16; i < 64; ++i) {
			uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
			uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; ++i) {
			uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
			uint32_t ch = (e & f) ^ (~e & g);
			uint32_t t1 = hh + S1 + ch + k[i] + w[i];
			uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
			uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
			uint32_t t2 = S0 + mj;
			hh = g;
			g = f;
			f = e;
			e = d + t1;
			d = c;
			c = b;
			b = a;
			a = t1 + t2;
		}
		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
		h[5] += f;
		h[6] += g;
		h[7] += hh;
	}
	void update(const uint8_t *d, size_t n)
	{
		total += n;
		while (n) {
			size_t take = std::min(n, sizeof buf - fill);
			std::memcpy(buf + fill, d, take);
			fill += take;
			d += take;
			n -= take;
			if (fill == 64) {
				block(buf);
				fill = 0;
			}
		}
	}
	Bytes finish()
	{
		uint64_t bits = total * 8;
		uint8_t pad = 0x80;
		update(&pad, 1);
		uint8_t zero = 0;
		while (fill != 56)
			update(&zero, 1);
		uint8_t len[8];
		for (int i = 0; i < 8; ++i)
			len[i] = (uint8_t)(bits >> (56 - 8 * i));
		update(len, 8);
		Bytes out(32);
		for (int i = 0; i < 8; ++i) {
			out[4 * i] = (uint8_t)(h[i] >> 24);
			out[4 * i + 1] = (uint8_t)(h[i] >> 16);
			out[4 * i + 2] = (uint8_t)(h[i] >> 8);
			out[4 * i + 3] = (uint8_t)h[i];
		}
		return out;
	}
};

Bytes sha256_raw(const uint8_t *d, size_t n)
{
	Sha256 s;
	if (n)
		s.update(d, n);
	return s.finish();
}

Bytes hmac_raw(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len)
{
	uint8_t k[64] = {0};
	if (key_len > 64) {
		Bytes hk = sha256_raw(key, key_len);
		std::memcpy(k, hk.data(), hk.size());
	} else if (key_len) {
		std::memcpy(k, key, key_len);
	}
	uint8_t ipad[64], opad[64];
	for (int i = 0; i < 64; ++i) {
		ipad[i] = (uint8_t)(k[i] ^ 0x36);
		opad[i] = (uint8_t)(k[i] ^ 0x5c);
	}
	Sha256 in;
	in.update(ipad, 64);
	if (len)
		in.update(data, len);
	Bytes ih = in.finish();
	Sha256 out;
	out.update(opad, 64);
	out.update(ih.data(), ih.size());
	return out.finish();
}

// -------------------------------------------------------------------------------------- AES-128
struct Aes128 {
	uint8_t sbox[256];
	uint8_t rk[176];

	// S-box gerada em tempo de execucao (inverso em GF(2^8) + transformacao afim): sem tabela literal.
	static void build_sbox(uint8_t t[256])
	{
		uint8_t p = 1, q = 1;
		auto rotl = [](uint8_t x, int s) { return (uint8_t)((x << s) | (x >> (8 - s))); };
		do {
			p = (uint8_t)(p ^ (uint8_t)(p << 1) ^ ((p & 0x80) ? 0x1B : 0));
			q ^= (uint8_t)(q << 1);
			q ^= (uint8_t)(q << 2);
			q ^= (uint8_t)(q << 4);
			if (q & 0x80)
				q ^= 0x09;
			t[p] = (uint8_t)(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4) ^ 0x63);
		} while (p != 1);
		t[0] = 0x63;
	}

	explicit Aes128(const uint8_t *key)
	{
		build_sbox(sbox);
		std::memcpy(rk, key, 16);
		uint8_t rcon = 1;
		for (int i = 16; i < 176; i += 4) {
			uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
			if (i % 16 == 0) {
				uint8_t tmp = t[0];
				t[0] = (uint8_t)(sbox[t[1]] ^ rcon);
				t[1] = sbox[t[2]];
				t[2] = sbox[t[3]];
				t[3] = sbox[tmp];
				rcon = (uint8_t)((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
			}
			for (int j = 0; j < 4; ++j)
				rk[i + j] = (uint8_t)(rk[i - 16 + j] ^ t[j]);
		}
	}
	static uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }
	void encrypt(const uint8_t in[16], uint8_t out[16]) const
	{
		uint8_t s[16];
		for (int i = 0; i < 16; ++i)
			s[i] = (uint8_t)(in[i] ^ rk[i]);
		for (int round = 1; round <= 10; ++round) {
			uint8_t t[16];
			for (int i = 0; i < 16; ++i)
				t[i] = sbox[s[i]];
			uint8_t u[16]; // ShiftRows (estado em ordem de coluna: indice = 4*coluna + linha)
			for (int c = 0; c < 4; ++c)
				for (int r = 0; r < 4; ++r)
					u[4 * c + r] = t[4 * ((c + r) % 4) + r];
			if (round < 10) { // MixColumns
				for (int c = 0; c < 4; ++c) {
					uint8_t *col = u + 4 * c;
					uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
					col[0] = (uint8_t)(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
					col[1] = (uint8_t)(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
					col[2] = (uint8_t)(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
					col[3] = (uint8_t)((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
				}
			}
			for (int i = 0; i < 16; ++i)
				s[i] = (uint8_t)(u[i] ^ rk[16 * round + i]);
		}
		std::memcpy(out, s, 16);
	}
};

// ------------------------------------------------------------------------------------ GCM
struct U128 {
	uint64_t hi = 0, lo = 0;
};

U128 load128(const uint8_t *p)
{
	U128 r;
	for (int i = 0; i < 8; ++i) {
		r.hi = (r.hi << 8) | p[i];
		r.lo = (r.lo << 8) | p[8 + i];
	}
	return r;
}

// Multiplicacao em GF(2^128) do GCM (algoritmo 1 do SP 800-38D, bit a bit).
U128 gmul(U128 x, U128 y)
{
	U128 z, v = y;
	for (int i = 0; i < 128; ++i) {
		bool bit = i < 64 ? ((x.hi >> (63 - i)) & 1) : ((x.lo >> (127 - i)) & 1);
		if (bit) {
			z.hi ^= v.hi;
			z.lo ^= v.lo;
		}
		bool lsb = v.lo & 1;
		v.lo = (v.lo >> 1) | (v.hi << 63);
		v.hi >>= 1;
		if (lsb)
			v.hi ^= 0xE100000000000000ULL;
	}
	return z;
}

class RefGcm : public IGcm {
public:
	explicit RefGcm(const uint8_t *key) : aes_(key)
	{
		uint8_t zero[16] = {0}, h[16];
		aes_.encrypt(zero, h);
		h_ = load128(h);
	}

	bool open(const uint8_t nonce[kGcmNonceLen], const uint8_t *aad, size_t aad_len, const uint8_t *ct, size_t ct_len,
		  const uint8_t tag[kGcmTagLen], uint8_t *out) override
	{
		uint8_t expect[16];
		compute_tag(nonce, aad, aad_len, ct, ct_len, expect);
		uint8_t diff = 0;
		for (int i = 0; i < 16; ++i)
			diff |= (uint8_t)(expect[i] ^ tag[i]);
		if (diff)
			return false;
		ctr(nonce, ct, ct_len, out);
		return true;
	}

	bool seal(const uint8_t nonce[kGcmNonceLen], const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t pt_len,
		  uint8_t *out_ct, uint8_t out_tag[kGcmTagLen]) override
	{
		ctr(nonce, pt, pt_len, out_ct);
		compute_tag(nonce, aad, aad_len, out_ct, pt_len, out_tag);
		return true;
	}

private:
	static void inc32(uint8_t cb[16])
	{
		for (int i = 15; i >= 12; --i)
			if (++cb[i] != 0)
				break;
	}
	void ctr(const uint8_t nonce[kGcmNonceLen], const uint8_t *in, size_t n, uint8_t *out) const
	{
		uint8_t cb[16];
		std::memcpy(cb, nonce, 12);
		cb[12] = cb[13] = cb[14] = 0;
		cb[15] = 1;
		for (size_t off = 0; off < n; off += 16) {
			inc32(cb);
			uint8_t ks[16];
			aes_.encrypt(cb, ks);
			size_t take = std::min<size_t>(16, n - off);
			for (size_t i = 0; i < take; ++i)
				out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
		}
	}
	void ghash_update(U128 &y, const uint8_t *data, size_t n) const
	{
		for (size_t off = 0; off < n; off += 16) {
			uint8_t blk[16] = {0};
			std::memcpy(blk, data + off, std::min<size_t>(16, n - off));
			U128 x = load128(blk);
			y.hi ^= x.hi;
			y.lo ^= x.lo;
			y = gmul(y, h_);
		}
	}
	void compute_tag(const uint8_t nonce[kGcmNonceLen], const uint8_t *aad, size_t aad_len, const uint8_t *ct,
			 size_t ct_len, uint8_t tag[16]) const
	{
		U128 y;
		ghash_update(y, aad, aad_len);
		ghash_update(y, ct, ct_len);
		y.hi ^= (uint64_t)aad_len * 8;
		y.lo ^= (uint64_t)ct_len * 8;
		y = gmul(y, h_);
		uint8_t j0[16];
		std::memcpy(j0, nonce, 12);
		j0[12] = j0[13] = j0[14] = 0;
		j0[15] = 1;
		uint8_t ej0[16];
		aes_.encrypt(j0, ej0);
		for (int i = 0; i < 8; ++i) {
			tag[i] = (uint8_t)((y.hi >> (56 - 8 * i)) ^ ej0[i]);
			tag[8 + i] = (uint8_t)((y.lo >> (56 - 8 * i)) ^ ej0[8 + i]);
		}
	}

	Aes128 aes_;
	U128 h_;
};

class RefCrypto : public ICrypto {
public:
	const char *name() const override { return "referencia-portatil"; }
	Bytes sha256(const uint8_t *data, size_t len) override { return sha256_raw(data, len); }
	Bytes hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len) override
	{
		return hmac_raw(key, key_len, data, len);
	}
	std::unique_ptr<IGcm> make_aes128_gcm(const uint8_t *key, size_t key_len) override
	{
		if (key_len != kAesKeyLen)
			return nullptr;
		return std::make_unique<RefGcm>(key);
	}
	bool random_bytes(uint8_t *out, size_t len) override
	{
		std::random_device rd;
		for (size_t i = 0; i < len; ++i)
			out[i] = (uint8_t)rd();
		return true;
	}
};

} // namespace

std::unique_ptr<ICrypto> make_reference_crypto() { return std::make_unique<RefCrypto>(); }

} // namespace bdsm::bsp
