// BSP: desempacotadores H.264 (RFC 6184), HEVC (RFC 7798), AAC-hbr (RFC 3640), Opus (RFC 7587).
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "bsp_depack.hpp"
#include "bsp_testutil.hpp"
#include "minitest.hpp"

using namespace bdsm::bsp;
using namespace bsptest;

namespace {

const Bytes kSps = hex("6742c016da0280bfe5c044000003000400000300783c58ba80"); // 640x360 (x264)
const Bytes kPps = hex("68ce0fc8");

// IDR = SPS+PPS+IDR (tamanho `idr` bytes); P = uma NAL tipo 1.
Bytes make_idr(size_t idr, uint8_t seed = 1) { return annexb({kSps, kPps, fake_nal(0x65, idr, seed)}); }
Bytes make_p(size_t p, uint8_t seed = 2) { return annexb({fake_nal(0x41, p, seed)}); }

struct Feed {
	VideoDepacketizer d;
	std::vector<VideoAu> out;
	uint16_t seq;
	int64_t t = 0;
	explicit Feed(NalCodec c = NalCodec::H264, uint16_t start = 100) : d(c), seq(start) {}
	// Envia os pacotes de um quadro; `drop` = indices (no quadro) que nao chegam.
	void send(const std::vector<Pkt> &pk, uint32_t ts, const std::vector<size_t> &drop = {})
	{
		for (size_t i = 0; i < pk.size(); ++i, ++seq) {
			bool skip = false;
			for (size_t k : drop)
				skip = skip || k == i;
			if (skip)
				continue;
			d.push(seq, ts, pk[i].marker, pk[i].payload.data(), pk[i].payload.size(), t += 1000, out);
		}
	}
};

} // namespace

TEST(bsp_depack_h264_idr_roundtrip_stap_and_fua)
{
	Feed f;
	Bytes idr = make_idr(5000);
	auto pk = packetize_h264(idr);
	CHECK(pk.size() >= 5); // STAP-A + 4+ fragmentos FU-A
	CHECK_EQ((int)(pk[0].payload[0] & 0x1F), 24);
	CHECK_EQ((int)(pk[1].payload[0] & 0x1F), 28);
	f.send(pk, 9000);
	CHECK_EQ(f.out.size(), (size_t)1);
	CHECK(f.out[0].key);
	CHECK(f.out[0].data == idr); // bit a bit igual ao original (Annex-B com start codes de 4 bytes)
	CHECK_EQ(f.out[0].rtp_ts, 9000u);
	CHECK(!f.d.waiting_for_key());
	CHECK(!f.d.take_frame_lost());
}

TEST(bsp_depack_h264_single_nal_p_frames_and_non_stap_params)
{
	Feed f;
	Bytes idr = make_idr(300);
	f.send(packetize_h264(idr, 1200, /*use_stap=*/false), 0); // SPS, PPS e IDR como NAL unicas
	f.send(packetize_h264(make_p(200)), 3000);
	f.send(packetize_h264(make_p(1500)), 6000); // P grande: FU-A
	CHECK_EQ(f.out.size(), (size_t)3);
	CHECK(f.out[0].key && f.out[0].data == idr);
	CHECK(!f.out[1].key);
	CHECK(f.out[1].data == make_p(200));
	CHECK(f.out[2].data == make_p(1500));
	CHECK_EQ(f.d.stats().aus_ok, (uint64_t)3);
	CHECK_EQ(f.d.stats().packets_lost, (uint64_t)0);
}

TEST(bsp_depack_h264_boundaries_of_mtu)
{
	for (size_t sz : {1u, 2u, 1199u, 1200u, 1201u, 2398u, 2399u, 2400u, 2401u, 4797u}) {
		Feed f;
		Bytes idr = annexb({kSps, kPps, fake_nal(0x65, sz)});
		f.send(packetize_h264(idr), 0);
		CHECK_EQ(f.out.size(), (size_t)1);
		if (!f.out.empty())
			CHECK(f.out[0].data == idr);
	}
}

