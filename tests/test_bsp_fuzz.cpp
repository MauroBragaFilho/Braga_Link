// BSP: fuzz deterministico (PRNG fixo) das ENTRADAS EXTERNAS: JSON de controle, linhas, RTP,
// payloads H.264/HEVC/AAC/Opus e o pipeline inteiro. O objetivo e nao travar/crashar e manter os
// invariantes (nada fora dos limites). Rode com sanitizers para mais rigor (g++ -fsanitize=address,undefined).
#include <cstring>
#include <string>
#include <vector>

#include "bsp_pipeline.hpp"
#include "bsp_testutil.hpp"
#include "minitest.hpp"

using namespace bdsm::bsp;

namespace {

struct Rng {
	uint64_t s;
	explicit Rng(uint64_t seed) : s(seed) {}
	uint32_t next()
	{
		s = s * 6364136223846793005ULL + 1442695040888963407ULL;
		return (uint32_t)(s >> 33);
	}
	size_t below(size_t n) { return n ? next() % n : 0; }
};

Bytes random_bytes(Rng &r, size_t n)
{
	Bytes b(n);
	for (auto &c : b)
		c = (uint8_t)r.next();
	return b;
}

std::string mutate(Rng &r, std::string s)
{
	int ops = 1 + (int)r.below(6);
	for (int i = 0; i < ops && !s.empty(); ++i) {
		size_t p = r.below(s.size());
		switch (r.below(4)) {
		case 0:
			s[p] = (char)r.next();
			break;
		case 1:
			s.erase(p, 1 + r.below(8));
			break;
		case 2:
			s.insert(p, std::string(1 + r.below(4), "{}[]\",:0-9e."[r.below(14)]));
			break;
		default:
			s.resize(p);
		}
	}
	return s;
}

} // namespace

TEST(bsp_fuzz_control_json)
{
	const std::string seed_msgs[] = {
		R"({"type":"WELCOME","protocolVersion":2,"sessionId":305419896,"deviceName":"Scorpio","nonce":"AAECAwQFBgcICQoLDA0ODw==","video":{"codec":"h264","width":1920,"height":1080,"fps":30,"bitrateKbps":10000,"ssrc":1111,"pt":96,"sps":"Z0IAH5WoUB4Bln4=","pps":"aM48gA==","orientation":0},"audio":{"codec":"aac","rate":48000,"channels":2,"ssrc":2222,"pt":97,"config":"EBA="},"net":{"mtu":1200,"latencyMs":80,"fecK":0,"nack":true,"feedbackPort":7071,"aead":true},"keyframeIntervalMs":2000})",
		R"({"type":"HEARTBEAT","id":7,"ts":1234})",
		R"({"type":"META","orientation":90,"lens":"1x","battery":73,"rec":false,"thermal":0})",
		R"({"type":"ERROR","code":"VERSION","message":"x","supported":[2]})",
		R"({"type":"SR","ntpMs":1790000000123,"vrtp":90000,"artp":48000})",
		R"({"type":"FORMAT","video":{"codec":"hevc","width":640,"height":360,"ssrc":5}})",
	};
	Rng r(1);
	int ok = 0;
	for (int i = 0; i < 20000; ++i) {
		std::string m = mutate(r, seed_msgs[r.below(6)]);
		ControlMessage cm;
		ParseResult pr = parse_control_line(m, cm);
		if (pr.status == ParseStatus::Ok)
			++ok;
		// invariantes dos campos validados
		if (pr.status == ParseStatus::Ok && (cm.type == MsgType::Welcome || cm.type == MsgType::Format)) {
			CHECK(cm.welcome.video.width >= 16 && cm.welcome.video.width <= 8192);
			CHECK(cm.welcome.video.height >= 16 && cm.welcome.video.height <= 8192);
			CHECK(cm.welcome.video.pt >= 0 && cm.welcome.video.pt <= 127);
			CHECK(cm.welcome.net.mtu >= 200 && cm.welcome.net.mtu <= 1452);
			CHECK(cm.welcome.video.sps.size() <= 1024);
			CHECK(cm.welcome.device_name.size() <= 128);
			if (cm.type == MsgType::Welcome)
				CHECK_EQ(cm.welcome.nonce.size(), (size_t)16);
		}
	}
	CHECK(ok > 100); // o fuzz ainda alcanca mensagens validas
	// bytes totalmente aleatorios
	for (int i = 0; i < 5000; ++i) {
		Bytes b = random_bytes(r, r.below(300));
		ControlMessage cm;
		parse_control_line(std::string(b.begin(), b.end()), cm);
	}
	// framer com blocos aleatorios
	LineFramer f;
	std::vector<std::string> lines;
	for (int i = 0; i < 2000; ++i) {
		Bytes b = random_bytes(r, 1 + r.below(900));
		for (auto &c : b)
			if (r.below(40) == 0)
				c = '\n';
		f.feed((const char *)b.data(), b.size(), lines);
		for (const auto &l : lines)
			CHECK(l.size() <= kMaxControlLine);
		lines.clear();
		if (f.overflow())
			f.reset();
	}
}

