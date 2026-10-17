// BSP: reordenacao (janela de 64), jitter adaptativo, relogio comum A/V (SR), fila de quadros, medidores.
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "bsp_jitter.hpp"
#include "minitest.hpp"

using namespace bdsm::bsp;

namespace {
BufferedPacket pk(uint16_t seq, int64_t arrival_ms, uint32_t ts = 0)
{
	BufferedPacket p;
	p.seq = seq;
	p.ts = ts;
	p.arrival_ns = arrival_ms * kNsPerMs;
	p.payload = {1, 2, 3};
	return p;
}
std::vector<uint16_t> seqs(const std::vector<BufferedPacket> &v)
{
	std::vector<uint16_t> r;
	for (auto &p : v)
		r.push_back(p.seq);
	return r;
}
} // namespace

TEST(bsp_reorder_in_order_passes_through)
{
	ReorderBuffer b;
	std::vector<BufferedPacket> out;
	for (uint16_t s = 100; s < 110; ++s) {
		CHECK(b.push(pk(s, s)) == ReorderBuffer::Insert::Ok);
		b.pop_ready(s * kNsPerMs, 50 * kNsPerMs, out);
	}
	CHECK_EQ(out.size(), (size_t)10);
	CHECK_EQ(b.stats().lost, (uint64_t)0);
	CHECK_EQ(b.pending(), (size_t)0);
}

TEST(bsp_reorder_fixes_swaps_and_holds_for_gap)
{
	ReorderBuffer b;
	std::vector<BufferedPacket> out;
	b.push(pk(10, 0));
	b.push(pk(12, 1)); // 11 atrasado
	b.pop_ready(2 * kNsPerMs, 30 * kNsPerMs, out);
	CHECK_EQ(seqs(out), (std::vector<uint16_t>{10})); // 12 espera por 11
	CHECK_EQ(b.next_deadline_ns(30 * kNsPerMs), (1 + 30) * kNsPerMs);
	b.push(pk(11, 3));
	b.pop_ready(3 * kNsPerMs, 30 * kNsPerMs, out);
	CHECK_EQ(seqs(out), (std::vector<uint16_t>{10, 11, 12}));
	CHECK_EQ(b.stats().reordered, (uint64_t)1);
	CHECK_EQ(b.stats().lost, (uint64_t)0);
}

TEST(bsp_reorder_gives_up_after_wait_and_drops_late_packet)
{
	ReorderBuffer b;
	std::vector<BufferedPacket> out;
	b.push(pk(1, 0));
	b.push(pk(3, 5));
	b.push(pk(4, 6));
	b.pop_ready(20 * kNsPerMs, 30 * kNsPerMs, out);
	CHECK_EQ(seqs(out), (std::vector<uint16_t>{1}));
	b.pop_ready(36 * kNsPerMs, 30 * kNsPerMs, out); // 3 chegou em 5 ms: venceu em 35 ms
	CHECK_EQ(seqs(out), (std::vector<uint16_t>{1, 3, 4}));
	CHECK_EQ(b.stats().lost, (uint64_t)1);
	// o 2 chega tarde demais: descartado
	CHECK(b.push(pk(2, 40)) == ReorderBuffer::Insert::Late);
	CHECK_EQ(b.stats().late, (uint64_t)1);
	b.pop_ready(41 * kNsPerMs, 30 * kNsPerMs, out);
	CHECK_EQ(out.size(), (size_t)3);
}

TEST(bsp_reorder_window_of_64_forces_skip)
{
	ReorderBuffer b(64);
	std::vector<BufferedPacket> out;
	b.push(pk(0, 0));
	b.pop_ready(0, kNsPerSec, out);
	// perde o 1; chegam 2..65 (64 pacotes a frente): intervalo >= 64 -> pula sem esperar o tempo
	for (uint16_t s = 2; s <= 65; ++s)
		b.push(pk(s, 1));
	b.pop_ready(2 * kNsPerMs, 10 * kNsPerSec, out);
	CHECK_EQ(out.size(), (size_t)65); // 0 + 2..65
	CHECK_EQ(b.stats().lost, (uint64_t)1);
}