TEST(bsp_depack_h264_loss_in_fragment_drops_au_and_waits_for_idr)
{
	Feed f;
	f.send(packetize_h264(make_idr(4000)), 0);
	f.send(packetize_h264(make_p(100)), 3000);
	CHECK_EQ(f.out.size(), (size_t)2);
	f.out.clear();
	// P com 3 fragmentos: perde o do meio
	auto big = packetize_h264(make_p(3000));
	CHECK(big.size() >= 3);
	f.send(big, 6000, {1});
	CHECK(f.out.empty());
	f.send(packetize_h264(make_p(100)), 9000); // chega inteiro, mas depende do quadro perdido
	CHECK(f.out.empty());
	CHECK(f.d.take_frame_lost());
	CHECK(!f.d.take_frame_lost()); // indicador zera
	CHECK(f.d.waiting_for_key());
	CHECK_EQ(f.d.stats().aus_corrupt, (uint64_t)1);
	CHECK_EQ(f.d.stats().aus_skipped_waiting_key, (uint64_t)1);
	CHECK_EQ(f.d.stats().packets_lost, (uint64_t)1);
	// proximo IDR recupera
	Bytes idr = make_idr(900);
	f.send(packetize_h264(idr), 12000);
	CHECK_EQ(f.out.size(), (size_t)1);
	CHECK(f.out[0].key);
	CHECK(!f.d.waiting_for_key());
	f.send(packetize_h264(make_p(100)), 15000);
	CHECK_EQ(f.out.size(), (size_t)2);
}

TEST(bsp_depack_h264_loss_of_first_packet_and_of_marker_packet)
{
	Feed f;
	f.send(packetize_h264(make_idr(300)), 0);
	f.out.clear();
	// perde o PRIMEIRO pacote do quadro P (que e o unico fragmento inicial): o resto chega
	auto big = packetize_h264(make_p(3000));
	f.send(big, 3000, {0});
	CHECK(f.out.empty()); // fragmento do meio sem o inicio nunca vira quadro
	CHECK(f.d.take_frame_lost());
	// perda do pacote com marcador: o quadro seguinte (outro ts, buraco de seq) fecha o anterior como corrompido
	Feed g;
	g.send(packetize_h264(make_idr(300)), 0);
	g.out.clear();
	auto p2 = packetize_h264(make_p(3000));
	g.send(p2, 3000, {p2.size() - 1});
	g.send(packetize_h264(make_idr(300)), 6000); // proximo IDR chega inteiro
	CHECK_EQ(g.out.size(), (size_t)1); // so o IDR; o P incompleto foi descartado
	CHECK(g.out[0].key);
	CHECK(g.d.take_frame_lost());
	CHECK_EQ(g.d.stats().aus_corrupt, (uint64_t)1);
}

TEST(bsp_depack_h264_loss_of_whole_frame_between)
{
	Feed f;
	f.send(packetize_h264(make_idr(300)), 0);
	f.out.clear();
	// o quadro de ts=3000 inteiro se perde (3 pacotes): seq pula; o seguinte nao pode ser decodificado
	auto lost = packetize_h264(make_p(2500));
	f.seq = (uint16_t)(f.seq + lost.size());
	f.send(packetize_h264(make_p(100)), 6000);
	CHECK(f.out.empty());
	CHECK(f.d.take_frame_lost());
	CHECK(f.d.waiting_for_key());
}

TEST(bsp_depack_h264_boundary_without_marker_and_seq_wrap)
{
	Feed f(NalCodec::H264, 65530); // o seq vai dar a volta no meio do teste
	auto idr = packetize_h264(make_idr(8000));
	f.send(idr, 0);
	CHECK_EQ(f.out.size(), (size_t)1);
	// fonte que nao marca o ultimo pacote: o quadro fecha quando chega o ts seguinte, sem perda
	auto p = packetize_h264(make_p(500));
	p.back().marker = false;
	f.send(p, 3000);
	CHECK_EQ(f.out.size(), (size_t)1); // ainda aberto: sem marcador nem ts novo
	f.send(packetize_h264(make_p(500, 9)), 6000);
	CHECK_EQ(f.out.size(), (size_t)3); // o novo ts fechou o anterior (sem perda) e o novo completou
	CHECK(f.out[1].data == make_p(500));
	CHECK(f.out[2].data == make_p(500, 9));
	CHECK_EQ(f.d.stats().packets_lost, (uint64_t)0);
	CHECK(f.seq < 100); // deu a volta
}

