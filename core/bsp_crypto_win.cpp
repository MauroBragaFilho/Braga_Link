// CNG (Cryptography API: Next Generation, bcrypt.dll) para SHA-256, HMAC-SHA256, AES-128-GCM e
// numeros aleatorios. So existe no Windows; nos outros sistemas make_system_crypto() devolve nullptr.
#include <algorithm>

#include "bsp_crypto.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#ifndef NT_SUCCESS
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#endif

namespace bdsm::bsp {

namespace {

class CngGcm : public IGcm {
public:
	CngGcm(BCRYPT_ALG_HANDLE alg, BCRYPT_KEY_HANDLE key) : alg_(alg), key_(key) {}
	~CngGcm() override
	{
		if (key_)
			BCryptDestroyKey(key_);
		if (alg_)
			BCryptCloseAlgorithmProvider(alg_, 0);
	}

	bool open(const uint8_t nonce[kGcmNonceLen], const uint8_t *aad, size_t aad_len, const uint8_t *ct, size_t ct_len,
		  const uint8_t tag[kGcmTagLen], uint8_t *out) override
	{
		BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
		BCRYPT_INIT_AUTH_MODE_INFO(info);
		uint8_t n[kGcmNonceLen], t[kGcmTagLen];
		std::copy(nonce, nonce + kGcmNonceLen, n);
		std::copy(tag, tag + kGcmTagLen, t);
		info.pbNonce = n;
		info.cbNonce = kGcmNonceLen;
		info.pbAuthData = (PUCHAR)aad;
		info.cbAuthData = (ULONG)aad_len;
		info.pbTag = t;
		info.cbTag = kGcmTagLen;
		ULONG written = 0;
		uint8_t dummy = 0;
		NTSTATUS st = BCryptDecrypt(key_, ct_len ? (PUCHAR)ct : &dummy, (ULONG)ct_len, &info, nullptr, 0,
					    ct_len ? out : &dummy, (ULONG)ct_len, &written, 0);
		return NT_SUCCESS(st);
	}

	bool seal(const uint8_t nonce[kGcmNonceLen], const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t pt_len,
		  uint8_t *out_ct, uint8_t out_tag[kGcmTagLen]) override
	{
		BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
		BCRYPT_INIT_AUTH_MODE_INFO(info);
		uint8_t n[kGcmNonceLen];
		std::copy(nonce, nonce + kGcmNonceLen, n);
		info.pbNonce = n;
		info.cbNonce = kGcmNonceLen;
		info.pbAuthData = (PUCHAR)aad;
		info.cbAuthData = (ULONG)aad_len;
		info.pbTag = out_tag;
		info.cbTag = kGcmTagLen;
		ULONG written = 0;
		uint8_t dummy = 0;
		NTSTATUS st = BCryptEncrypt(key_, pt_len ? (PUCHAR)pt : &dummy, (ULONG)pt_len, &info, nullptr, 0,
					    pt_len ? out_ct : &dummy, (ULONG)pt_len, &written, 0);
		return NT_SUCCESS(st);
	}

private:
	BCRYPT_ALG_HANDLE alg_;
	BCRYPT_KEY_HANDLE key_;
};

class CngCrypto : public ICrypto {
public:
	CngCrypto()
	{
		ok_ = NT_SUCCESS(BCryptOpenAlgorithmProvider(&sha_, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
		      NT_SUCCESS(BCryptOpenAlgorithmProvider(&hmac_, BCRYPT_SHA256_ALGORITHM, nullptr,
							      BCRYPT_ALG_HANDLE_HMAC_FLAG));
	}
	~CngCrypto() override
	{
		if (sha_)
			BCryptCloseAlgorithmProvider(sha_, 0);
		if (hmac_)
			BCryptCloseAlgorithmProvider(hmac_, 0);
	}
	bool ok() const { return ok_; }
	const char *name() const override { return "windows-cng"; }

	Bytes sha256(const uint8_t *data, size_t len) override { return hash(sha_, nullptr, 0, data, len); }
	Bytes hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len) override
	{
		static const uint8_t empty = 0;
		return hash(hmac_, key_len ? key : &empty, key_len, data, len);
	}

	std::unique_ptr<IGcm> make_aes128_gcm(const uint8_t *key, size_t key_len) override
	{
		if (key_len != kAesKeyLen)
			return nullptr;
		BCRYPT_ALG_HANDLE alg = nullptr;
		if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0)))
			return nullptr;
		if (!NT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM,
						  sizeof(BCRYPT_CHAIN_MODE_GCM), 0))) {
			BCryptCloseAlgorithmProvider(alg, 0);
			return nullptr;
		}
		BCRYPT_KEY_HANDLE k = nullptr;
		if (!NT_SUCCESS(BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, (PUCHAR)key, (ULONG)key_len, 0))) {
			BCryptCloseAlgorithmProvider(alg, 0);
			return nullptr;
		}
		return std::make_unique<CngGcm>(alg, k);
	}

	bool random_bytes(uint8_t *out, size_t len) override
	{
		return NT_SUCCESS(BCryptGenRandom(nullptr, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
	}

private:
	static Bytes hash(BCRYPT_ALG_HANDLE alg, const uint8_t *key, size_t key_len, const uint8_t *data, size_t len)
	{
		BCRYPT_HASH_HANDLE h = nullptr;
		Bytes out(kSha256Len);
		bool ok = NT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0, (PUCHAR)key, (ULONG)key_len, 0));
		if (ok && len)
			ok = NT_SUCCESS(BCryptHashData(h, (PUCHAR)data, (ULONG)len, 0));
		if (ok)
			ok = NT_SUCCESS(BCryptFinishHash(h, out.data(), (ULONG)out.size(), 0));
		if (h)
			BCryptDestroyHash(h);
		if (!ok)
			out.clear();
		return out;
	}

	BCRYPT_ALG_HANDLE sha_ = nullptr, hmac_ = nullptr;
	bool ok_ = false;
};

} // namespace

std::unique_ptr<ICrypto> make_system_crypto()
{
	auto c = std::make_unique<CngCrypto>();
	if (!c->ok())
		return nullptr;
	return c;
}

} // namespace bdsm::bsp

#else // !_WIN32

namespace bdsm::bsp {
std::unique_ptr<ICrypto> make_system_crypto() { return nullptr; }
} // namespace bdsm::bsp

#endif
