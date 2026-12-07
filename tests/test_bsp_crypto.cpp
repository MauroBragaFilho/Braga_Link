// BSP: SHA-256, HMAC-SHA256 (RFC 4231), HKDF-SHA256 (RFC 5869), AES-128-GCM (vetores de McGrew/Viega
// adotados pelo NIST), prova do HELLO e chave de sessao. Os valores de derivacao e AEAD do BSP foram
// calculados de forma independente com o modulo crypto do Node.js.
#include <string>
#include <vector>

#include "bsp_crypto.hpp"
#include "minitest.hpp"

using namespace bdsm::bsp;

namespace {

Bytes H(const std::string &hex)
{
	Bytes b;
	if (!hex_decode(hex, b))
		throw std::runtime_error("hex invalido no teste");
	return b;
}

// Roda `fn` para cada implementacao disponivel (referencia sempre; CNG no Windows).
template<class F> void for_each_crypto(F fn)
{
	auto ref = make_reference_crypto();
	fn(*ref);
	if (auto sys = make_system_crypto())
		fn(*sys);
}

const char *kToken = "test-token-0123456789abcdef";

Bytes seq_bytes(int start, int n)
{
	Bytes b;
	for (int i = 0; i < n; ++i)
		b.push_back((uint8_t)(start + i));
	return b;
}

} // namespace