TEST(bsp_depack_h264_wait_for_key_at_start_and_param_injection)
{
	Feed f;
	f.d.set_param_sets({}, kSps, kPps);
	f.send(packetize_h264(make_p(100)), 0); // P antes de qualquer IDR: ignorado
	CHECK(f.out.empty());
	CHECK(f.d.waiting_for_key());
	CHECK(!f.d.take_frame_lost()); // nao e "perda": so ainda nao ha IDR
	// IDR SEM parametros em banda: o receptor injeta SPS/PPS do WELCOME
	Bytes idr_only = annexb({fake_nal(0x65, 400)});
	f.send(packetize_h264(idr_only), 3000);
	CHECK_EQ(f.out.size(), (size_t)1);
	CHECK(f.out[0].data == annexb({kSps, kPps, fake_nal(0x65, 400)}));
	// com parametros em banda nada e injetado
	f.send(packetize_h264(make_idr(400)), 6000);
	CHECK(f.out[1].data == make_idr(400));
	// reset exige novo IDR
	f.d.reset();
	CHECK(f.d.waiting_for_key());
}

TEST(bsp_depack_h264_malformed_inputs_do_not_crash)
{
	Feed f;
	f.send(packetize_h264(make_idr(300)), 0);
	f.out.clear();
	std::vector<Bytes> bad = {
		{},                                   // vazio
		{0x18},                               // STAP-A sem dados
		{0x18, 0x00},                         // tamanho truncado
		{0x18, 0x00, 0x09, 0x41},             // tamanho maior que o restante
		{0x1C},                               // FU-A sem cabecalho FU
		{0x1C, 0x00},                         // FU-A sem dados
		{0x1C, 0x05, 0x01, 0x02},             // fragmento do meio sem inicio
		{0x19, 1, 2, 3},                      // STAP-B (nao suportado)
		{0x00, 1, 2},                         // tipo 0 (reservado)
	};
	uint32_t ts = 3000;
	for (const auto &b : bad) {
		f.d.push(f.seq++, ts, true, b.data(), b.size(), 5, f.out);
		ts += 3000;
	}
	for (const auto &o : f.out)
		CHECK(!o.data.empty());
	// ainda funciona depois de lixo, apos um IDR
	f.send(packetize_h264(make_idr(300)), ts);
	CHECK(!f.out.empty() && f.out.back().key);
}

TEST(bsp_depack_h264_flush_discards_incomplete)
{
	Feed f;
	f.send(packetize_h264(make_idr(300)), 0);
	f.out.clear();
	auto big = packetize_h264(make_p(3000));
	f.send(std::vector<Pkt>(big.begin(), big.end() - 1), 3000); // falta o ultimo
	std::vector<VideoAu> out;
	f.d.flush(out);
	CHECK(out.empty());
	CHECK(f.d.take_frame_lost());
}

TEST(bsp_depack_hevc_ap_fu_roundtrip_and_loss)
{
	Bytes vps = {0x40, 0x01, 0x0c, 0x01, 0xff, 0xff};
	Bytes sps = {0x42, 0x01, 0x01, 0x01, 0x60, 0x80};
	Bytes pps = {0x44, 0x01, 0xc1, 0x72, 0xb4};
	Bytes idr_nal = fake_nal(0x26, 3000); // IDR_W_RADL = 19 -> (0x26>>1)&0x3f
	idr_nal.insert(idr_nal.begin() + 1, 0x01);
	Bytes p_nal = fake_nal(0x02, 700); // TRAIL_R = 1
	p_nal.insert(p_nal.begin() + 1, 0x01);
	Bytes idr = annexb({vps, sps, pps, idr_nal});
	Feed f(NalCodec::Hevc);
	auto pk = packetize_hevc(idr);
	CHECK_EQ((int)((pk[0].payload[0] >> 1) & 0x3F), 48); // AP
	CHECK_EQ((int)((pk[1].payload[0] >> 1) & 0x3F), 49); // FU
	f.send(pk, 0);
	CHECK_EQ(f.out.size(), (size_t)1);
	CHECK(f.out[0].key);
	CHECK(f.out[0].data == idr);
	f.send(packetize_hevc(annexb({p_nal})), 3000);
	CHECK_EQ(f.out.size(), (size_t)2);
	CHECK(!f.out[1].key);
	CHECK(f.out[1].data == annexb({p_nal}));
	// perda de fragmento FU
	auto big = packetize_hevc(annexb({fake_nal(0x02, 3000)}));
	f.out.clear();
	f.send(big, 6000, {1});
	CHECK(f.out.empty());
	CHECK(f.d.take_frame_lost());
	CHECK(f.d.waiting_for_key());
}

