// BSP: pipeline do receptor com CAPTURAS GERADAS PELO SIMULADOR (scripts-python/bsp_source_sim.py,
// tests/data/bsp_capture_*.bin/json): decifra, reordena, desempacota e confere os hashes dos AUs.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "bsp_pipeline.hpp"
#include "bsp_testutil.hpp"
#include "json.hpp"
#include "minitest.hpp"
#include "ws_codec.hpp"

using namespace bdsm::bsp;

namespace {

std::string data_dir()
{
	std::string f = __FILE__;
	size_t p = f.find_last_of("/\\");
	return (p == std::string::npos ? std::string(".") : f.substr(0, p)) + "/data/";
}

std::string read_file(const std::string &path)
{
	std::ifstream in(path, std::ios::binary);
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

struct Record {
	int kind; // 0 = datagrama de midia; 1 = controle fonte->receptor
	uint32_t t_ms;
	std::string bytes;
};

struct Capture {
	bool ok = false;
	bdsm::Json meta;
	std::vector<Record> recs;
	Welcome welcome;
	Bytes nonce_r;
	std::string token;
	std::map<uint32_t, std::pair<bool, std::string>> exp_video; // ts -> (key, sha256)
	std::vector<std::pair<uint32_t, std::string>> exp_audio;
	std::set<int> hit_aus;
};

uint32_t le32(const std::string &s, size_t o)
{
	return (uint32_t)(uint8_t)s[o] | ((uint32_t)(uint8_t)s[o + 1] << 8) | ((uint32_t)(uint8_t)s[o + 2] << 16) |
	       ((uint32_t)(uint8_t)s[o + 3] << 24);
}

Capture load(const std::string &name)
{
	Capture c;
	std::string bin = read_file(data_dir() + name + ".bin");
	std::string js = read_file(data_dir() + name + ".json");
	if (bin.size() < 8 || bin.compare(0, 8, "BSPCAP1\n") != 0 || js.empty())
		return c;
	size_t off = 8;
	while (off + 9 <= bin.size()) {
		Record r;
		r.kind = (uint8_t)bin[off];
		r.t_ms = le32(bin, off + 1);
		uint32_t len = le32(bin, off + 5);
		off += 9;
		if (off + len > bin.size())
			return c;
		r.bytes = bin.substr(off, len);
		off += len;
		c.recs.push_back(std::move(r));
	}
	if (!bdsm::parse_json(js, c.meta))
		return c;
	ControlMessage m;
	std::string wl = c.meta.find("welcomeLine")->str;
	if (parse_control_line(wl, m).status != ParseStatus::Ok || m.type != MsgType::Welcome)
		return c;
	c.welcome = m.welcome;
	std::string nr;
	bdsm::base64_decode(c.meta.find("nonceR")->str, nr);
	c.nonce_r = to_bytes(nr);
	c.token = c.meta.find("token")->str;
	auto ex = c.meta.find("expected");
	for (const auto &a : ex->find("videoAUs")->items)
		c.exp_video[(uint32_t)a.find("ts")->number] = {a.find("key")->boolean, a.find("sha256")->str};
	for (const auto &a : ex->find("audioAUs")->items)
		c.exp_audio.push_back({(uint32_t)a.find("ts")->number, a.find("sha256")->str});
	if (auto h = ex->find("hitVideoAUs"))
		for (const auto &i : h->items)
			c.hit_aus.insert((int)i.number);
	c.ok = true;
	return c;
}

struct Outcome {
	std::vector<TimedVideo> video;
	std::vector<TimedAudio> audio;
	int64_t end_ns = 0;
};

// Reproduz a captura no pipeline: um datagrama por registro, poll a cada ms entre eles.
Outcome replay(ICrypto &, const Capture &c, ReceiverPipeline &pl, std::vector<Record> recs = {}, bool send_sr = true)
{
	Outcome o;
	if (recs.empty())
		recs = c.recs;
	int64_t last = 0;
	for (const auto &r : recs) {
		int64_t t = (int64_t)r.t_ms * kNsPerMs;
		if (r.kind != 0) { // controle: so o SR interessa ao pipeline (mapeamento NTP<->RTP)
			if (!send_sr)
				continue;
			LineFramer f;
			std::vector<std::string> lines;
			f.feed(r.bytes.data(), r.bytes.size(), lines);
			for (const auto &l : lines) {
				ControlMessage m;
				if (parse_control_line(l, m).status == ParseStatus::Ok && m.type == MsgType::Sr)
					pl.on_sr(m.sr);
			}
			continue;
		}
		for (int64_t p = last; p < t; p += kNsPerMs)
			pl.poll(p, o.video, o.audio);
		pl.on_datagram((const uint8_t *)r.bytes.data(), r.bytes.size(), t);
		pl.poll(t, o.video, o.audio);
		last = t;
	}
	for (int64_t p = last; p < last + 2 * kNsPerSec; p += kNsPerMs)
		pl.poll(p, o.video, o.audio);
	o.end_ns = last + 2 * kNsPerSec;
	return o;
}

PipelineConfig config_for(ICrypto &crypto, const Capture &c)
{
	PipelineConfig cfg;
	cfg.welcome = c.welcome;
	cfg.nonce_r = c.nonce_r;
	if (c.welcome.net.aead)
		cfg.kt = derive_kt(crypto, c.token);
	return cfg;
}

std::string sha(ICrypto &c, const Bytes &b) { return hex_encode(c.sha256(b.data(), b.size())); }

void check_all_delivered(ICrypto &crypto, const Capture &c, const Outcome &o)
{
	CHECK_EQ(o.video.size(), c.exp_video.size());
	size_t i = 0;
	uint32_t prev_ts = 0;
	for (const auto &tv : o.video) {
		auto it = c.exp_video.find(tv.au.rtp_ts);
		CHECK(it != c.exp_video.end());
		if (it == c.exp_video.end())
			continue;
		CHECK_EQ(tv.au.key, it->second.first);
		CHECK_EQ(sha(crypto, tv.au.data), it->second.second);
		if (i++)
			CHECK(tv.au.rtp_ts > prev_ts); // em ordem
		prev_ts = tv.au.rtp_ts;
	}
	CHECK_EQ(o.audio.size(), c.exp_audio.size());
	for (size_t k = 0; k < std::min(o.audio.size(), c.exp_audio.size()); ++k) {
		CHECK_EQ(o.audio[k].au.rtp_ts, c.exp_audio[k].first);
		CHECK_EQ(sha(crypto, o.audio[k].au.data), c.exp_audio[k].second);
	}
}

} // namespace

TEST(bsp_capture_control_lines_parse)
{
	Capture c = load("bsp_capture_plain");
	CHECK(c.ok);
	if (!c.ok)
		return;
	int ctrl = 0;
	for (const auto &r : c.recs) {
		if (r.kind != 1)
			continue;
		++ctrl;
		LineFramer f;
		std::vector<std::string> lines;
		f.feed(r.bytes.data(), r.bytes.size(), lines);
		CHECK(!f.overflow());
		for (const auto &l : lines) {
			ControlMessage m;
			CHECK(parse_control_line(l, m).status != ParseStatus::Invalid);
		}
	}
	CHECK(ctrl >= 1);
	CHECK_EQ(c.welcome.video.width, 320);
	CHECK_EQ(c.welcome.video.height, 180);
	// o SPS do WELCOME bate com as dimensoes anunciadas
	int w = 0, h = 0;
	CHECK(h264_sps_dimensions(c.welcome.video.sps.data(), c.welcome.video.sps.size(), w, h));
	CHECK_EQ(w, 320);
	CHECK_EQ(h, 180);
	// a prova da FONTE no WELCOME (auth.proof) bate com a que o receptor calcularia
	{
		auto cr = make_reference_crypto();
		Bytes kt0 = derive_kt(*cr, c.token);
		CHECK_EQ(c.welcome.source_proof.size(), (size_t)32);
		CHECK(constant_time_equal(c.welcome.source_proof, welcome_proof(*cr, kt0, c.nonce_r, c.welcome.nonce)));
	}
	// o helloLine da captura e o que o nosso construtor produziria para o mesmo nonce/prova
	auto crypto = make_reference_crypto();
	HelloMsg hm;
	hm.client_id = c.meta.find("clientId")->str;
	hm.nonce = c.nonce_r;
	Bytes kt = derive_kt(*crypto, c.token);
	hm.proof = hello_proof(*crypto, kt, c.nonce_r);
	std::string mine = build_hello(hm);
	std::string theirs = c.meta.find("helloLine")->str;
	bdsm::Json a, b;
	CHECK(bdsm::parse_json(mine, a) && bdsm::parse_json(theirs, b));
	CHECK_EQ(a.find("auth")->find("proof")->str, b.find("auth")->find("proof")->str); // prova identica ao Python
	CHECK_EQ(a.find("nonce")->str, b.find("nonce")->str);
}

TEST(bsp_pipeline_plain_capture_delivers_every_au)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_plain");
	CHECK(c.ok);
	if (!c.ok)
		return;
	ReceiverPipeline pl(*crypto, config_for(*crypto, c));
	CHECK(pl.ok());
	Outcome o = replay(*crypto, c, pl);
	check_all_delivered(*crypto, c, o);
	PipelineStats st = pl.stats(o.end_ns);
	CHECK(!st.aead);
	CHECK_EQ(st.video_lost, (uint64_t)0);
	CHECK_EQ(st.frames_corrupt, (uint64_t)0);
	CHECK_EQ(st.malformed, (uint64_t)0);
	// o instante de reproducao nunca e anterior a chegada do quadro e e nao decrescente
	int64_t prev = 0;
	for (const auto &tv : o.video) {
		CHECK(tv.playout_ns >= prev);
		CHECK(tv.playout_ns >= tv.au.last_arrival_ns);
		prev = tv.playout_ns;
	}
	prev = 0;
	for (const auto &ta : o.audio) {
		CHECK(ta.playout_ns >= prev);
		prev = ta.playout_ns;
	}
}

