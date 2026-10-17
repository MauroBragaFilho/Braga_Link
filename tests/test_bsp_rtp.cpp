// BSP: cabecalho RTP, extensao de seq, janela anti-repeticao (1024), AEAD por pacote, RTCP SR.
#include <string>
#include <vector>

#include "bsp_rtp.hpp"
#include "minitest.hpp"

using namespace bdsm::bsp;

namespace {
Bytes payload_of(size_t n, uint8_t seed)
{
	Bytes b;
	for (size_t i = 0; i < n; ++i)
		b.push_back((uint8_t)(seed + i * 3));
	return b;
}
} // namespace

TEST(bsp_rtp_parse_basic)
{
	Bytes pl = payload_of(20, 1);
	Bytes pkt = build_rtp(96, true, 65535, 0xDEADBEEF, 0x01020304, pl.data(), pl.size());
	RtpHeader h;
	CHECK(parse_rtp(pkt.data(), pkt.size(), h));
	CHECK(h.marker);
	CHECK_EQ((int)h.pt, 96);
	CHECK_EQ(h.seq, (uint16_t)65535);
	CHECK_EQ(h.ts, 0xDEADBEEFu);
	CHECK_EQ(h.ssrc, 0x01020304u);
	CHECK_EQ(h.payload_off, (size_t)12);
	CHECK_EQ(h.payload_len, (size_t)20);
	CHECK(parse_rtp(pkt.data(), pkt.size(), h, true));
	Bytes pkt2 = build_rtp(97, false, 1, 2, 3, nullptr, 0);
	CHECK(parse_rtp(pkt2.data(), pkt2.size(), h));
	CHECK(!h.marker);
	CHECK_EQ(h.payload_len, (size_t)0);
}

TEST(bsp_rtp_parse_rejects_malformed)
{
	RtpHeader h;
	Bytes shortp(11, 0x80);
	CHECK(!parse_rtp(shortp.data(), shortp.size(), h));
	Bytes v1 = build_rtp(96, false, 1, 2, 3, nullptr, 0);
	v1[0] = 0x40; // V=1
	CHECK(!parse_rtp(v1.data(), v1.size(), h));
	Bytes cc = build_rtp(96, false, 1, 2, 3, nullptr, 0);
	cc[0] = 0x83; // CC=3, mas sem os CSRCs
	CHECK(!parse_rtp(cc.data(), cc.size(), h));
	// CC e extensao validos no modo tolerante, recusados no estrito
	Bytes ok = build_rtp(96, false, 1, 2, 3, payload_of(10, 0).data(), 10);
	ok[0] = 0x92; // X=1, CC=2
	Bytes ext;
	ext.insert(ext.end(), ok.begin(), ok.begin() + 12);
	for (int i = 0; i < 8; ++i)
		ext.push_back(0xAA); // 2 CSRCs
	ext.insert(ext.end(), {0xBE, 0xDE, 0x00, 0x01, 1, 2, 3, 4}); // extensao de 1 palavra
	ext.insert(ext.end(), 10, 0x55);                             // payload
	CHECK(parse_rtp(ext.data(), ext.size(), h));
	CHECK_EQ(h.payload_off, (size_t)(12 + 8 + 8));
	CHECK_EQ(h.payload_len, (size_t)10);
	CHECK(!parse_rtp(ext.data(), ext.size(), h, true));
	// extensao truncada
	Bytes trunc(ext.begin(), ext.begin() + 24);
	CHECK(!parse_rtp(trunc.data(), trunc.size(), h));
	// padding: ultimo byte = quantidade
	Bytes pad = build_rtp(96, false, 1, 2, 3, payload_of(10, 0).data(), 10);
	pad[0] = 0xA0; // P=1
	pad.insert(pad.end(), {0, 0, 3});
	CHECK(parse_rtp(pad.data(), pad.size(), h));
	CHECK_EQ(h.payload_len, (size_t)10);
	pad.back() = 200; // padding maior que o pacote
	CHECK(!parse_rtp(pad.data(), pad.size(), h));
	pad.back() = 0;
	CHECK(!parse_rtp(pad.data(), pad.size(), h));
}

TEST(bsp_seq_extender_wraps_and_handles_reorder)
{
	SeqExtender e;
	CHECK_EQ(e.estimate(65530), (int64_t)65530);
	e.commit(65530);
	// segue crescendo e da a volta
	for (int s : {65531, 65534, 65535}) {
		int64_t i = e.estimate((uint16_t)s);
		CHECK_EQ(i, (int64_t)s);
		e.commit(i);
	}
	int64_t i0 = e.estimate(0);
	CHECK_EQ(i0, (int64_t)65536);
	e.commit(i0);
	CHECK_EQ(e.rollover(), 1u);
	// pacote atrasado do rollover anterior ainda recebe o indice do rollover antigo
	CHECK_EQ(e.estimate(65533), (int64_t)65533);
	CHECK_EQ(e.estimate(2), (int64_t)65538);
	e.commit(e.estimate(2));
	CHECK_EQ(e.estimate(1), (int64_t)65537);
	// salto grande para tras (> 32768) vira o rollover seguinte: sem perder o sincronismo
	SeqExtender f;
	f.commit(f.estimate(100));
	f.commit(f.estimate(30000));
	f.commit(f.estimate(60000)); // +30000: continua no rollover 0
	CHECK_EQ(f.rollover(), 0u);
	CHECK_EQ(f.estimate(5), (int64_t)65541); // 60000 -> 5 e uma volta
	// pacote anterior ao primeiro (rollover -1) e rejeitado
	SeqExtender g;
	g.commit(g.estimate(10));
	CHECK_EQ(g.estimate(60000), (int64_t)-1);
}

