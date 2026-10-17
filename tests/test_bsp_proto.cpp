// BSP: mensagens do canal de controle (JSON por linha, limites da secao 4).
#include <cstdlib>
#include <string>
#include <vector>

#include "bsp_proto.hpp"
#include "json.hpp"
#include "minitest.hpp"
#include "ws_codec.hpp"

using namespace bdsm::bsp;

namespace {

std::string kWelcomeSpec =
	R"({"type":"WELCOME","protocolVersion":2,"sessionId":305419896,"deviceName":"Scorpio","nonce":"AAECAwQFBgcICQoLDA0ODw==",)"
	R"("video":{"codec":"h264","width":1920,"height":1080,"fps":30,"bitrateKbps":10000,"ssrc":1111,"pt":96,"sps":"Z0IAH5WoUB4Bln4=","pps":"aM48gA==","orientation":0},)"
	R"("audio":{"codec":"aac","rate":48000,"channels":2,"ssrc":2222,"pt":97,"config":"EBA="},)"
	R"("net":{"mtu":1200,"latencyMs":80,"fecK":0,"nack":true,"feedbackPort":7071,"aead":true},)"
	R"("keyframeIntervalMs":2000})";

void feed_s(LineFramer &f, const std::string &s, std::vector<std::string> &lines)
{
	f.feed(s.data(), s.size(), lines);
}

Bytes nonce16(int start)
{
	Bytes b;
	for (int i = 0; i < 16; ++i)
		b.push_back((uint8_t)(start + i));
	return b;
}

} // namespace

TEST(bsp_proto_parse_welcome_from_spec_example)
{
	ControlMessage m;
	auto r = parse_control_line(kWelcomeSpec, m);
	CHECK(r.status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Welcome);
	CHECK_EQ(m.welcome.session_id, 305419896u);
	CHECK_EQ(m.welcome.device_name, "Scorpio");
	CHECK(m.welcome.nonce == nonce16(0));
	CHECK_EQ(m.welcome.video.codec, "h264");
	CHECK_EQ(m.welcome.video.width, 1920);
	CHECK_EQ(m.welcome.video.height, 1080);
	CHECK_EQ(m.welcome.video.fps, 30);
	CHECK_EQ(m.welcome.video.bitrate_kbps, 10000);
	CHECK_EQ(m.welcome.video.ssrc, 1111u);
	CHECK_EQ(m.welcome.video.pt, 96);
	CHECK_EQ(m.welcome.video.sps.size(), (size_t)11);
	CHECK_EQ((int)m.welcome.video.sps[0], 0x67);
	CHECK_EQ(m.welcome.video.pps.size(), (size_t)4);
	CHECK(m.welcome.has_audio);
	CHECK_EQ(m.welcome.audio.codec, "aac");
	CHECK_EQ(m.welcome.audio.rate, 48000);
	CHECK_EQ(m.welcome.audio.channels, 2);
	CHECK_EQ(m.welcome.audio.ssrc, 2222u);
	CHECK_EQ(m.welcome.audio.pt, 97);
	CHECK_EQ(m.welcome.audio.config.size(), (size_t)2);
	CHECK_EQ(m.welcome.net.mtu, 1200);
	CHECK_EQ(m.welcome.net.latency_ms, 80);
	CHECK(m.welcome.net.nack);
	CHECK(m.welcome.net.aead);
	CHECK_EQ(m.welcome.net.feedback_port, 7071);
	CHECK_EQ(m.welcome.keyframe_interval_ms, 2000);
}

