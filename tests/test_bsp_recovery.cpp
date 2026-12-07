// BSP Fase 2 (secao 6 e 0.2 da especificacao): FEC XOR (formato, vetor de referencia, recuperacao em todas
// as posicoes), politica de NACK por prazo, lacunas do buffer de reordenacao, tendencia de atraso
// (delayGradUs) e o pipeline do receptor recuperando perdas com NACK e com FEC.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "bsp_pipeline.hpp"
#include "bsp_recovery.hpp"
#include "bsp_testutil.hpp"
#include "minitest.hpp"

using namespace bdsm::bsp;

namespace {

FecSource src(uint16_t seq, uint32_t ts, bool m, const Bytes &p)
{
	FecSource s;
	s.seq = seq;
	s.ts = ts;
	s.marker = m;
	s.payload = p;
	return s;
}

Bytes pattern(size_t n, uint8_t seed)
{
	Bytes b(n);
	for (size_t i = 0; i < n; ++i)
		b[i] = (uint8_t)(seed * 31 + i * 7 + 1);
	return b;
}

std::string to_hex(const Bytes &b)
{
	static const char *d = "0123456789abcdef";
	std::string s;
	for (uint8_t c : b) {
		s += d[c >> 4];
		s += d[c & 15];
	}
	return s;
}

} // namespace

// ------------------------------------------------------------------------------ FEC
TEST(bsp_fec_reference_vector_matches_the_spec)
{
	// especificacao 0.2 item 3: o app (Kotlin) confere o MESMO vetor
	std::vector<FecSource> g = {src(65534, 0x11223344, true, bsptest::hex("010203")),
				    src(65535, 0x55667788, false, bsptest::hex("0a0b0c0d0e")),
				    src(0, 0x55667788, true, bsptest::hex("ff"))};
	CHECK_EQ(to_hex(build_fec_payload(g)), std::string("fffe0300071122334400f4090f0d0e"));

	FecHeader h;
	const uint8_t *par = nullptr;
	size_t plen = 0;
	Bytes p = build_fec_payload(g);
	CHECK(parse_fec_payload(p.data(), p.size(), h, par, plen));
	CHECK_EQ(h.base_seq, 65534);
	CHECK_EQ((int)h.k, 3);
	CHECK_EQ(h.length_recovery, 7);
	CHECK_EQ(h.ts_recovery, 0x11223344u);
	CHECK_EQ((int)h.m_recovery, 0);
	CHECK_EQ(plen, (size_t)5);
}

TEST(bsp_fec_parse_rejects_bad_payloads)
{
	FecHeader h;
	const uint8_t *par = nullptr;
	size_t plen = 0;
	Bytes shortp = bsptest::hex("00010300070000000000"); // so o cabecalho, sem paridade
	CHECK(!parse_fec_payload(shortp.data(), shortp.size(), h, par, plen));
	Bytes k0 = bsptest::hex("0001000007000000000011");
	CHECK(!parse_fec_payload(k0.data(), k0.size(), h, par, plen));
	Bytes k17 = bsptest::hex("0001110007000000000011");
	CHECK(!parse_fec_payload(k17.data(), k17.size(), h, par, plen));
	FecDecoder dec;
	std::vector<FecSource> rec;
	CHECK(!dec.on_fec(k17.data(), k17.size(), rec));
	CHECK_EQ(dec.stats().malformed, (uint64_t)1);
}

TEST(bsp_fec_recovers_one_loss_in_every_position_for_k_1_to_16_with_seq_wrap)
{
	int checked = 0;
	for (int k = 1; k <= kFecMaxK; ++k) {
		for (int lost = 0; lost < k; ++lost) {
			for (int fec_first = 0; fec_first < 2; ++fec_first) {
				const uint16_t base = (uint16_t)(65536 - k / 2 - 1); // o grupo atravessa a volta do seq
				std::vector<FecSource> g;
				for (int i = 0; i < k; ++i)
					g.push_back(src((uint16_t)(base + i), 9000u * (uint32_t)(i / 3) + 77u, i == k - 1,
							pattern(40 + (size_t)((i * 37 + k) % 900), (uint8_t)(i + k))));
				Bytes fec = build_fec_payload(g);
				FecDecoder dec;
				std::vector<FecSource> rec;
				if (fec_first)
					CHECK(dec.on_fec(fec.data(), fec.size(), rec));
				for (int i = 0; i < k; ++i)
					if (i != lost)
						dec.on_media(g[i].seq, g[i].ts, g[i].marker, g[i].payload.data(), g[i].payload.size(),
							     rec);
				if (!fec_first)
					CHECK(dec.on_fec(fec.data(), fec.size(), rec));
				CHECK_EQ(rec.size(), (size_t)1);
				if (rec.size() != 1)
					continue;
				CHECK_EQ(rec[0].seq, g[lost].seq);
				CHECK_EQ(rec[0].ts, g[lost].ts);
				CHECK_EQ(rec[0].marker, g[lost].marker);
				CHECK(rec[0].payload == g[lost].payload);
				++checked;
			}
		}
	}
	CHECK_EQ(checked, 16 * 17); // soma de 1..16 posicoes, nas duas ordens
}