// Vetores cruzados: tests/data/hevc_bdsm_vectors.txt tem os pacotes RTP que o HevcRtpPacketizer do app
// (BDSM, core-media/.../bsp/HevcCrossVectorTest.kt, mesmo arquivo nos dois repositorios) gera para 5
// quadros: AP com VPS+SPS+PPS antes do IDR, FU com S/E, NAL unica, duas fatias, AP reinjetado antes de
// um CRA sem parametros no quadro e a volta do seq 65535 -> 0. Cada quadro tem de sair byte a byte.
TEST(bsp_depack_hevc_cross_vectors_from_bdsm)
{
	struct VecPkt {
		uint16_t seq = 0;
		bool marker = false;
		Bytes payload;
	};
	struct VecFrame {
		uint32_t ts = 0;
		bool key = false;
		std::vector<Bytes> nals;
		std::vector<VecPkt> pkts;
	};
	std::string here = __FILE__;
	size_t sl = here.find_last_of("/\\");
	std::ifstream in((sl == std::string::npos ? std::string(".") : here.substr(0, sl)) + "/data/hevc_bdsm_vectors.txt");
	CHECK(in.good());
	std::vector<VecFrame> frames;
	std::string line;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.empty() || line[0] == '#')
			continue;
		std::istringstream ls(line);
		std::string kind, h;
		ls >> kind;
		if (kind == "frame") {
			unsigned long ts = 0;
			int key = 0;
			ls >> ts >> key;
			VecFrame fr;
			fr.ts = (uint32_t)ts;
			fr.key = key != 0;
			frames.push_back(fr);
		} else if (kind == "nal" && !frames.empty()) {
			ls >> h;
			frames.back().nals.push_back(hex(h));
		} else if (kind == "pkt" && !frames.empty()) {
			unsigned seq = 0;
			int marker = 0;
			ls >> seq >> marker >> h;
			VecPkt p;
			p.seq = (uint16_t)seq;
			p.marker = marker != 0;
			p.payload = hex(h);
			frames.back().pkts.push_back(p);
		}
	}
	CHECK_EQ(frames.size(), (size_t)5);
	VideoDepacketizer d(NalCodec::Hevc);
	int64_t t = 0;
	size_t packets = 0;
	for (const auto &fr : frames) {
		std::vector<VideoAu> out;
		for (const auto &p : fr.pkts) {
			d.push(p.seq, fr.ts, p.marker, p.payload.data(), p.payload.size(), t += 1000, out);
			++packets;
		}
		CHECK_EQ(out.size(), (size_t)1);
		if (out.size() != 1)
			continue;
		CHECK(out[0].data == annexb(fr.nals));
		CHECK_EQ(out[0].key, fr.key);
		CHECK_EQ(out[0].rtp_ts, fr.ts);
	}
	CHECK_EQ(packets, (size_t)11);
	CHECK(!d.take_frame_lost());
	CHECK(!d.waiting_for_key());
}