TEST(bsp_proto_welcome_roundtrip_and_unknown_fields_ignored)
{
	Welcome w;
	w.session_id = 4294967295u;
	w.device_name = "Galaxy \"S20\" \\ FE";
	w.nonce = nonce16(40);
	w.video.codec = "hevc";
	w.video.width = 3840;
	w.video.height = 2160;
	w.video.fps = 60;
	w.video.ssrc = 4000000000u;
	w.video.vps = {1, 2, 3};
	w.video.sps = {4, 5};
	w.video.pps = {6};
	w.has_audio = true;
	w.audio.codec = "opus";
	w.audio.ssrc = 7;
	w.net.aead = true;
	w.net.feedback_port = 7071;
	std::string wire = build_welcome(w);
	CHECK(wire.back() == '\n');
	std::string line = wire.substr(0, wire.size() - 1);
	// campo desconhecido, em qualquer nivel, deve ser ignorado
	size_t pos = line.find("\"deviceName\"");
	line.insert(pos, "\"futuro\":{\"x\":[1,2,3]},");
	ControlMessage m;
	CHECK(parse_control_line(line, m).status == ParseStatus::Ok);
	CHECK_EQ(m.welcome.device_name, w.device_name);
	CHECK_EQ(m.welcome.session_id, w.session_id);
	CHECK_EQ(m.welcome.video.ssrc, w.video.ssrc);
	CHECK(m.welcome.video.vps == w.video.vps);
	CHECK(m.welcome.video.sps == w.video.sps);
	CHECK_EQ(m.welcome.audio.codec, "opus");
	CHECK(m.welcome.nonce == w.nonce);
}

TEST(bsp_proto_welcome_limits)
{
	auto mutate = [](const std::string &from, const std::string &to) {
		std::string s = kWelcomeSpec;
		size_t p = s.find(from);
		if (p == std::string::npos)
			throw std::runtime_error("trecho nao encontrado: " + from);
		s.replace(p, from.size(), to);
		return s;
	};
	ControlMessage m;
	CHECK(parse_control_line(mutate("\"protocolVersion\":2", "\"protocolVersion\":3"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"width\":1920", "\"width\":100000"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"width\":1920", "\"width\":0"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"width\":1920", "\"width\":19.5"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"width\":1920", "\"width\":\"1920\""), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"fps\":30", "\"fps\":1000"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"ssrc\":1111", "\"ssrc\":-1"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"ssrc\":1111", "\"ssrc\":4294967296"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"pt\":96", "\"pt\":128"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"codec\":\"h264\"", "\"codec\":\"vp9\""), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"codec\":\"aac\"", "\"codec\":\"mp3\""), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"nonce\":\"AAECAwQFBgcICQoLDA0ODw==\"", "\"nonce\":\"AAEC\""), m).status ==
	      ParseStatus::Invalid); // nonce com tamanho errado
	CHECK(parse_control_line(mutate("\"nonce\":\"AAECAwQFBgcICQoLDA0ODw==\"", "\"nonce\":\"@@@@\""), m).status ==
	      ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"sps\":\"Z0IAH5WoUB4Bln4=\"", "\"sps\":\"" + std::string(4000, 'A') + "\""), m)
		      .status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"mtu\":1200", "\"mtu\":9000"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"latencyMs\":80", "\"latencyMs\":-5"), m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(mutate("\"feedbackPort\":7071", "\"feedbackPort\":70000"), m).status == ParseStatus::Invalid);
	// video ausente
	CHECK(parse_control_line(R"({"type":"WELCOME","protocolVersion":2,"sessionId":1,"nonce":"AAECAwQFBgcICQoLDA0ODw=="})", m)
		      .status == ParseStatus::Invalid);
	// somente video (sem audio) e valido
	std::string no_audio = kWelcomeSpec;
	size_t a = no_audio.find(",\"audio\"");
	size_t b = no_audio.find(",\"net\"");
	no_audio.erase(a, b - a);
	CHECK(parse_control_line(no_audio, m).status == ParseStatus::Ok);
	CHECK(!m.welcome.has_audio);
	// nome longo e truncado (nao rejeitado)
	std::string longname = mutate("\"deviceName\":\"Scorpio\"", "\"deviceName\":\"" + std::string(500, 'x') + "\"");
	CHECK(parse_control_line(longname, m).status == ParseStatus::Ok);
	CHECK_EQ(m.welcome.device_name.size(), (size_t)128);
}