TEST(bsp_fec_group_with_two_losses_waits_for_a_retransmission)
{
	std::vector<FecSource> g;
	for (int i = 0; i < 10; ++i)
		g.push_back(src((uint16_t)(100 + i), 3000, i == 9, pattern(300 + (size_t)i * 10, (uint8_t)i)));
	Bytes fec = build_fec_payload(g);
	FecDecoder dec;
	std::vector<FecSource> rec;
	for (int i = 0; i < 10; ++i)
		if (i != 2 && i != 6)
			dec.on_media(g[i].seq, g[i].ts, g[i].marker, g[i].payload.data(), g[i].payload.size(), rec);
	CHECK(dec.on_fec(fec.data(), fec.size(), rec));
	CHECK(rec.empty()); // duas perdas: XOR nao resolve
	// a retransmissao (NACK) de um deles chega: o FEC reconstroi o outro
	dec.on_media(g[6].seq, g[6].ts, g[6].marker, g[6].payload.data(), g[6].payload.size(), rec);
	CHECK_EQ(rec.size(), (size_t)1);
	if (!rec.empty())
		CHECK(rec[0].payload == g[2].payload);
	CHECK_EQ(dec.stats().recovered, (uint64_t)1);
}

// ------------------------------------------------------------------------------ NACK
TEST(bsp_nack_pack_uses_pid_and_blp)
{
	std::vector<FbNack> out;
	pack_nacks(7, {100, 101, 103, 116, 117, 118}, out);
	CHECK_EQ(out.size(), (size_t)2);
	CHECK_EQ(out[0].base_seq, 100);
	CHECK_EQ(out[0].bitmask, (uint16_t)((1 << 0) | (1 << 2) | (1 << 15))); // 101, 103, 116
	CHECK_EQ(out[1].base_seq, 117);
	CHECK_EQ(out[1].bitmask, (uint16_t)1); // 118
	out.clear();
	pack_nacks(7, {65535, 65536, 65538}, out); // volta do seq
	CHECK_EQ(out.size(), (size_t)1);
	CHECK_EQ(out[0].base_seq, 65535);
	CHECK_EQ(out[0].bitmask, (uint16_t)((1 << 0) | (1 << 2)));
	CHECK_EQ(out[0].ssrc, 7u);
}

TEST(bsp_nack_only_when_packet_can_still_be_used)
{
	NackGenerator g(5);
	NackBudget b;
	std::vector<FbNack> out;
	const int64_t now = 1000 * kNsPerMs;
	// RTT 10 ms: precisa de mais de 5 + 5 = 10 ms ate o prazo
	g.take({{1, now + 10 * kNsPerMs}}, 10.0, now, b, out);
	CHECK(out.empty());
	CHECK_EQ(g.stats().skipped_deadline, (uint64_t)1);
	g.take({{2, now + 11 * kNsPerMs}}, 10.0, now, b, out);
	CHECK_EQ(out.size(), (size_t)1);
	CHECK_EQ(out[0].base_seq, 2);
	// RTT 30 ms: o mesmo prazo de 11 ms ja nao serve
	NackGenerator g2(5);
	out.clear();
	g2.take({{2, now + 11 * kNsPerMs}}, 30.0, now, b, out);
	CHECK(out.empty());
}