TEST(bsp_replay_window)
{
	ReplayWindow w;
	CHECK(w.acceptable(5));
	w.commit(5);
	CHECK(!w.acceptable(5));
	CHECK(w.acceptable(4));
	CHECK(w.acceptable(6));
	w.commit(10);
	w.commit(7);
	CHECK(!w.acceptable(7));
	CHECK(!w.acceptable(10));
	CHECK(w.acceptable(8));
	// janela de 1024: o que esta mais de 1024 atras e velho demais
	w.commit(5000);
	CHECK(!w.acceptable(5000 - 1024));
	CHECK(w.acceptable(5000 - 1023));
	CHECK(!w.acceptable(10));
	w.commit(5000 - 1023);
	CHECK(!w.acceptable(5000 - 1023));
	// salto enorme limpa a janela
	w.commit(100000);
	CHECK(!w.acceptable(100000));
	CHECK(w.acceptable(99999));
	CHECK(!w.acceptable(5000));
	// pacote duplicado dentro da janela depois de varios avancos
	for (uint64_t i = 100001; i < 100500; ++i) {
		CHECK(w.acceptable(i));
		w.commit(i);
	}
	CHECK(!w.acceptable(100250));
}

namespace {
struct Link {
	std::unique_ptr<ICrypto> crypto = make_reference_crypto();
	SessionKeys keys;
	std::unique_ptr<IGcm> src, rcv;
	Link()
	{
		Bytes kt = derive_kt(*crypto, "test-token-0123456789abcdef");
		Bytes nr(16, 1), ns(16, 2);
		keys = derive_session_keys(*crypto, kt, nr, ns, 0x12345678u);
		src = crypto->make_aes128_gcm(keys.key.data(), keys.key.size());
		rcv = crypto->make_aes128_gcm(keys.key.data(), keys.key.size());
	}
	Bytes seal(uint32_t ext_seq, uint32_t ssrc, const Bytes &pl, bool marker = false, uint32_t ts = 1000)
	{
		return seal_rtp(*src, keys.salt32, 96, marker, ext_seq, ts, ssrc, pl.data(), pl.size());
	}
};
} // namespace

TEST(bsp_aead_roundtrip_and_rollover)
{
	Link l;
	RtpDecryptor dec(l.rcv.get(), l.keys.salt32, 1111);
	Bytes out;
	RtpHeader h;
	// atravessa o rollover do seq: ext_seq 65530 .. 65545
	for (uint32_t s = 65530; s < 65546; ++s) {
		Bytes pl = payload_of(100 + s % 7, (uint8_t)s);
		Bytes pkt = l.seal(s, 1111, pl, s % 2 == 0, 7000 + s);
		CHECK_EQ(pkt.size(), pl.size() + 12 + 16);
		CHECK(dec.decrypt(pkt.data(), pkt.size(), out, h) == DecryptResult::Ok);
		CHECK(out == pl);
		CHECK_EQ(h.seq, (uint16_t)(s & 0xFFFF));
		CHECK_EQ(h.ts, 7000u + s);
		CHECK_EQ(h.marker, s % 2 == 0);
		CHECK_EQ(h.payload_len, pl.size());
	}
	CHECK_EQ(dec.replays(), (uint64_t)0);
	CHECK_EQ(dec.auth_failures(), (uint64_t)0);
}