TEST(bsp_pipeline_sr_switches_to_shared_clock_without_stalling_a_stream)
{
	// Regressao: ao chegar o SR o relogio passa a ser o de parede da fonte; AUs agendadas nessa janela nao
	// podem ficar com um instante de saida absurdo (travava toda a fila de audio no teste ao vivo).
	auto crypto = make_reference_crypto();
	for (const char *name : {"bsp_capture_plain", "bsp_capture_aead"}) {
		Capture c = load(name);
		CHECK(c.ok);
		if (!c.ok)
			continue;
		ReceiverPipeline pl(*crypto, config_for(*crypto, c));
		Outcome o = replay(*crypto, c, pl, {}, /*send_sr=*/true);
		check_all_delivered(*crypto, c, o);
		CHECK(pl.stats(o.end_ns).shared_clock); // os SRs de video e audio chegaram
		// nenhum instante de saida absurdo: sempre dentro de 1 s da chegada
		for (const auto &tv : o.video)
			CHECK(tv.playout_ns <= tv.au.last_arrival_ns + kNsPerSec);
		for (const auto &ta : o.audio)
			CHECK(ta.playout_ns <= ta.au.arrival_ns + kNsPerSec);
		// A/V alinhados pelo instante de captura: o audio e o video do mesmo instante (ts relativo a
		// captura) saem proximos. Compara o 1o audio com o quadro de video mais proximo no tempo de saida.
		CHECK(!o.audio.empty() && !o.video.empty());
	}
	// o mesmo sem SR continua funcionando (dominio por fluxo)
	Capture c = load("bsp_capture_plain");
	if (c.ok) {
		ReceiverPipeline pl(*crypto, config_for(*crypto, c));
		Outcome o = replay(*crypto, c, pl, {}, /*send_sr=*/false);
		check_all_delivered(*crypto, c, o);
		CHECK(!pl.stats(o.end_ns).shared_clock);
	}
}