TEST(bsp_nack_at_most_twice_per_packet_spaced_by_rtt_plus_10ms)
{
	NackGenerator g(5);
	NackBudget b;
	std::vector<FbNack> out;
	const int64_t t0 = 5 * kNsPerSec;
	const std::vector<MissingPacket> miss = {{40, t0 + 200 * kNsPerMs}};
	g.take(miss, 4.0, t0, b, out);
	CHECK_EQ(out.size(), (size_t)1);
	g.take(miss, 4.0, t0 + 13 * kNsPerMs, b, out); // < RTT + 10 = 14 ms
	CHECK_EQ(out.size(), (size_t)1);
	g.take(miss, 4.0, t0 + 14 * kNsPerMs, b, out);
	CHECK_EQ(out.size(), (size_t)2);
	g.take(miss, 4.0, t0 + 60 * kNsPerMs, b, out); // ja pediu 2 vezes
	CHECK_EQ(out.size(), (size_t)2);
	CHECK_EQ(g.stats().packets, (uint64_t)2);
	CHECK(g.on_arrival(40));
	CHECK_EQ(g.stats().recovered, (uint64_t)1);
	CHECK(!g.on_arrival(40));
}

TEST(bsp_nack_budget_of_200_packets_per_second_is_shared)
{
	NackGenerator v(1), a(2);
	NackBudget b;
	std::vector<FbNack> out;
	const int64_t t0 = 10 * kNsPerSec;
	std::vector<MissingPacket> miss;
	for (int i = 0; i < 150; ++i)
		miss.push_back({i * 2, t0 + 100 * kNsPerMs}); // espacados: 1 pacote por mensagem
	v.take(miss, 2.0, t0, b, out);
	CHECK_EQ(v.stats().packets, (uint64_t)150);
	a.take(miss, 2.0, t0 + kNsPerMs, b, out);
	CHECK_EQ(a.stats().packets, (uint64_t)50); // so sobravam 50 no segundo
	CHECK(a.stats().skipped_budget > 0);
	std::vector<MissingPacket> more = {{1000, t0 + 1100 * kNsPerMs}};
	a.take(more, 2.0, t0 + 500 * kNsPerMs, b, out);
	CHECK_EQ(a.stats().packets, (uint64_t)50); // ainda dentro do mesmo segundo
	a.take(more, 2.0, t0 + 1000 * kNsPerMs + 1, b, out);
	CHECK_EQ(a.stats().packets, (uint64_t)201 - 150);
}

TEST(bsp_reorder_lists_missing_packets_with_give_up_instant)
{
	ReorderBuffer r(512);
	auto push = [&](uint16_t seq, int64_t arr_ms) {
		BufferedPacket p;
		p.seq = seq;
		p.arrival_ns = arr_ms * kNsPerMs;
		p.payload = {1};
		r.push(std::move(p));
	};
	push(10, 0);
	push(11, 1);
	push(14, 2);
	push(15, 3);
	push(19, 1);  // chegou antes (fora de ordem): o prazo da 2a lacuna nao fica antes do da 1a
	std::vector<BufferedPacket> out;
	r.pop_ready(4 * kNsPerMs, 20 * kNsPerMs, out);
	CHECK_EQ(out.size(), (size_t)2); // 10, 11; 12-13 faltando
	std::vector<MissingPacket> miss;
	r.missing(20 * kNsPerMs, miss);
	CHECK_EQ(miss.size(), (size_t)5); // 12 13 16 17 18
	if (miss.size() == 5) {
		CHECK_EQ(miss[0].index, (int64_t)12);
		CHECK_EQ(miss[0].deadline_ns, 22 * kNsPerMs); // chegada do 14 + 20 ms
		CHECK_EQ(miss[2].index, (int64_t)16);
		CHECK_EQ(miss[2].deadline_ns, 22 * kNsPerMs); // max(22, 1 + 20)
		CHECK_EQ(miss[4].index, (int64_t)18);
	}
	CHECK_EQ(r.next_index(), (int64_t)12);
}