TEST(bsp_reorder_duplicates_wrap_and_reset)
{
	ReorderBuffer b;
	std::vector<BufferedPacket> out;
	for (uint16_t s : {65533, 65534, 65535, 0, 1, 2}) {
		CHECK(b.push(pk(s, 0)) == ReorderBuffer::Insert::Ok);
		b.pop_ready(0, 50 * kNsPerMs, out);
	}
	CHECK_EQ(seqs(out), (std::vector<uint16_t>{65533, 65534, 65535, 0, 1, 2}));
	b.push(pk(5, 0));
	CHECK(b.push(pk(5, 0)) == ReorderBuffer::Insert::Duplicate);
	CHECK_EQ(b.stats().duplicates, (uint64_t)1);
	// salto absurdo (fonte reiniciou): recomeca em vez de esperar eternamente
	CHECK(b.push(pk(40000, 1)) == ReorderBuffer::Insert::Reset);
	CHECK_EQ(b.stats().resets, (uint64_t)1);
	out.clear();
	b.pop_ready(2 * kNsPerMs, 50 * kNsPerMs, out);
	CHECK_EQ(seqs(out), (std::vector<uint16_t>{40000}));
	CHECK_EQ(b.next_deadline_ns(1), (int64_t)-1);
}

TEST(bsp_reorder_shuffled_stream_is_fully_recovered)
{
	ReorderBuffer b;
	std::vector<BufferedPacket> out;
	std::vector<uint16_t> order;
	for (int i = 0; i < 5; ++i) // o primeiro grupo chega em ordem (um 1o pacote adiantado perderia os anteriores)
		order.push_back((uint16_t)i);
	for (int base = 5; base < 300; base += 5) { // os demais grupos de 5 chegam invertidos
		for (int k = 4; k >= 0; --k)
			order.push_back((uint16_t)(base + k));
	}
	int64_t t = 0;
	for (uint16_t s : order) {
		b.push(pk(s, t));
		b.pop_ready(t * kNsPerMs, 100 * kNsPerMs, out);
		++t;
	}
	CHECK_EQ(out.size(), (size_t)300);
	for (size_t i = 0; i < out.size(); ++i)
		CHECK_EQ(out[i].seq, (uint16_t)i);
	CHECK_EQ(b.stats().lost, (uint64_t)0);
}

TEST(bsp_presets_and_jitter_estimator)
{
	CHECK_EQ(preset_min_delay_ms(LatencyPreset::Low), 40);
	CHECK_EQ(preset_min_delay_ms(LatencyPreset::Balanced), 80);
	CHECK_EQ(preset_min_delay_ms(LatencyPreset::Stable), 150);
	CHECK(preset_from_int(0) == LatencyPreset::Low);
	CHECK(preset_from_int(1) == LatencyPreset::Balanced);
	CHECK(preset_from_int(2) == LatencyPreset::Stable);
	CHECK(preset_from_int(9) == LatencyPreset::Balanced);
	// chegada perfeitamente regular: jitter 0
	JitterEstimator j(90000);
	for (int i = 0; i < 100; ++i)
		j.on_packet((uint32_t)(i * 3000), (int64_t)i * 33333333LL);
	CHECK(j.jitter_ms() < 0.01);
	// atraso alternando +-10 ms: |D| = 20 ms -> o jitter converge a ~20 ms
	JitterEstimator k(90000);
	for (int i = 0; i < 400; ++i) {
		int64_t jit = (i % 2 ? 10 : -10) * kNsPerMs;
		k.on_packet((uint32_t)(i * 3000), (int64_t)i * 33333333LL + jit + 100 * kNsPerMs);
	}
	CHECK(k.jitter_ms() > 18.0 && k.jitter_ms() < 22.0);
	// timestamp com volta de 32 bits nao quebra
	JitterEstimator w(90000);
	w.on_packet(0xFFFFFF00u, 0);
	w.on_packet(0xFFFFFF00u + 3000u, 33333333LL);
	w.on_packet(0xFFFFFF00u + 6000u, 66666666LL);
	CHECK(w.jitter_ms() < 0.1);
}