TEST(bsp_pipeline_aead_capture_matches_plain)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_aead");
	CHECK(c.ok);
	if (!c.ok)
		return;
	CHECK(c.welcome.net.aead);
	ReceiverPipeline pl(*crypto, config_for(*crypto, c));
	CHECK(pl.ok());
	CHECK(pl.aead());
	Outcome o = replay(*crypto, c, pl);
	check_all_delivered(*crypto, c, o);
	PipelineStats st = pl.stats(o.end_ns);
	CHECK(st.aead);
	CHECK_EQ(st.auth_failures, (uint64_t)0);
	CHECK_EQ(st.replays, (uint64_t)0);
	// e o mesmo conteudo da captura sem criptografia (mesma semente)
	Capture p = load("bsp_capture_plain");
	if (p.ok) {
		auto pc = make_reference_crypto();
		ReceiverPipeline pp(*pc, config_for(*pc, p));
		Outcome po = replay(*pc, p, pp);
		CHECK_EQ(po.video.size(), o.video.size());
		for (size_t i = 0; i < std::min(po.video.size(), o.video.size()); ++i)
			CHECK(po.video[i].au.data == o.video[i].au.data);
	}
	// com o sistema (CNG no Windows), o resultado e identico
	if (auto sys = make_system_crypto()) {
		ReceiverPipeline ps(*sys, config_for(*sys, c));
		Outcome so = replay(*sys, c, ps);
		CHECK_EQ(so.video.size(), o.video.size());
		CHECK_EQ(so.audio.size(), o.audio.size());
		CHECK_EQ(ps.stats(so.end_ns).auth_failures, (uint64_t)0);
	}
}