// ------------------------------------------------------------------------------ delayGradUs
TEST(bsp_delay_gradient_flat_noisy_and_growing_queue)
{
	DelayGradient g;
	const int64_t frame_ns = 33333333;
	int64_t t = 0;
	uint32_t ts = 1000;
	// atraso constante com ruido de +-0,4 ms: dentro da zona morta
	for (int w = 0; w < 8; ++w) {
		for (int f = 0; f < 8; ++f) {
			int64_t noise = ((f * 7 + w * 3) % 9 - 4) * 100000; // -0,4..+0,4 ms
			g.on_packet(ts, t + noise);
			g.on_packet(ts, t + noise + 2 * kNsPerMs); // outro pacote do mesmo quadro: ignorado
			ts += 3000;
			t += frame_ns;
		}
		CHECK_EQ((int)g.take(), 0);
	}
	// fila crescendo 2 ms por quadro (~16 ms por janela): positivo e alto
	int64_t extra = 0;
	int16_t last = 0;
	for (int w = 0; w < 4; ++w) {
		for (int f = 0; f < 8; ++f) {
			extra += 2 * kNsPerMs;
			g.on_packet(ts, t + extra);
			g.on_packet(ts - 6000, t + extra + 50 * kNsPerMs); // retransmissao de quadro antigo: ignorada
			ts += 3000;
			t += frame_ns;
		}
		last = g.take();
	}
	CHECK(last > 10000);
	// fila esvaziando: negativo
	for (int w = 0; w < 3; ++w) {
		for (int f = 0; f < 8; ++f) {
			extra -= 2 * kNsPerMs;
			g.on_packet(ts, t + extra);
			ts += 3000;
			t += frame_ns;
		}
		last = g.take();
	}
	CHECK(last < -10000);
	// janela sem quadros: 0 e recomeca
	CHECK_EQ((int)g.take(), 0);
	g.on_packet(ts, t);
	CHECK_EQ((int)g.take(), 0);
}

// ------------------------------------------------------------------------------ pipeline com perdas
namespace {

struct SimSource {
	uint32_t vssrc = 1111, fssrc = 0x0FEC0FEC;
	uint16_t seq = 65500, fseq = 1;
	uint32_t ts = 90000;
	int frame = 0;

	struct Dgram {
		Bytes bytes;
		bool fec = false;
		uint16_t seq = 0;
	};

	// Um quadro (IDR no 1o) empacotado; com `fec_k` > 0, inclui os pacotes FEC (grupo fecha em K ou no M=1).
	std::vector<Dgram> next_frame(int fec_k)
	{
		using bsptest::fake_nal;
		Bytes au = frame == 0 ? bsptest::annexb({fake_nal(0x67, 12), fake_nal(0x68, 4), fake_nal(0x65, 5000, 3)})
				      : bsptest::annexb({fake_nal(0x41, 3000 + (size_t)(frame % 5) * 300, (uint8_t)frame)});
		std::vector<bsptest::Pkt> pk = bsptest::packetize_h264(au);
		std::vector<Dgram> out;
		std::vector<FecSource> group;
		for (auto &p : pk) {
			Dgram d;
			d.seq = seq;
			d.bytes = build_rtp(96, p.marker, seq, ts, vssrc, p.payload.data(), p.payload.size());
			out.push_back(d);
			if (fec_k > 0) {
				FecSource s;
				s.seq = seq;
				s.ts = ts;
				s.marker = p.marker;
				s.payload = p.payload;
				group.push_back(s);
				if ((int)group.size() == fec_k || p.marker) {
					Bytes fp = build_fec_payload(group);
					Dgram f;
					f.fec = true;
					f.bytes = build_rtp(98, false, fseq++, ts, fssrc, fp.data(), fp.size());
					out.push_back(f);
					group.clear();
				}
			}
			++seq;
		}
		ts += 3000;
		++frame;
		return out;
	}
};

Welcome make_welcome(bool nack, int fec_k)
{
	Welcome w;
	w.session_id = 1;
	w.video.codec = "h264";
	w.video.width = 640;
	w.video.height = 360;
	w.video.fps = 30;
	w.video.ssrc = 1111;
	w.video.pt = 96;
	w.has_audio = false;
	w.net.aead = false;
	w.net.latency_ms = 80;
	w.net.nack = nack;
	w.net.fec_k = fec_k;
	w.net.fec_ssrc = fec_k > 0 ? 0x0FEC0FEC : 0;
	w.keyframe_interval_ms = 2000;
	return w;
}

} // namespace