TEST(bsp_proto_other_messages)
{
	ControlMessage m;
	CHECK(parse_control_line(R"({"type":"HEARTBEAT","id":7,"ts":123456789012})", m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Heartbeat);
	CHECK_EQ(m.heartbeat.id, (int64_t)7);
	CHECK_EQ(m.heartbeat.ts, (int64_t)123456789012);
	CHECK(parse_control_line(R"({"type":"HEARTBEAT_ACK","id":7,"ts":5})", m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::HeartbeatAck);
	CHECK(parse_control_line(R"({"type":"HEARTBEAT"})", m).status == ParseStatus::Invalid); // sem id
	CHECK(parse_control_line(R"({"type":"META","orientation":90,"lens":"1x","battery":73,"rec":true,"thermal":2})", m)
		      .status == ParseStatus::Ok);
	CHECK_EQ(m.meta.orientation, 90);
	CHECK_EQ(m.meta.lens, "1x");
	CHECK_EQ(m.meta.battery, 73);
	CHECK(m.meta.rec);
	CHECK_EQ(m.meta.thermal, 2);
	CHECK(parse_control_line(R"({"type":"META","battery":300})", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(R"({"type":"ERROR","code":"AUTH","message":"prova invalida"})", m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Error);
	CHECK_EQ(m.error.code, "AUTH");
	CHECK(parse_control_line(R"({"type":"ERROR","code":"VERSION","supported":[2,3],"message":"x"})", m).status ==
	      ParseStatus::Ok);
	CHECK_EQ(m.error.supported.size(), (size_t)2);
	CHECK(parse_control_line(R"({"type":"STOP"})", m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Stop);
	CHECK(parse_control_line(R"({"type":"START"})", m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Start);
	CHECK(parse_control_line(R"({"type":"BYE"})", m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Bye);
	CHECK(parse_control_line(R"({"type":"SR","ntpMs":1790000000123,"vrtp":90000,"artp":48000})", m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Sr);
	CHECK_EQ(m.sr.ntp_ms, (int64_t)1790000000123LL);
	CHECK(m.sr.has_video && m.sr.has_audio);
	CHECK_EQ(m.sr.vrtp, 90000u);
	CHECK(parse_control_line(R"({"type":"SR","ntpMs":5})", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(R"({"type":"SR","ntpMs":5,"vrtp":-1})", m).status == ParseStatus::Invalid);
}

TEST(bsp_proto_sr_in_app_format_and_welcome_source_proof)
{
	ControlMessage m;
	// formato do app: ntpSec/ntpFrac (32.32 desde 1900) e objetos video/audio com o `rtp`
	std::string sr = R"({"type":"SR","ntpSec":3998988800,"ntpFrac":528280977,)"
			 R"("video":{"ssrc":1111,"rtp":123456,"packets":10,"octets":9000},)"
			 R"("audio":{"ssrc":2222,"rtp":654321,"packets":5,"octets":400}})";
	CHECK(parse_control_line(sr, m).status == ParseStatus::Ok);
	CHECK(m.type == MsgType::Sr);
	CHECK(m.sr.has_video && m.sr.has_audio);
	CHECK_EQ(m.sr.vrtp, 123456u);
	CHECK_EQ(m.sr.artp, 654321u);
	CHECK(std::llabs(m.sr.ntp_ms - 1790000000123LL) <= 1); // a mesma hora do formato simples
	// so video
	CHECK(parse_control_line(R"({"type":"SR","ntpSec":3998988800,"video":{"rtp":7}})", m).status == ParseStatus::Ok);
	CHECK(m.sr.has_video && !m.sr.has_audio);
	// sem nenhum fluxo, rtp ausente ou ntp anterior a 1970: invalido
	CHECK(parse_control_line(R"({"type":"SR","ntpSec":3998988800})", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(R"({"type":"SR","ntpSec":3998988800,"video":{"ssrc":1}})", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(R"({"type":"SR","ntpSec":5,"video":{"rtp":7}})", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line(R"({"type":"SR","ntpSec":3998988800,"video":{"rtp":-4}})", m).status == ParseStatus::Invalid);

	// WELCOME com auth.proof (32 bytes) lido e reconstruido; tamanho errado e invalido
	Welcome w;
	w.session_id = 5;
	w.nonce = nonce16(16);
	w.video.codec = "h264";
	w.video.width = 320;
	w.video.height = 180;
	w.video.ssrc = 1;
	w.video.fps = 30;
	w.source_proof = Bytes(32, 0x5A);
	std::string wire = build_welcome(w);
	CHECK(parse_control_line(wire.substr(0, wire.size() - 1), m).status == ParseStatus::Ok);
	CHECK(m.welcome.source_proof == w.source_proof);
	w.source_proof = Bytes(31, 1);
	wire = build_welcome(w);
	CHECK(parse_control_line(wire.substr(0, wire.size() - 1), m).status == ParseStatus::Invalid);
	w.source_proof.clear();
	wire = build_welcome(w);
	CHECK(parse_control_line(wire.substr(0, wire.size() - 1), m).status == ParseStatus::Ok);
	CHECK(m.welcome.source_proof.empty());
}

TEST(bsp_proto_invalid_and_unknown)
{
	ControlMessage m;
	CHECK(parse_control_line("", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line("nao e json", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line("[1,2,3]", m).status == ParseStatus::Invalid);
	CHECK(parse_control_line("{\"a\":1}", m).status == ParseStatus::Invalid);        // sem type
	CHECK(parse_control_line("{\"type\":5}", m).status == ParseStatus::Invalid);     // type nao e texto
	CHECK(parse_control_line("{\"type\":\"WELCOME\"", m).status == ParseStatus::Invalid); // truncado
	CHECK(parse_control_line(R"({"type":"NOVIDADE_FUTURA","x":1})", m).status == ParseStatus::Ignored);
	// profundidade excessiva
	std::string deep(200, '[');
	CHECK(parse_control_line("{\"type\":\"META\",\"x\":" + deep + "}", m).status == ParseStatus::Invalid);
	// linha acima de 8 KiB
	std::string big = R"({"type":"META","lens":")" + std::string(9000, 'a') + "\"}";
	CHECK(parse_control_line(big, m).status == ParseStatus::Invalid);
}

TEST(bsp_proto_line_framer)
{
	LineFramer f;
	std::vector<std::string> lines;
	feed_s(f, "{\"type\":\"BYE\"}\n{\"type\":\"ST", lines);
	CHECK_EQ(lines.size(), (size_t)1);
	CHECK_EQ(lines[0], "{\"type\":\"BYE\"}");
	feed_s(f, "OP\"}\r\n\n", lines); // \r\n e linha vazia
	CHECK_EQ(lines.size(), (size_t)2);
	CHECK_EQ(lines[1], "{\"type\":\"STOP\"}");
	CHECK(!f.overflow());
	// fragmentado byte a byte
	LineFramer g;
	std::vector<std::string> l2;
	std::string msg = "{\"type\":\"START\"}\n";
	for (char c : msg)
		g.feed(&c, 1, l2);
	CHECK_EQ(l2.size(), (size_t)1);
}

TEST(bsp_proto_line_framer_overflow)
{
	LineFramer f;
	std::vector<std::string> lines;
	std::string chunk(1000, 'x');
	for (int i = 0; i < 8; ++i)
		f.feed(chunk.data(), chunk.size(), lines);
	CHECK(!f.overflow()); // 8000 < 8192
	f.feed(chunk.data(), chunk.size(), lines);
	CHECK(f.overflow()); // 9000 sem '\n'
	CHECK(lines.empty());
	feed_s(f, "{\"type\":\"BYE\"}\n", lines); // apos o estouro nada mais e entregue
	CHECK(lines.empty());
	f.reset();
	CHECK(!f.overflow());
	// linha com '\n' mas grande demais
	LineFramer g;
	std::string line(kMaxControlLine + 5, 'y');
	line += '\n';
	g.feed(line.data(), line.size(), lines);
	CHECK(g.overflow());
	// exatamente no limite e aceito
	LineFramer h;
	std::string ok(kMaxControlLine, 'z');
	ok += '\n';
	h.feed(ok.data(), ok.size(), lines);
	CHECK(!h.overflow());
	CHECK_EQ(lines.size(), (size_t)1);
}

TEST(bsp_proto_build_messages)
{
	HelloMsg h;
	h.client_id = "obs-0123";
	h.client_name = "OBS \"PC\"";
	h.nonce = nonce16(0);
	h.udp_port = 50123;
	h.proof = Bytes(32, 0xAB);
	std::string hello = build_hello(h);
	CHECK(hello.back() == '\n');
	CHECK(hello.size() < kMaxControlLine);
	bdsm::Json j;
	CHECK(bdsm::parse_json(hello.substr(0, hello.size() - 1), j));
	CHECK_EQ(j.find("type")->str, "HELLO");
	CHECK_EQ((int)j.find("protocolVersion")->number, 2);
	CHECK_EQ(j.find("clientId")->str, "obs-0123");
	CHECK_EQ(j.find("clientName")->str, "OBS \"PC\"");
	CHECK_EQ(j.find("nonce")->str, "AAECAwQFBgcICQoLDA0ODw==");
	CHECK_EQ((int)j.find("udpPort")->number, 50123);
	const bdsm::Json *caps = j.find("caps");
	CHECK(caps && caps->find("aead") && caps->find("aead")->boolean);
	CHECK(caps->find("video")->items.size() == 2);
	const bdsm::Json *auth = j.find("auth");
	CHECK_EQ(auth->find("scheme")->str, "link-token");
	std::string raw;
	CHECK(bdsm::base64_decode(auth->find("proof")->str, raw));
	CHECK_EQ(raw.size(), (size_t)32);

	CHECK_EQ(build_ready(50123), "{\"type\":\"READY\",\"udpPort\":50123}\n");
	CHECK_EQ(build_heartbeat(3, 99), "{\"type\":\"HEARTBEAT\",\"id\":3,\"ts\":99}\n");
	CHECK_EQ(build_heartbeat_ack(3, 99), "{\"type\":\"HEARTBEAT_ACK\",\"id\":3,\"ts\":99}\n");
	CHECK_EQ(build_bye(), "{\"type\":\"BYE\"}\n");
	CHECK_EQ(build_tally("PROGRAM"), "{\"type\":\"TALLY\",\"state\":\"PROGRAM\"}\n");
	CHECK_EQ(build_tally("lixo"), "{\"type\":\"TALLY\",\"state\":\"OFF\"}\n");
	// o que construimos, o parser le
	ControlMessage m;
	CHECK(parse_control_line(build_heartbeat(3, 99).substr(0, build_heartbeat(3, 99).size() - 1), m).status ==
	      ParseStatus::Ok);
	CHECK_EQ(m.heartbeat.id, (int64_t)3);
}

TEST(bsp_proto_codec_names)
{
	CHECK(video_codec_from("H264") == VideoCodec::H264);
	CHECK(video_codec_from("hevc") == VideoCodec::Hevc);
	CHECK(video_codec_from("H265") == VideoCodec::Hevc);
	CHECK(video_codec_from("av1") == VideoCodec::Unknown);
	CHECK(audio_codec_from("AAC") == AudioCodec::Aac);
	CHECK(audio_codec_from("opus") == AudioCodec::Opus);
	CHECK(audio_codec_from("") == AudioCodec::Unknown);
}