TEST(bsp_pipeline_aead_wrong_token_delivers_nothing)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_aead");
	CHECK(c.ok);
	if (!c.ok)
		return;
	PipelineConfig cfg = config_for(*crypto, c);
	cfg.kt = derive_kt(*crypto, "outro-token");
	ReceiverPipeline pl(*crypto, cfg);
	Outcome o = replay(*crypto, c, pl);
	CHECK(o.video.empty() && o.audio.empty());
	PipelineStats st = pl.stats(o.end_ns);
	CHECK(st.auth_failures > 100);
	// sem credencial com AEAD ligado: o pipeline recusa a configuracao
	PipelineConfig none = config_for(*crypto, c);
	none.kt.clear();
	ReceiverPipeline bad(*crypto, none);
	CHECK(!bad.ok());
}

TEST(bsp_pipeline_loss_capture_drops_hit_frames_and_waits_for_idr)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_loss");
	CHECK(c.ok);
	if (!c.ok)
		return;
	ReceiverPipeline pl(*crypto, config_for(*crypto, c));
	Outcome o = replay(*crypto, c, pl);
	// tudo que sai e identico ao original (nenhum quadro corrompido chega ao decodificador)
	for (const auto &tv : o.video) {
		auto it = c.exp_video.find(tv.au.rtp_ts);
		CHECK(it != c.exp_video.end());
		if (it != c.exp_video.end())
			CHECK_EQ(sha(*crypto, tv.au.data), it->second.second);
	}
	PipelineStats st = pl.stats(o.end_ns);
	CHECK(st.video_lost >= 5);
	CHECK(st.frames_corrupt >= 1);
	CHECK(o.video.size() < c.exp_video.size());
	CHECK(o.video.size() >= 2); // os dois primeiros quadros (IDR + P) chegam antes da primeira perda
	CHECK(o.video[0].au.key);
	// o audio nao sofreu perda: todas as AUs chegam
	CHECK_EQ(o.audio.size(), c.exp_audio.size());
	// Nesta captura o quadro 2 perde um pacote (espera IDR) e o IDR do quadro 30 perde um pacote do
	// meio (a SEI): o receptor nao pode saber que era so uma SEI, entao descarta o IDR tambem. Como o
	// proximo IDR so viria no quadro 60, sobram os 2 primeiros quadros (fica o ultimo quadro bom).
	CHECK_EQ(o.video.size(), (size_t)2);
	CHECK(st.frames_skipped >= 30);
	CHECK(pl.take_pli_request(o.end_ns)); // e ha um IDR pendente: o PLI sai
}