TEST(bsp_adaptive_delay_formula_and_limits)
{
	// alvo = max(min, 2*J+5), em [40, 250]
	AdaptiveDelay d(LatencyPreset::Balanced);
	d.update(0, 0);
	CHECK(std::fabs(d.target_ms() - 80.0) < 1e-9);
	d.update(50, kNsPerSec); // 2*50+5 = 105 > 80: sobe na hora
	CHECK(std::fabs(d.target_ms() - 105.0) < 1e-9);
	d.update(500, 2 * kNsPerSec); // limitado a 250
	CHECK(std::fabs(d.target_ms() - 250.0) < 1e-9);
	// desce no maximo 10 ms/s
	d.update(0, 3 * kNsPerSec);
	CHECK(std::fabs(d.target_ms() - 240.0) < 1e-9);
	d.update(0, 4 * kNsPerSec + 500 * kNsPerMs);
	CHECK(std::fabs(d.target_ms() - 225.0) < 1e-9);
	// presets: baixa latencia chega a 40; jitter pequeno nao baixa de 40; estavel 150
	AdaptiveDelay low(LatencyPreset::Low);
	low.update(2, 0);
	CHECK(std::fabs(low.target_ms() - 40.0) < 1e-9); // 2*2+5 = 9 < 40
	AdaptiveDelay low2(LatencyPreset::Low);
	low2.update(20, 0); // 45 > 40
	CHECK(std::fabs(low2.target_ms() - 45.0) < 1e-9);
	AdaptiveDelay st(LatencyPreset::Stable);
	st.update(1, 0);
	CHECK(std::fabs(st.target_ms() - 150.0) < 1e-9);
	// o latencyMs do WELCOME e um piso do atraso efetivo (secao 8: "o maior")
	AdaptiveDelay w(LatencyPreset::Low, 80);
	w.update(0, 0);
	CHECK(std::fabs(w.target_ms() - 40.0) < 1e-9);
	CHECK(std::fabs(w.delay_ms() - 80.0) < 1e-9);
	CHECK_EQ(w.delay_ns(), 80 * kNsPerMs);
	w.set_welcome_latency(1000); // acima do maximo: limitado a 250
	CHECK(std::fabs(w.delay_ms() - 250.0) < 1e-9);
	w.set_preset(LatencyPreset::Stable);
	w.set_welcome_latency(0);
	w.update(0, 0);
	CHECK(std::fabs(w.delay_ms() - 150.0) < 1e-9);
}

TEST(bsp_stream_timeline_unwrap_and_sr)
{
	StreamTimeline t(90000);
	int64_t a = t.unwrap(0xFFFFFFF0u);
	int64_t b = t.unwrap(0x00000010u); // volta
	CHECK_EQ(b - a, (int64_t)0x20);
	int64_t c = t.unwrap(0xFFFFFFF8u); // pacote atrasado do periodo anterior
	CHECK_EQ(c, a + 8);
	int64_t d = t.unwrap(0x00000020u);
	CHECK_EQ(d - a, (int64_t)0x30);
	// relativo: 90000 ticks = 1 s
	StreamTimeline r(90000);
	int64_t e0 = r.unwrap(1000), e1 = r.unwrap(1000 + 90000);
	CHECK_EQ(r.media_ns(e1, false) - r.media_ns(e0, false), kNsPerSec);
	CHECK(!r.has_sr());
	// com SR: tempo de parede da fonte
	r.on_sr(1790000000000LL, 1000 + 45000); // 0,5 s depois do primeiro pacote
	CHECK(r.has_sr());
	CHECK_EQ(r.media_ns(e0, true), 1790000000000LL * kNsPerMs - kNsPerSec / 2);
	CHECK_EQ(r.media_ns(e1, true), 1790000000000LL * kNsPerMs + kNsPerSec / 2);
	// sem usar o SR continua relativo
	CHECK_EQ(r.media_ns(e0, false), (int64_t)0);
}