TEST(bsp_pipeline_fec_rebuilds_lost_packets_and_report_shows_channel_loss)
{
	auto crypto = make_reference_crypto();
	PipelineConfig cfg;
	cfg.welcome = make_welcome(false, 10);
	ReceiverPipeline pl(*crypto, cfg);
	CHECK(pl.ok());
	SimSource s;
	std::vector<TimedVideo> v;
	std::vector<TimedAudio> a;
	int64_t t = kNsPerSec;
	int media = 0, dropped = 0;
	FbReport rep;
	pl.take_report(t, rep); // zera a janela
	for (int f = 0; f < 30; ++f) {
		auto ds = s.next_frame(10);
		for (auto &d : ds) {
			t += kNsPerMs;
			if (!d.fec && ++media % 7 == 3) { // 1 perda a cada 7 pacotes de video (no maximo 1 por grupo)
				++dropped;
				continue;
			}
			pl.on_datagram(d.bytes.data(), d.bytes.size(), t);
			pl.poll(t, v, a);
		}
		t += 20 * kNsPerMs;
		pl.poll(t, v, a);
	}
	for (int i = 0; i < 400; ++i)
		pl.poll(t + i * kNsPerMs, v, a);
	PipelineStats st = pl.stats(t + 400 * kNsPerMs);
	CHECK(st.fec);
	CHECK(dropped > 5);
	CHECK_EQ(st.fec_recovered, (uint64_t)dropped);
	CHECK_EQ(st.video_lost, (uint64_t)0);
	CHECK_EQ(st.frames_corrupt, (uint64_t)0);
	CHECK_EQ(v.size(), (size_t)30);
	CHECK(pl.take_report(t + kNsPerSec, rep));
	CHECK(rep.loss_frac_v > 0); // o REPORT mostra a perda do canal, nao a residual
}

TEST(bsp_pipeline_nack_requests_the_gap_and_the_retransmission_fills_it)
{
	auto crypto = make_reference_crypto();
	PipelineConfig cfg;
	cfg.welcome = make_welcome(true, 0);
	ReceiverPipeline pl(*crypto, cfg);
	pl.set_rtt_ms(2.0);
	SimSource s;
	std::vector<TimedVideo> v;
	std::vector<TimedAudio> a;
	int64_t t = kNsPerSec;
	std::map<uint16_t, Bytes> held; // "anel de retransmissao" da fonte
	int nacked = 0, media = 0;
	for (int f = 0; f < 20; ++f) {
		auto ds = s.next_frame(0);
		for (auto &d : ds) {
			t += kNsPerMs;
			if (++media % 9 == 4 && f < 19) { // o ultimo quadro nao perde: sem pacote depois, nao ha lacuna
				held[d.seq] = d.bytes;
				continue;
			}
			pl.on_datagram(d.bytes.data(), d.bytes.size(), t);
			std::vector<FbNack> nk;
			pl.take_nacks(t, nk);
			for (const auto &n : nk) {
				CHECK_EQ(n.ssrc, 1111u);
				std::vector<uint16_t> seqs = {n.base_seq};
				for (int b = 0; b < 16; ++b)
					if (n.bitmask & (1 << b))
						seqs.push_back((uint16_t)(n.base_seq + b + 1));
				for (uint16_t q : seqs) {
					auto it = held.find(q);
					CHECK(it != held.end());
					if (it == held.end())
						continue;
					++nacked;
					pl.on_datagram(it->second.data(), it->second.size(), t + 3 * kNsPerMs); // RTT ~3 ms
					held.erase(it);
				}
			}
			pl.poll(t, v, a);
		}
		t += 20 * kNsPerMs;
		pl.poll(t, v, a);
	}
	for (int i = 0; i < 400; ++i)
		pl.poll(t + i * kNsPerMs, v, a);
	PipelineStats st = pl.stats(t + 400 * kNsPerMs);
	CHECK(st.nack);
	CHECK(nacked > 5);
	CHECK(held.empty());
	CHECK_EQ(st.nack_recovered, (uint64_t)nacked);
	CHECK_EQ(st.video_lost, (uint64_t)0);
	CHECK_EQ(v.size(), (size_t)20);
	std::vector<FbNack> nk;
	pl.take_nacks(t + 500 * kNsPerMs, nk);
	CHECK(nk.empty());
}

TEST(bsp_pipeline_without_nack_negotiated_sends_no_nack)
{
	auto crypto = make_reference_crypto();
	PipelineConfig cfg;
	cfg.welcome = make_welcome(false, 0);
	ReceiverPipeline pl(*crypto, cfg);
	SimSource s;
	auto ds = s.next_frame(0);
	int64_t t = kNsPerSec;
	for (size_t i = 0; i < ds.size(); ++i)
		if (i != 1)
			pl.on_datagram(ds[i].bytes.data(), ds[i].bytes.size(), t += kNsPerMs);
	std::vector<FbNack> nk;
	pl.take_nacks(t, nk);
	CHECK(nk.empty());
}