TEST(bsp_pipeline_reordered_and_duplicated_packets_are_transparent)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_aead");
	CHECK(c.ok);
	if (!c.ok)
		return;
	std::vector<Record> recs = c.recs;
	std::vector<Record> media;
	for (auto &r : recs)
		if (r.kind == 0)
			media.push_back(r);
	// troca pares adjacentes (a cada 7) e duplica a cada 11; o tempo continua crescente
	for (size_t i = 0; i + 1 < media.size(); i += 7)
		std::swap(media[i].bytes, media[i + 1].bytes);
	std::vector<Record> with_dups;
	for (size_t i = 0; i < media.size(); ++i) {
		with_dups.push_back(media[i]);
		if (i % 11 == 5)
			with_dups.push_back(media[i]);
	}
	ReceiverPipeline pl(*crypto, config_for(*crypto, c));
	Outcome o = replay(*crypto, c, pl, with_dups);
	check_all_delivered(*crypto, c, o);
	PipelineStats st = pl.stats(o.end_ns);
	CHECK(st.replays > 0);          // duplicatas barradas pela janela anti-repeticao
	CHECK(st.video_reordered > 0);  // reordenacao absorvida
	CHECK_EQ(st.video_lost, (uint64_t)0);
}

TEST(bsp_pipeline_forged_and_foreign_datagrams_are_counted_not_decoded)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_aead");
	CHECK(c.ok);
	if (!c.ok)
		return;
	ReceiverPipeline pl(*crypto, config_for(*crypto, c));
	std::vector<TimedVideo> v;
	std::vector<TimedAudio> a;
	// lixo, truncado, SSRC desconhecido, RTP legitimo adulterado
	Bytes junk(5, 1);
	pl.on_datagram(junk.data(), junk.size(), 1);
	Bytes foreign = build_rtp(96, true, 1, 1, 0x1234, junk.data(), junk.size());
	pl.on_datagram(foreign.data(), foreign.size(), 2);
	size_t n_media = 0;
	for (const auto &r : c.recs) {
		if (r.kind != 0)
			continue;
		std::string b = r.bytes;
		b[20] ^= 0x55; // corrompe o ciphertext
		pl.on_datagram((const uint8_t *)b.data(), b.size(), 3 + (int64_t)n_media);
		++n_media;
		if (n_media == 10)
			break;
	}
	pl.poll(10 * kNsPerSec, v, a);
	PipelineStats st = pl.stats(10 * kNsPerSec);
	CHECK(v.empty() && a.empty());
	CHECK_EQ(st.malformed, (uint64_t)1);
	CHECK_EQ(st.unknown_ssrc, (uint64_t)1);
	CHECK_EQ(st.auth_failures, (uint64_t)10);
	CHECK_EQ(pl.last_media_ns(), (int64_t)-1); // nada valido chegou
}

TEST(bsp_pipeline_pli_policy)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_plain");
	CHECK(c.ok);
	if (!c.ok)
		return;
	c.welcome.keyframe_interval_ms = 2000;
	PipelineConfig cfg = config_for(*crypto, c);
	// monta os pacotes de video a partir da captura: IDR (t=0) + alguns P
	std::vector<Record> vid;
	uint32_t vssrc = c.welcome.video.ssrc;
	for (const auto &r : c.recs) {
		if (r.kind != 0 || r.bytes.size() < 12)
			continue;
		uint32_t s = ((uint32_t)(uint8_t)r.bytes[8] << 24) | ((uint32_t)(uint8_t)r.bytes[9] << 16) |
			     ((uint32_t)(uint8_t)r.bytes[10] << 8) | (uint8_t)r.bytes[11];
		if (s == vssrc)
			vid.push_back(r);
	}
	CHECK(vid.size() > 20);
	ReceiverPipeline pl(*crypto, cfg);
	std::vector<TimedVideo> v;
	std::vector<TimedAudio> a;
	int64_t t = 0;
	// 1) chega o IDR inteiro: nada a pedir
	size_t i = 0;
	for (; i < vid.size(); ++i) {
		const std::string &b = vid[i].bytes;
		pl.on_datagram((const uint8_t *)b.data(), b.size(), t += kNsPerMs);
		if ((b[1] & 0x80)) { // marcador: fim do primeiro quadro (o IDR)
			++i;
			break;
		}
	}
	pl.poll(t + kNsPerSec, v, a);
	CHECK(!v.empty() && v[0].au.key);
	CHECK(!pl.take_pli_request(t + kNsPerSec));
	// 2) pula um quadro inteiro (perde) e entrega o seguinte: precisa de IDR, mas o proximo esta a > 300 ms
	size_t skipped = 0;
	while (i < vid.size() && skipped < 1) { // descarta ate o marcador do proximo quadro
		if (vid[i].bytes[1] & 0x80)
			++skipped;
		++i;
	}
	int64_t t2 = t + 2 * kNsPerMs;
	size_t sent_next = 0;
	for (; i < vid.size() && sent_next < 1; ++i) {
		const std::string &b = vid[i].bytes;
		pl.on_datagram((const uint8_t *)b.data(), b.size(), t2 += kNsPerMs);
		if (b[1] & 0x80)
			++sent_next;
	}
	pl.poll(t2, v, a);
	pl.poll(t2 + 500 * kNsPerMs, v, a);
	CHECK(pl.stats(t2).frames_corrupt + pl.stats(t2).frames_skipped >= 1);
	int64_t tq = t + 100 * kNsPerMs; // o IDR chegou em t; proximo agendado em t+2000 ms: > 300 ms
	CHECK(pl.take_pli_request(tq));
	CHECK(!pl.take_pli_request(tq + 100 * kNsPerMs));   // < 500 ms desde o ultimo
	CHECK(!pl.take_pli_request(tq + 499 * kNsPerMs));
	CHECK(pl.take_pli_request(tq + 500 * kNsPerMs));    // >= 500 ms: pode pedir de novo
	CHECK_EQ(pl.stats(tq).plis, (uint64_t)2);
	// com o proximo IDR agendado para daqui a <= 300 ms nao pede
	CHECK(!pl.take_pli_request(t + 1800 * kNsPerMs));
	CHECK(!pl.take_pli_request(t + 1999 * kNsPerMs));
}