TEST(bsp_fuzz_depacketizers)
{
	Rng r(2);
	for (NalCodec codec : {NalCodec::H264, NalCodec::Hevc}) {
		VideoDepacketizer d(codec);
		std::vector<VideoAu> out;
		uint16_t seq = (uint16_t)r.next();
		uint32_t ts = 0;
		for (int i = 0; i < 30000; ++i) {
			Bytes p = random_bytes(r, r.below(1300));
			if (!p.empty() && r.below(3)) // cabecalhos NAL plausiveis: tipos 1..28 / 1..49
				p[0] = codec == NalCodec::H264 ? (uint8_t)(r.below(32)) : (uint8_t)(r.below(64) << 1);
			if (r.below(5) == 0)
				seq = (uint16_t)(seq + r.below(4)); // buracos
			if (r.below(4) == 0)
				ts += 3000;
			d.push(seq++, ts, r.below(3) == 0, p.data(), p.size(), i, out);
			if (r.below(500) == 0)
				d.flush(out);
			if (r.below(2000) == 0)
				d.reset();
		}
		for (const auto &au : out)
			CHECK(!au.data.empty());
	}
	AacDepacketizer aac;
	OpusDepacketizer opus;
	std::vector<AudioAu> aout;
	for (int i = 0; i < 30000; ++i) {
		Bytes p = random_bytes(r, r.below(400));
		if (p.size() > 3 && r.below(2)) {
			p[0] = 0;
			p[1] = (uint8_t)(16 * (1 + r.below(3)));
		}
		aac.push((uint16_t)(i * (1 + r.below(2))), (uint32_t)i, p.data(), p.size(), i, aout);
		opus.push((uint16_t)i, (uint32_t)i, p.data(), p.size(), i, aout);
	}
	for (const auto &a : aout)
		CHECK(!a.data.empty() && a.data.size() < 8192);
}

TEST(bsp_fuzz_rtp_and_pipeline)
{
	Rng r(3);
	// RTP/RTCP/ASC/SPS sobre bytes aleatorios
	for (int i = 0; i < 20000; ++i) {
		Bytes b = random_bytes(r, r.below(200));
		RtpHeader h;
		if (parse_rtp(b.data(), b.size(), h)) {
			CHECK(h.payload_off + h.payload_len <= b.size());
		}
		RtcpSr sr;
		parse_rtcp_sr(b.data(), b.size(), sr);
		parse_audio_specific_config(b.data(), b.size());
		int w, hh;
		h264_sps_dimensions(b.data(), b.size(), w, hh);
		split_annexb(b.data(), b.size());
		avcc_to_annexb(b.data(), b.size());
		FbMessage m;
		parse_feedback(b.data(), b.size(), m);
	}
	// pipeline inteiro (com e sem AEAD) recebendo lixo com SSRC validos
	for (int aead = 0; aead < 2; ++aead) {
		auto crypto = make_reference_crypto();
		PipelineConfig cfg;
		cfg.welcome.video.codec = "h264";
		cfg.welcome.video.ssrc = 1111;
		cfg.welcome.has_audio = true;
		cfg.welcome.audio.codec = "aac";
		cfg.welcome.audio.ssrc = 2222;
		cfg.welcome.net.aead = aead != 0;
		cfg.welcome.nonce = Bytes(16, 2);
		cfg.nonce_r = Bytes(16, 1);
		cfg.kt = Bytes(32, 7);
		ReceiverPipeline pl(*crypto, cfg);
		CHECK(pl.ok());
		std::vector<TimedVideo> v;
		std::vector<TimedAudio> a;
		int64_t t = 0;
		for (int i = 0; i < 20000; ++i) {
			Bytes b = random_bytes(r, 12 + r.below(1300));
			b[0] = 0x80;
			uint32_t ssrc = r.below(2) ? 1111 : 2222;
			b[8] = (uint8_t)(ssrc >> 24);
			b[9] = (uint8_t)(ssrc >> 16);
			b[10] = (uint8_t)(ssrc >> 8);
			b[11] = (uint8_t)ssrc;
			pl.on_datagram(b.data(), b.size(), t += kNsPerMs);
			if (i % 5 == 0)
				pl.poll(t, v, a);
		}
		pl.poll(t + 10 * kNsPerSec, v, a);
		PipelineStats st = pl.stats(t);
		if (aead)
			CHECK(v.empty() && a.empty()); // sem a chave certa nada de aleatorio passa na tag
		CHECK(st.datagrams == 20000);
	}
}