TEST(bsp_bitstream_split_and_avcc)
{
	Bytes ab = annexb({fake_nal(0x67, 5), fake_nal(0x68, 3), fake_nal(0x65, 50)});
	auto nals = split_annexb(ab.data(), ab.size());
	CHECK_EQ(nals.size(), (size_t)3);
	CHECK_EQ(nals[2].size(), (size_t)50);
	// start codes de 3 bytes e zeros finais
	Bytes mixed = {0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3, 0, 0, 1, 0x65, 9, 0, 0};
	auto n2 = split_annexb(mixed.data(), mixed.size());
	CHECK_EQ(n2.size(), (size_t)3);
	CHECK_EQ(n2[0].size(), (size_t)3);
	CHECK_EQ(n2[2].size(), (size_t)2);
	Bytes avcc = annexb_to_avcc(ab.data(), ab.size());
	CHECK_EQ(avcc.size(), (size_t)(4 + 5 + 4 + 3 + 4 + 50));
	CHECK_EQ((int)avcc[3], 5);
	Bytes back = avcc_to_annexb(avcc.data(), avcc.size());
	CHECK(back == ab);
	Bytes trunc(avcc.begin(), avcc.end() - 1);
	CHECK(avcc_to_annexb(trunc.data(), trunc.size()).empty());
	CHECK(split_annexb(nullptr, 0).empty());
	CHECK_EQ(nal_type(NalCodec::H264, 0x65), 5);
	CHECK_EQ(nal_type(NalCodec::Hevc, 0x26), 19);
	CHECK(nal_is_key(NalCodec::H264, 5) && !nal_is_key(NalCodec::H264, 1));
	CHECK(nal_is_key(NalCodec::Hevc, 19) && !nal_is_key(NalCodec::Hevc, 1));
	CHECK(nal_is_param_set(NalCodec::H264, 7) && nal_is_param_set(NalCodec::Hevc, 33));
}

TEST(bsp_h264_sps_dimensions_from_x264)
{
	struct C {
		const char *hex;
		int w, h;
	} cs[] = {
		{"6742c016da0280bfe5c044000003000400000300783c58ba80", 640, 360},
		{"6742c028da01e0089f970110000003001000000301e0f1832a", 1920, 1080},
		{"6742c00cda05067e7c0440000003004000000783c50aa8", 320, 180},
		{"6742c01fda014016ec0440000003004000000783c60ca8", 1280, 720},
	};
	for (const auto &c : cs) {
		Bytes s = hex(c.hex);
		int w = 0, h = 0;
		CHECK(h264_sps_dimensions(s.data(), s.size(), w, h));
		CHECK_EQ(w, c.w);
		CHECK_EQ(h, c.h);
	}
	int w, h;
	Bytes junk = {0x67, 0x42};
	CHECK(!h264_sps_dimensions(junk.data(), junk.size(), w, h));
	Bytes notsps = hex("68ce0fc8");
	CHECK(!h264_sps_dimensions(notsps.data(), notsps.size(), w, h));
}

TEST(bsp_aac_depack_single_and_multiple_aus)
{
	AacDepacketizer d;
	std::vector<AudioAu> out;
	Bytes a1 = fake_nal(0x21, 180, 1), a2 = fake_nal(0x22, 210, 2), a3 = fake_nal(0x23, 33, 3);
	Bytes p1 = packetize_aac({a1});
	CHECK_EQ(p1.size(), (size_t)(2 + 2 + 180));
	d.push(10, 48000, p1.data(), p1.size(), 100, out);
	CHECK_EQ(out.size(), (size_t)1);
	CHECK(out[0].data == a1);
	CHECK_EQ(out[0].rtp_ts, 48000u);
	Bytes p2 = packetize_aac({a2, a3});
	d.push(11, 49024, p2.data(), p2.size(), 200, out);
	CHECK_EQ(out.size(), (size_t)3);
	CHECK(out[1].data == a2 && out[2].data == a3);
	CHECK_EQ(out[2].rtp_ts, 49024u + 1024u);
	CHECK_EQ(d.stats().packets_lost, (uint64_t)0);
	// perda de 2 pacotes
	Bytes p3 = packetize_aac({a1});
	d.push(14, 52096, p3.data(), p3.size(), 300, out);
	CHECK_EQ(d.stats().packets_lost, (uint64_t)2);
	CHECK_EQ(d.take_lost(), 2u);
	CHECK_EQ(d.take_lost(), 0u);
	CHECK_EQ(out.size(), (size_t)4);
}