TEST(bsp_offset_tracker_takes_windowed_minimum)
{
	OffsetTracker o(3, kNsPerSec);
	CHECK(!o.ready());
	o.observe(0, 100 * kNsPerMs); // transito 100 ms, balde 0
	CHECK_EQ(o.offset_ns(), 100 * kNsPerMs);
	o.observe(kNsPerSec, kNsPerSec + 40 * kNsPerMs); // 40 ms, balde 1
	CHECK_EQ(o.offset_ns(), 40 * kNsPerMs);
	o.observe(2 * kNsPerSec, 2 * kNsPerSec + 90 * kNsPerMs); // balde 2
	CHECK_EQ(o.offset_ns(), 40 * kNsPerMs);
	// o balde com 40 ms sai da janela de 3 s: o minimo sobe
	o.observe(3 * kNsPerSec, 3 * kNsPerSec + 70 * kNsPerMs);
	o.observe(4 * kNsPerSec, 4 * kNsPerSec + 80 * kNsPerMs);
	CHECK_EQ(o.offset_ns(), 70 * kNsPerMs);
	o.reset();
	CHECK(!o.ready());
}

namespace {
// Simula N segundos de video (30 fps) e audio (AAC 48 kHz, 1024 por pacote) com atrasos de rede
// distintos; devolve o skew entre o instante de reproducao de um quadro de video e de uma amostra
// de audio capturados no mesmo instante.
}

TEST(bsp_media_sync_aligns_av_by_capture_time_when_both_have_sr)
{
	// A fonte: captura de video no tempo T e de audio no tempo T. O video demora 40 ms a mais para sair
	// (codificador), o audio 5 ms. Com SR nos dois fluxos o relogio e comum e o skew some.
	MediaSync s(90000, 48000, true);
	const int64_t wall0_ms = 1790000000000LL;
	const uint32_t v0 = 1000, a0 = 500000;
	int64_t v_play = 0, a_play = 0;
	const int64_t delay = 100 * kNsPerMs;
	for (int i = 0; i < 90; ++i) { // 3 s de quadros a 30 fps e 1 s de SR por segundo
		int64_t cap_ns = (int64_t)i * 33333333LL;
		int64_t v_arr = 5 * kNsPerSec + cap_ns + 40 * kNsPerMs; // saida do codificador +40 ms
		s.observe(StreamKind::Video, v0 + (uint32_t)(i * 3000), v_arr);
		if (i % 30 == 0)
			s.on_sr(wall0_ms + cap_ns / kNsPerMs, true, v0 + (uint32_t)(i * 3000), true,
				a0 + (uint32_t)(cap_ns * 48000 / kNsPerSec));
	}
	for (int j = 0; j < 140; ++j) { // audio: 1024 amostras = 21,333 ms
		int64_t cap_ns = (int64_t)j * 1024 * kNsPerSec / 48000;
		s.observe(StreamKind::Audio, a0 + (uint32_t)(j * 1024), 5 * kNsPerSec + cap_ns + 5 * kNsPerMs);
	}
	CHECK(s.shared_domain());
	// dominio de parede sem referencia ainda: o relogio nao inventa um instante (o pipeline usa chegada + atraso)
	MediaSync fresh(90000, 48000, true);
	fresh.on_sr(wall0_ms, true, 0, true, 0);
	CHECK(fresh.shared_domain());
	CHECK_EQ(fresh.playout_ns(StreamKind::Video, 0, 100 * kNsPerMs), (int64_t)-1);
	// instante 2,0 s da captura: quadro 60 e amostra 96000 (= 2,0 s)
	int64_t vext = s.unwrap(StreamKind::Video, v0 + 60 * 3000);
	int64_t aext = s.unwrap(StreamKind::Audio, a0 + 96000);
	v_play = s.playout_ns(StreamKind::Video, vext, delay);
	a_play = s.playout_ns(StreamKind::Audio, aext, delay);
	CHECK(std::llabs(v_play - a_play) < 2 * kNsPerMs); // alinhados
	// e o instante de saida fica depois da chegada mais lenta (atraso de reproducao respeitado)
	CHECK(v_play >= 5 * kNsPerSec + 2 * kNsPerSec + 40 * kNsPerMs);
}