TEST(bsp_aead_replay_tamper_and_ssrc)
{
	Link l;
	RtpDecryptor dec(l.rcv.get(), l.keys.salt32, 1111);
	Bytes out;
	RtpHeader h;
	Bytes pl = payload_of(300, 9);
	Bytes p1 = l.seal(1, 1111, pl), p2 = l.seal(2, 1111, pl);
	CHECK(dec.decrypt(p1.data(), p1.size(), out, h) == DecryptResult::Ok);
	CHECK(dec.decrypt(p1.data(), p1.size(), out, h) == DecryptResult::Replay); // repeticao
	CHECK_EQ(dec.replays(), (uint64_t)1);
	// pacote adulterado: nao autentica e NAO avanca a janela (o original ainda e aceito)
	Bytes bad = p2;
	bad[20] ^= 1;
	CHECK(dec.decrypt(bad.data(), bad.size(), out, h) == DecryptResult::AuthFail);
	Bytes bad_hdr = p2;
	bad_hdr[7] ^= 1; // timestamp e AAD
	CHECK(dec.decrypt(bad_hdr.data(), bad_hdr.size(), out, h) == DecryptResult::AuthFail);
	Bytes bad_tag = p2;
	bad_tag.back() ^= 1;
	CHECK(dec.decrypt(bad_tag.data(), bad_tag.size(), out, h) == DecryptResult::AuthFail);
	CHECK_EQ(dec.auth_failures(), (uint64_t)3);
	CHECK(dec.decrypt(p2.data(), p2.size(), out, h) == DecryptResult::Ok);
	// forjar um seq enorme (adulterado) nao pode empurrar a janela para a frente
	Bytes far = l.seal(30000, 1111, pl);
	far[2] ^= 0x01; // altera o seq no cabecalho: autenticacao falha
	CHECK(dec.decrypt(far.data(), far.size(), out, h) == DecryptResult::AuthFail);
	Bytes p3 = l.seal(3, 1111, pl);
	CHECK(dec.decrypt(p3.data(), p3.size(), out, h) == DecryptResult::Ok);
	// SSRC errado e pacote curto/truncado
	Bytes other = l.seal(4, 2222, pl);
	CHECK(dec.decrypt(other.data(), other.size(), out, h) == DecryptResult::Malformed);
	Bytes tiny(20, 0x80);
	CHECK(dec.decrypt(tiny.data(), tiny.size(), out, h) == DecryptResult::Malformed);
	Bytes with_cc = l.seal(5, 1111, pl);
	with_cc[0] = 0x81; // CC=1 nao e aceito com AEAD
	CHECK(dec.decrypt(with_cc.data(), with_cc.size(), out, h) == DecryptResult::Malformed);
	// reordenados dentro da janela sao aceitos
	Bytes p7 = l.seal(7, 1111, pl), p6 = l.seal(6, 1111, pl);
	CHECK(dec.decrypt(p7.data(), p7.size(), out, h) == DecryptResult::Ok);
	CHECK(dec.decrypt(p6.data(), p6.size(), out, h) == DecryptResult::Ok);
	CHECK(dec.decrypt(p6.data(), p6.size(), out, h) == DecryptResult::Replay);
}

TEST(bsp_aead_wrong_key_and_empty_payload)
{
	Link l;
	auto c2 = make_reference_crypto();
	Bytes other_key(16, 0x77);
	auto bad = c2->make_aes128_gcm(other_key.data(), other_key.size());
	RtpDecryptor dec(bad.get(), l.keys.salt32, 5);
	Bytes out;
	RtpHeader h;
	Bytes pkt = l.seal(1, 5, payload_of(50, 3));
	CHECK(dec.decrypt(pkt.data(), pkt.size(), out, h) == DecryptResult::AuthFail);
	RtpDecryptor good(l.rcv.get(), l.keys.salt32, 5);
	Bytes empty_pkt = l.seal(2, 5, Bytes());
	CHECK_EQ(empty_pkt.size(), (size_t)(12 + 16));
	CHECK(good.decrypt(empty_pkt.data(), empty_pkt.size(), out, h) == DecryptResult::Ok);
	CHECK(out.empty());
	// nonces de SSRC diferentes: mesmo seq, textos diferentes
	Bytes a = l.seal(1, 5, payload_of(32, 0)), b = l.seal(1, 6, payload_of(32, 0));
	CHECK(Bytes(a.begin() + 12, a.end()) != Bytes(b.begin() + 12, b.end()));
}

TEST(bsp_rtcp_sender_report)
{
	CHECK(!is_rtcp(nullptr, 0));
	Bytes rtp = build_rtp(96, true, 1, 2, 3, nullptr, 0); // PT=96|marker => byte1 = 0xE0 (224): nao e RTCP
	CHECK(!is_rtcp(rtp.data(), rtp.size()));
	Bytes rtp97 = build_rtp(97, false, 1, 2, 3, nullptr, 0);
	CHECK(!is_rtcp(rtp97.data(), rtp97.size()));
	int64_t t = 1790000123456LL;
	Bytes sr = build_rtcp_sr(0xAABBCCDD, t, 123456, 10, 5000);
	CHECK(is_rtcp(sr.data(), sr.size()));
	RtcpSr out;
	CHECK(parse_rtcp_sr(sr.data(), sr.size(), out));
	CHECK_EQ(out.ssrc, 0xAABBCCDDu);
	CHECK_EQ(out.rtp_ts, 123456u);
	int64_t diff = out.unix_ms() - t;
	CHECK(diff >= -1 && diff <= 1);
	// composto: SDES (202) antes do SR e ignorado; truncado falha
	Bytes sdes = {0x81, 202, 0, 1, 0, 0, 0, 1};
	Bytes comp = sdes;
	comp.insert(comp.end(), sr.begin(), sr.end());
	CHECK(parse_rtcp_sr(comp.data(), comp.size(), out));
	CHECK(!parse_rtcp_sr(sr.data(), sr.size() - 4, out));
	Bytes only_sdes = sdes;
	CHECK(!parse_rtcp_sr(only_sdes.data(), only_sdes.size(), out));
}