TEST(bsp_aac_depack_malformed)
{
	AacDepacketizer d;
	std::vector<AudioAu> out;
	std::vector<Bytes> bad = {
		{},
		{0, 16},
		{0, 0, 0, 0},                       // 0 AUs
		{0, 8, 0x05, 0x00, 1, 2, 3, 4, 5},  // bits nao multiplo de 16
		{0, 16, 0x05, 0x00, 1, 2},          // AU maior que o restante (fragmentado)
		{0, 16, 0x00, 0x00, 1, 2},          // AU de tamanho 0
		{0xFF, 0xF0, 1, 2, 3, 4},           // contagem de headers absurda
	};
	uint16_t s = 1;
	for (const auto &b : bad)
		d.push(s++, 0, b.data(), b.size(), 0, out);
	CHECK(out.empty());
	CHECK_EQ(d.stats().malformed, (uint64_t)bad.size());
}

TEST(bsp_aac_audio_specific_config)
{
	Bytes asc = hex("1190"); // AAC-LC, 48 kHz, estereo
	AscInfo a = parse_audio_specific_config(asc.data(), asc.size());
	CHECK(a.ok);
	CHECK_EQ(a.object_type, 2);
	CHECK_EQ(a.sample_rate, 48000);
	CHECK_EQ(a.channels, 2);
	CHECK_EQ(a.frame_length, 1024);
	Bytes asc2 = hex("1210"); // AAC-LC, 44,1 kHz, estereo
	a = parse_audio_specific_config(asc2.data(), asc2.size());
	CHECK_EQ(a.sample_rate, 44100);
	CHECK_EQ(a.channels, 2);
	Bytes asc3 = hex("1188"); // AAC-LC 48 kHz mono
	a = parse_audio_specific_config(asc3.data(), asc3.size());
	CHECK_EQ(a.channels, 1);
	Bytes asc960 = hex("1194"); // frameLengthFlag=1
	a = parse_audio_specific_config(asc960.data(), asc960.size());
	CHECK_EQ(a.frame_length, 960);
	CHECK(!parse_audio_specific_config(asc.data(), 1).ok);
	Bytes badidx = hex("17a0"); // indice de frequencia 14 (reservado)
	CHECK(!parse_audio_specific_config(badidx.data(), badidx.size()).ok);
	// construcao <-> interpretacao
	Bytes made = make_audio_specific_config(2, 48000, 2);
	CHECK_EQ(hex_encode(made), "1190");
	CHECK_EQ(hex_encode(make_audio_specific_config(2, 44100, 2)), "1210");
	CHECK(make_audio_specific_config(2, 12345, 2).empty());
}

TEST(bsp_opus_depack_and_samples)
{
	// TOC 0xFC: config 31 (CELT FB 20 ms), codigo 0 -> 960 amostras
	Bytes opus = {0xFC, 1, 2, 3, 4};
	CHECK_EQ(opus_packet_samples(opus.data(), opus.size()), 960);
	Bytes two = {0xFD, 1, 2}; // 2 quadros de 20 ms
	CHECK_EQ(opus_packet_samples(two.data(), two.size()), 1920);
	Bytes ten = {0x78, 9};    // config 15 (hibrido FB 20ms), code 0 -> 960
	CHECK_EQ(opus_packet_samples(ten.data(), ten.size()), 960);
	Bytes code3 = {0xFF, 0x03, 0}; // codigo 3 com 3 quadros de 20 ms
	CHECK_EQ(opus_packet_samples(code3.data(), code3.size()), 2880);
	Bytes code3bad = {0xFF, 0x00};
	CHECK_EQ(opus_packet_samples(code3bad.data(), code3bad.size()), 0);
	CHECK_EQ(opus_packet_samples(nullptr, 0), 0);
	OpusDepacketizer d;
	std::vector<AudioAu> out;
	d.push(1, 960, opus.data(), opus.size(), 5, out);
	d.push(3, 2880, opus.data(), opus.size(), 6, out); // perdeu o seq 2
	CHECK_EQ(out.size(), (size_t)2);
	CHECK_EQ(d.stats().packets_lost, (uint64_t)1);
	std::vector<uint8_t> big(1300, 0xFC);
	d.push(4, 0, big.data(), big.size(), 7, out);
	CHECK_EQ(out.size(), (size_t)2);
	CHECK_EQ(d.stats().malformed, (uint64_t)1);
}