TEST(bsp_crypto_sha256_vectors)
{
	for_each_crypto([](ICrypto &c) {
		CHECK_EQ(hex_encode(c.sha256(nullptr, 0)), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
		Bytes abc = to_bytes("abc");
		CHECK_EQ(hex_encode(sha256(c, abc)), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
		Bytes two = to_bytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");
		CHECK_EQ(hex_encode(sha256(c, two)), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
		Bytes million(1000000, 'a');
		CHECK_EQ(hex_encode(sha256(c, million)), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
		// fronteiras do preenchimento: 55, 56, 63, 64, 65 bytes (comparado com o calculo independente do Node)
		CHECK_EQ(hex_encode(sha256(c, Bytes(55, 'a'))), "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
		CHECK_EQ(hex_encode(sha256(c, Bytes(56, 'a'))), "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
		CHECK_EQ(hex_encode(sha256(c, Bytes(64, 'a'))), "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
	});
}

TEST(bsp_crypto_hmac_rfc4231)
{
	for_each_crypto([](ICrypto &c) {
		CHECK_EQ(hex_encode(hmac_sha256(c, Bytes(20, 0x0b), to_bytes("Hi There"))),
			 "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
		CHECK_EQ(hex_encode(hmac_sha256(c, to_bytes("Jefe"), to_bytes("what do ya want for nothing?"))),
			 "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
		CHECK_EQ(hex_encode(hmac_sha256(c, Bytes(20, 0xaa), Bytes(50, 0xdd))),
			 "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
		// chave maior que o bloco (131 bytes): e hasheada antes
		CHECK_EQ(hex_encode(hmac_sha256(c, Bytes(131, 0xaa),
						to_bytes("Test Using Larger Than Block-Size Key - Hash Key First"))),
			 "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
	});
}

TEST(bsp_crypto_hkdf_rfc5869)
{
	for_each_crypto([](ICrypto &c) {
		// caso 1
		Bytes okm1 = hkdf_sha256(c, Bytes(22, 0x0b), seq_bytes(0, 13), seq_bytes(0xf0, 10), 42);
		CHECK_EQ(hex_encode(okm1), "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
		// caso 3: sem salt e sem info (salt = 32 zeros)
		Bytes okm3 = hkdf_sha256(c, Bytes(22, 0x0b), {}, {}, 42);
		CHECK_EQ(hex_encode(okm3), "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8");
		// prefixo: pedir menos bytes devolve o prefixo (K de 16 bytes == inicio do OKM de 20)
		Bytes okm16 = hkdf_sha256(c, Bytes(22, 0x0b), seq_bytes(0, 13), seq_bytes(0xf0, 10), 16);
		CHECK(okm16 == Bytes(okm1.begin(), okm1.begin() + 16));
		CHECK(hkdf_sha256(c, Bytes(22, 0x0b), {}, {}, 255 * 32 + 1).empty()); // acima do limite do RFC
	});
}

TEST(bsp_crypto_gcm_nist_vectors)
{
	for_each_crypto([](ICrypto &c) {
		struct V {
			std::string k, iv, p, a, ct, tag;
		};
		const std::string P3 =
			"d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657"
			"ba637b391aafd255";
		const std::string C3 =
			"42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac97"
			"3d58e091473f5985";
		std::vector<V> vs = {
			{"00000000000000000000000000000000", "000000000000000000000000", "", "", "",
			 "58e2fccefa7e3061367f1d57a4e7455a"},
			{"00000000000000000000000000000000", "000000000000000000000000", "00000000000000000000000000000000", "",
			 "0388dace60b6a392f328c2b971b2fe78", "ab6e47d42cec13bdf53a67b21257bddf"},
			{"feffe9928665731c6d6a8f9467308308", "cafebabefacedbaddecaf888", P3, "", C3,
			 "4d5c2af327cd64a62cf35abd2ba6fab4"},
			{"feffe9928665731c6d6a8f9467308308", "cafebabefacedbaddecaf888", P3.substr(0, 120),
			 "feedfacedeadbeeffeedfacedeadbeefabaddad2", C3.substr(0, 120),
			 "5bc94fbc3221a5db94fae95ae7121a47"},
		};
		int i = 0;
		for (const auto &v : vs) {
			++i;
			Bytes key = H(v.k), iv = H(v.iv), pt = H(v.p), aad = H(v.a), ct = H(v.ct), tag = H(v.tag);
			auto g = c.make_aes128_gcm(key.data(), key.size());
			CHECK(g != nullptr);
			if (!g)
				continue;
			Bytes out(pt.size()), t(16);
			CHECK(g->seal(iv.data(), aad.data(), aad.size(), pt.data(), pt.size(), out.data(), t.data()));
			CHECK_EQ(hex_encode(out), hex_encode(ct));
			CHECK_EQ(hex_encode(t), hex_encode(tag));
			Bytes back(ct.size());
			CHECK(g->open(iv.data(), aad.data(), aad.size(), ct.data(), ct.size(), tag.data(), back.data()));
			CHECK_EQ(hex_encode(back), hex_encode(pt));
			(void)i;
		}
	});
}

TEST(bsp_crypto_gcm_rejects_tampering)
{
	for_each_crypto([](ICrypto &c) {
		Bytes key = H("feffe9928665731c6d6a8f9467308308"), iv = H("cafebabefacedbaddecaf888");
		Bytes aad = to_bytes("cabecalho-rtp");
		Bytes pt = to_bytes("payload de teste do BSP");
		auto g = c.make_aes128_gcm(key.data(), key.size());
		CHECK(g != nullptr);
		if (!g)
			return;
		Bytes ct(pt.size()), tag(16);
		g->seal(iv.data(), aad.data(), aad.size(), pt.data(), pt.size(), ct.data(), tag.data());
		Bytes out(ct.size());
		CHECK(g->open(iv.data(), aad.data(), aad.size(), ct.data(), ct.size(), tag.data(), out.data()));
		Bytes bad_ct = ct;
		bad_ct[3] ^= 1;
		CHECK(!g->open(iv.data(), aad.data(), aad.size(), bad_ct.data(), bad_ct.size(), tag.data(), out.data()));
		Bytes bad_tag = tag;
		bad_tag[15] ^= 0x80;
		CHECK(!g->open(iv.data(), aad.data(), aad.size(), ct.data(), ct.size(), bad_tag.data(), out.data()));
		Bytes bad_aad = aad;
		bad_aad[0] ^= 1;
		CHECK(!g->open(iv.data(), bad_aad.data(), bad_aad.size(), ct.data(), ct.size(), tag.data(), out.data()));
		Bytes bad_iv = iv;
		bad_iv[11] ^= 1;
		CHECK(!g->open(bad_iv.data(), aad.data(), aad.size(), ct.data(), ct.size(), tag.data(), out.data()));
		// chave de tamanho errado
		CHECK(c.make_aes128_gcm(key.data(), 15) == nullptr);
	});
}

TEST(bsp_crypto_kt_and_proof)
{
	for_each_crypto([](ICrypto &c) {
		Bytes kt = derive_kt(c, kToken);
		CHECK_EQ(hex_encode(kt), "67e95073ea7d2f92f361b2b3a590935f82b670e8c5d7d96ac622282e2f7accc3");
		Bytes nonce_r = seq_bytes(0, 16);
		CHECK_EQ(hex_encode(hello_proof(c, kt, nonce_r)),
			 "9d07b728c779e2d5875d13788e8e1a23f42a669b89c4959dd23a2f0ae22f8f63");
		CHECK_EQ(hex_encode(hello_proof(c, kt, nonce_r, true)),
			 "000215be74e44b43695f351dd72fec8a7629574b568c306e465352e2d6f23362");
		CHECK(constant_time_equal(kt, kt));
		Bytes other = kt;
		other[31] ^= 1;
		CHECK(!constant_time_equal(kt, other));
		CHECK(!constant_time_equal(kt, Bytes(31, 0)));
	});
}

TEST(bsp_crypto_welcome_proof_of_source)
{
	// prova da FONTE no WELCOME (extensao opcional do app): HMAC(Kt, nonceR || nonceS || "BSP-WELCOME")
	for_each_crypto([](ICrypto &c) {
		Bytes kt = derive_kt(c, kToken);
		Bytes p = welcome_proof(c, kt, seq_bytes(0, 16), seq_bytes(16, 16));
		CHECK_EQ(hex_encode(p), "fd431c2abb19b84bfc47f25482271cbd0b3a2b63ebeb7110b44a662dd371fd94");
		// token errado ou nonces trocados: prova diferente
		CHECK(welcome_proof(c, derive_kt(c, "outro"), seq_bytes(0, 16), seq_bytes(16, 16)) != p);
		CHECK(welcome_proof(c, kt, seq_bytes(16, 16), seq_bytes(0, 16)) != p);
		// e e diferente da prova do HELLO
		CHECK(hello_proof(c, kt, seq_bytes(0, 16)) != p);
	});
}

TEST(bsp_crypto_cross_vector_with_the_android_app)
{
	// Vetor cruzado Python <-> Kotlin do app (BspCryptoTest.crossImplementationVector...): token
	// "token-de-teste", nonceR = 01..10, nonceS = A0..AF, sessionId = 0x12345678.
	for_each_crypto([](ICrypto &c) {
		Bytes kt = derive_kt(c, "token-de-teste");
		Bytes nr = seq_bytes(1, 16), ns = seq_bytes(0xA0, 16);
		CHECK_EQ(hex_encode(kt), "20fd0ba9f641280a22f72a1145a0892b225fb0b2fdd75a53ba4f83f4596c72ae");
		CHECK_EQ(hex_encode(hello_proof(c, kt, nr)), "d755f938554f211a0de3e5e8c33498eeac0f408caf34d21b903a514044554083");
		CHECK_EQ(hex_encode(welcome_proof(c, kt, nr, ns)),
			 "0a5809f5a82df32d07c82ec6c34ee2f7d58a8c29b7291765990292be3b7a4f91");
		SessionKeys k = derive_session_keys(c, kt, nr, ns, 0x12345678u);
		CHECK_EQ(hex_encode(Bytes(k.key.begin(), k.key.end())), "6a684270cb9909b92542a254994d4077");
		CHECK_EQ(hex_encode(Bytes(k.salt32.begin(), k.salt32.end())), "813d8333");
	});
}

TEST(bsp_crypto_session_keys_and_nonce)
{
	for_each_crypto([](ICrypto &c) {
		Bytes kt = derive_kt(c, kToken);
		SessionKeys k = derive_session_keys(c, kt, seq_bytes(0, 16), seq_bytes(16, 16), 0x12345678u);
		Bytes keyb(k.key.begin(), k.key.end()), saltb(k.salt32.begin(), k.salt32.end());
		CHECK_EQ(hex_encode(keyb), "a28d3fb86c9d019f2f44cc1e5138a33a");
		CHECK_EQ(hex_encode(saltb), "ada1f65c");
		auto n = make_gcm_nonce(k.salt32, 0xABCDu, 1u * 65536u + 5u);
		CHECK_EQ(hex_encode(Bytes(n.begin(), n.end())), "ada1f65c0000abcd00010005");
		// sessionId diferente -> chave diferente
		SessionKeys k2 = derive_session_keys(c, kt, seq_bytes(0, 16), seq_bytes(16, 16), 0x12345679u);
		CHECK(k2.key != k.key);
		// AEAD fim a fim com o cabecalho RTP como AAD (valor calculado de forma independente com o Node)
		Bytes hdr = H("80600005000000640000abcd"); // V=2, PT 96, seq 5, ts 100, ssrc 0xABCD
		Bytes pt = to_bytes("The quick brown fox jumps over the lazy dog");
		auto g = c.make_aes128_gcm(k.key.data(), k.key.size());
		CHECK(g != nullptr);
		if (!g)
			return;
		Bytes ct(pt.size()), tag(16);
		g->seal(n.data(), hdr.data(), hdr.size(), pt.data(), pt.size(), ct.data(), tag.data());
		CHECK_EQ(hex_encode(ct), "e55e7e61252af52123e900a06d412e0f4be319a6316c3adcd7c04aaa7a7e696542af307d07c7ca52d368e3");
		CHECK_EQ(hex_encode(tag), "111f1c0a00492a0c7d9dc4756470f6a9");
	});
}

TEST(bsp_crypto_reference_matches_system)
{
	auto sys = make_system_crypto();
	if (!sys)
		return; // fora do Windows nao ha implementacao do sistema para comparar
	auto ref = make_reference_crypto();
	Bytes data(1200); // >= o maior `len` do laco do AES-GCM abaixo (antes 777: lia alem do buffer e falhava/caia as vezes)
	for (size_t i = 0; i < data.size(); ++i)
		data[i] = (uint8_t)(i * 31 + 7);
	CHECK(ref->sha256(data.data(), data.size()) == sys->sha256(data.data(), data.size()));
	Bytes key(40, 0x5a);
	CHECK(ref->hmac_sha256(key.data(), key.size(), data.data(), data.size()) ==
	      sys->hmac_sha256(key.data(), key.size(), data.data(), data.size()));
	Bytes k16 = seq_bytes(1, 16);
	auto a = ref->make_aes128_gcm(k16.data(), 16), b = sys->make_aes128_gcm(k16.data(), 16);
	CHECK(a && b);
	if (!a || !b)
		return;
	Bytes iv = seq_bytes(9, 12), aad = seq_bytes(2, 12);
	for (size_t len : {0u, 1u, 15u, 16u, 17u, 1200u}) {
		Bytes c1(len), c2(len), t1(16), t2(16);
		a->seal(iv.data(), aad.data(), aad.size(), data.data(), len, c1.data(), t1.data());
		b->seal(iv.data(), aad.data(), aad.size(), data.data(), len, c2.data(), t2.data());
		CHECK(c1 == c2);
		CHECK(t1 == t2);
	}
	Bytes r(8);
	CHECK(sys->random_bytes(r.data(), r.size()));
}