TEST(bsp_media_sync_without_sr_uses_per_stream_offset)
{
	MediaSync s(90000, 48000, true);
	CHECK(!s.shared_domain());
	for (int i = 0; i < 60; ++i) {
		s.observe(StreamKind::Video, (uint32_t)(i * 3000), (int64_t)i * 33333333LL + 30 * kNsPerMs);
		s.observe(StreamKind::Audio, (uint32_t)(i * 1600), (int64_t)i * 33333333LL + 10 * kNsPerMs);
	}
	int64_t delay = 80 * kNsPerMs;
	int64_t vext = s.unwrap(StreamKind::Video, 30 * 3000);
	int64_t aext = s.unwrap(StreamKind::Audio, 30 * 1600);
	int64_t vp = s.playout_ns(StreamKind::Video, vext, delay), ap = s.playout_ns(StreamKind::Audio, aext, delay);
	// cada fluxo e normalizado pela propria chegada minima: o 30o quadro sai em chegada_1o + media + atraso
	CHECK(std::llabs(vp - (kNsPerSec + 30 * kNsPerMs + delay)) < 1000); // (arredondamento de ns)
	CHECK(std::llabs(ap - (kNsPerSec + 10 * kNsPerMs + delay)) < 1000);
	// SR so de um dos fluxos nao muda de dominio
	s.on_sr(1790000000000LL, true, 0, false, 0);
	CHECK(!s.shared_domain());
	s.on_sr(1790000000000LL, false, 0, true, 0);
	CHECK(s.shared_domain());
	s.reset();
	CHECK(!s.shared_domain());
}

TEST(bsp_frame_scheduler_orders_and_limits)
{
	FrameScheduler<int> f;
	std::vector<int> out;
	f.push(1, 100);
	f.push(2, 130);
	f.push(3, 120); // instante menor que o do anterior: nao pode ultrapassar (fica >= 130)
	f.push(4, 200);
	CHECK_EQ(f.next_due_ns(), (int64_t)100);
	CHECK_EQ(f.last_due_ns(), (int64_t)200);
	f.pop_due(99, out);
	CHECK(out.empty());
	f.pop_due(100, out);
	CHECK_EQ(out, (std::vector<int>{1}));
	f.pop_due(130, out);
	CHECK_EQ(out, (std::vector<int>{1, 2, 3}));
	f.pop_due(199, out);
	CHECK_EQ(out.size(), (size_t)3);
	f.pop_due(200, out);
	CHECK_EQ(out, (std::vector<int>{1, 2, 3, 4}));
	CHECK_EQ(f.next_due_ns(), (int64_t)-1);
	// limite: excesso sai na hora
	FrameScheduler<int> g;
	for (int i = 0; i < 10; ++i)
		g.push(int(i), 1000000 + i);
	std::vector<int> o2;
	g.pop_due(0, o2, 6);
	CHECK_EQ(o2.size(), (size_t)4); // sobram 6
	CHECK_EQ(g.size(), (size_t)6);
	g.clear();
	CHECK_EQ(g.size(), (size_t)0);
}

TEST(bsp_bitrate_meter_and_interval_loss)
{
	BitrateMeter m;
	// 125000 bytes por segundo = 1000 kbps, em fatias de 10 ms
	for (int i = 0; i < 300; ++i)
		m.add(1250, (int64_t)i * 10 * kNsPerMs);
	uint32_t k = m.kbps(299 * 10 * kNsPerMs);
	CHECK(k >= 950 && k <= 1050);
	// parou: depois de 1 s cai a zero
	CHECK_EQ(m.kbps(299 * 10 * kNsPerMs + 1500 * kNsPerMs), 0u);
	BitrateMeter e;
	CHECK_EQ(e.kbps(5), 0u);
	BitrateMeter c; // contagem de eventos por segundo
	for (int i = 0; i < 30; ++i)
		c.add(1, (int64_t)i * 33 * kNsPerMs);
	CHECK(c.sum(30 * 33 * kNsPerMs) >= 28);

	IntervalLoss l;
	l.add(90, 10); // 10% (25,6 -> 25)
	CHECK_EQ((int)l.take(), 25);
	CHECK_EQ((int)l.take(), 0); // intervalo vazio
	l.add(190, 10);
	CHECK_EQ((int)l.take(), 0); // 100 recebidos, 0 perdidos no intervalo
	l.add(190, 110); // so perdas: 100%
	CHECK_EQ((int)l.take(), 255);
}