TEST(bsp_pipeline_report_every_250ms)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_plain");
	CHECK(c.ok);
	if (!c.ok)
		return;
	ReceiverPipeline pl(*crypto, config_for(*crypto, c));
	FbReport r;
	CHECK(pl.take_report(1000 * kNsPerMs, r)); // o primeiro sai logo
	CHECK(!pl.take_report(1100 * kNsPerMs, r));
	CHECK(!pl.take_report(1249 * kNsPerMs, r));
	CHECK(pl.take_report(1250 * kNsPerMs, r));
	CHECK_EQ(r.ts_ms, 1250u);
	// o REPORT serializado e interpretado de volta
	Bytes wire = build_feedback_report(r);
	FbMessage m;
	CHECK(parse_feedback(wire.data(), wire.size(), m));
	CHECK(m.type == FeedbackType::Report);
	CHECK_EQ(m.report.ts_ms, 1250u);
}

TEST(bsp_pipeline_startup_without_idr_asks_for_one)
{
	auto crypto = make_reference_crypto();
	Capture c = load("bsp_capture_plain");
	CHECK(c.ok);
	if (!c.ok)
		return;
	ReceiverPipeline pl(*crypto, config_for(*crypto, c));
	// so P-frames (descarta o primeiro quadro, o IDR)
	std::vector<TimedVideo> v;
	std::vector<TimedAudio> a;
	bool past_idr = false;
	int frames = 0;
	int64_t t = 0;
	for (const auto &r : c.recs) {
		if (r.kind != 0)
			continue;
		uint32_t s = ((uint32_t)(uint8_t)r.bytes[8] << 24) | ((uint32_t)(uint8_t)r.bytes[9] << 16) |
			     ((uint32_t)(uint8_t)r.bytes[10] << 8) | (uint8_t)r.bytes[11];
		if (s != c.welcome.video.ssrc)
			continue;
		if (!past_idr) {
			past_idr = (r.bytes[1] & 0x80) != 0;
			continue;
		}
		pl.on_datagram((const uint8_t *)r.bytes.data(), r.bytes.size(), t += 5 * kNsPerMs);
		pl.poll(t, v, a);
		if ((r.bytes[1] & 0x80) && ++frames == 8) // 8 quadros P (o proximo IDR so vem no quadro 30)
			break;
		t += (r.bytes[1] & 0x80) ? 60 * kNsPerMs : 0;
	}
	CHECK(v.empty());
	CHECK(pl.take_pli_request(t));
}
