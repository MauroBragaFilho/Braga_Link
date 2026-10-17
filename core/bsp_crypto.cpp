#include "bsp_crypto.hpp"

#include <algorithm>

namespace bdsm::bsp {

Bytes to_bytes(const std::string &s) { return Bytes(s.begin(), s.end()); }
std::string to_string(const Bytes &b) { return std::string(b.begin(), b.end()); }

std::string hex_encode(const Bytes &b)
{
	static const char *d = "0123456789abcdef";
	std::string s;
	s.reserve(b.size() * 2);
	for (uint8_t v : b) {
		s += d[v >> 4];
		s += d[v & 15];
	}
	return s;
}

bool hex_decode(const std::string &hex, Bytes &out)
{
	out.clear();
	if (hex.size() % 2)
		return false;
	auto nib = [](char c) -> int {
		if (c >= '0' && c <= '9')
			return c - '0';
		if (c >= 'a' && c <= 'f')
			return c - 'a' + 10;
		if (c >= 'A' && c <= 'F')
			return c - 'A' + 10;
		return -1;
	};
	for (size_t i = 0; i < hex.size(); i += 2) {
		int a = nib(hex[i]), b = nib(hex[i + 1]);
		if (a < 0 || b < 0) {
			out.clear();
			return false;
		}
		out.push_back((uint8_t)(a * 16 + b));
	}
	return true;
}

Bytes hkdf_sha256(ICrypto &c, const Bytes &ikm, const Bytes &salt, const Bytes &info, size_t length)
{
	if (length > 255 * kSha256Len)
		return {};
	Bytes real_salt = salt.empty() ? Bytes(kSha256Len, 0) : salt;
	Bytes prk = hmac_sha256(c, real_salt, ikm); // Extract
	Bytes okm, t;
	for (uint8_t counter = 1; okm.size() < length; ++counter) { // Expand
		Bytes in = t;
		in.insert(in.end(), info.begin(), info.end());
		in.push_back(counter);
		t = hmac_sha256(c, prk, in);
		okm.insert(okm.end(), t.begin(), t.end());
	}
	okm.resize(length);
	return okm;
}

Bytes derive_kt(ICrypto &c, const std::string &token)
{
	Bytes t = to_bytes(token);
	return c.sha256(t.data(), t.size());
}

Bytes hello_proof(ICrypto &c, const Bytes &kt, const Bytes &nonce_r, bool legacy_label)
{
	Bytes msg = nonce_r;
	const std::string label = legacy_label ? "HELLO" : "BSP-HELLO";
	msg.insert(msg.end(), label.begin(), label.end());
	return hmac_sha256(c, kt, msg);
}

Bytes welcome_proof(ICrypto &c, const Bytes &kt, const Bytes &nonce_r, const Bytes &nonce_s)
{
	Bytes msg = nonce_r;
	msg.insert(msg.end(), nonce_s.begin(), nonce_s.end());
	const std::string label = "BSP-WELCOME";
	msg.insert(msg.end(), label.begin(), label.end());
	return hmac_sha256(c, kt, msg);
}

bool constant_time_equal(const Bytes &a, const Bytes &b)
{
	if (a.size() != b.size())
		return false;
	uint8_t acc = 0;
	for (size_t i = 0; i < a.size(); ++i)
		acc |= (uint8_t)(a[i] ^ b[i]);
	return acc == 0;
}

SessionKeys derive_session_keys(ICrypto &c, const Bytes &kt, const Bytes &nonce_r, const Bytes &nonce_s,
				uint32_t session_id)
{
	Bytes salt = nonce_r;
	salt.insert(salt.end(), nonce_s.begin(), nonce_s.end());
	Bytes info = to_bytes("BSP v2 key");
	info.push_back((uint8_t)(session_id >> 24));
	info.push_back((uint8_t)(session_id >> 16));
	info.push_back((uint8_t)(session_id >> 8));
	info.push_back((uint8_t)session_id);
	Bytes okm = hkdf_sha256(c, kt, salt, info, kAesKeyLen + 4);
	SessionKeys k;
	if (okm.size() == kAesKeyLen + 4) {
		std::copy(okm.begin(), okm.begin() + kAesKeyLen, k.key.begin());
		std::copy(okm.begin() + kAesKeyLen, okm.end(), k.salt32.begin());
	}
	return k;
}

std::array<uint8_t, kGcmNonceLen> make_gcm_nonce(const std::array<uint8_t, 4> &salt32, uint32_t ssrc,
						  uint32_t ext_seq)
{
	std::array<uint8_t, kGcmNonceLen> n{};
	std::copy(salt32.begin(), salt32.end(), n.begin());
	for (int i = 0; i < 4; ++i) {
		n[4 + i] = (uint8_t)(ssrc >> (24 - 8 * i));
		n[8 + i] = (uint8_t)(ext_seq >> (24 - 8 * i));
	}
	return n;
}

std::unique_ptr<ICrypto> make_default_crypto()
{
	if (auto c = make_system_crypto())
		return c;
	return make_reference_crypto();
}

} // namespace bdsm::bsp
