#include "bsp_proto.hpp"

#include <algorithm>
#include <cmath>

#include "json.hpp"
#include "ws_codec.hpp" // base64

namespace bdsm::bsp {

// ------------------------------------------------------------------------------ LineFramer
void LineFramer::feed(const char *data, size_t len, std::vector<std::string> &lines)
{
	if (overflow_)
		return;
	for (size_t i = 0; i < len; ++i) {
		char c = data[i];
		if (c == '\n') {
			if (!buf_.empty() && buf_.back() == '\r')
				buf_.pop_back();
			if (buf_.size() > kMaxControlLine) {
				overflow_ = true;
				buf_.clear();
				return;
			}
			if (!buf_.empty()) // linhas vazias sao ignoradas
				lines.push_back(buf_);
			buf_.clear();
			continue;
		}
		buf_.push_back(c);
		if (buf_.size() > kMaxControlLine + 1) { // +1: um '\r' pode preceder o '\n'
			overflow_ = true;
			buf_.clear();
			return;
		}
	}
}

// ------------------------------------------------------------------------------ helpers
VideoCodec video_codec_from(const std::string &s)
{
	std::string l;
	for (char c : s)
		l += (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
	if (l == "h264" || l == "avc")
		return VideoCodec::H264;
	if (l == "hevc" || l == "h265")
		return VideoCodec::Hevc;
	return VideoCodec::Unknown;
}

AudioCodec audio_codec_from(const std::string &s)
{
	std::string l;
	for (char c : s)
		l += (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
	if (l == "aac")
		return AudioCodec::Aac;
	if (l == "opus")
		return AudioCodec::Opus;
	return AudioCodec::Unknown;
}

namespace {

constexpr size_t kMaxNameLen = 128;
constexpr size_t kMaxCodeLen = 16;
constexpr size_t kMaxMessageLen = 256;
constexpr size_t kMaxParamSetLen = 1024; // SPS/PPS/VPS/AudioSpecificConfig decodificados

struct Fail {
	std::string msg;
};

// Leitura tipada com limites: lanca Fail (capturada em parse_control_line).
class Reader {
public:
	explicit Reader(const Json &obj) : o_(obj) {}

	const Json *get(const char *key) const { return o_.find(key); }

	bool get_int(const char *key, int64_t lo, int64_t hi, int64_t &out, bool required, int64_t def = 0) const
	{
		const Json *j = get(key);
		if (!j || j->is_null()) {
			if (required)
				throw Fail{std::string("campo ausente: ") + key};
			out = def;
			return false;
		}
		if (!j->is_number() || !std::isfinite(j->number) || j->number != std::floor(j->number))
			throw Fail{std::string("campo nao e inteiro: ") + key};
		if (j->number < (double)lo || j->number > (double)hi)
			throw Fail{std::string("campo fora dos limites: ") + key};
		out = (int64_t)j->number;
		return true;
	}
	int get_i(const char *key, int lo, int hi, bool required, int def = 0) const
	{
		int64_t v;
		get_int(key, lo, hi, v, required, def);
		return (int)v;
	}
	uint32_t get_u32(const char *key, bool required, uint32_t def = 0) const
	{
		int64_t v;
		get_int(key, 0, 4294967295LL, v, required, def);
		return (uint32_t)v;
	}
	bool get_bool(const char *key, bool def) const
	{
		const Json *j = get(key);
		if (!j || !j->is_bool())
			return def;
		return j->boolean;
	}
	std::string get_str(const char *key, size_t max_len, bool required, bool truncate = false) const
	{
		const Json *j = get(key);
		if (!j || j->is_null()) {
			if (required)
				throw Fail{std::string("campo ausente: ") + key};
			return {};
		}
		if (!j->is_string())
			throw Fail{std::string("campo nao e texto: ") + key};
		if (j->str.size() > max_len) {
			if (!truncate)
				throw Fail{std::string("texto longo demais: ") + key};
			return utf8_safe_truncate(j->str, max_len);
		}
		return j->str;
	}
	Bytes get_b64(const char *key, size_t max_len, bool required, size_t exact = 0) const
	{
		const Json *j = get(key);
		if (!j || j->is_null()) {
			if (required)
				throw Fail{std::string("campo ausente: ") + key};
			return {};
		}
		if (!j->is_string() || j->str.size() > (max_len * 4) / 3 + 8)
			throw Fail{std::string("base64 invalido: ") + key};
		std::string raw;
		if (!base64_decode(j->str, raw))
			throw Fail{std::string("base64 invalido: ") + key};
		if (raw.size() > max_len || (exact && raw.size() != exact))
			throw Fail{std::string("tamanho invalido: ") + key};
		return to_bytes(raw);
	}

	static std::string utf8_safe_truncate(const std::string &s, size_t max_len)
	{
		size_t cut = std::min(max_len, s.size());
		while (cut > 0 && cut < s.size() && ((unsigned char)s[cut] & 0xC0) == 0x80)
			--cut;
		return s.substr(0, cut);
	}

private:
	const Json &o_;
};

void parse_video(const Json &vj, VideoParams &v)
{
	if (!vj.is_object())
		throw Fail{"video nao e objeto"};
	Reader r(vj);
	v.codec = r.get_str("codec", 16, true);
	if (video_codec_from(v.codec) == VideoCodec::Unknown)
		throw Fail{"codec de video nao suportado"};
	v.width = r.get_i("width", 16, 8192, true);
	v.height = r.get_i("height", 16, 8192, true);
	v.fps = r.get_i("fps", 1, 240, false, 30);
	v.bitrate_kbps = r.get_i("bitrateKbps", 0, 1000000, false, 0);
	v.ssrc = r.get_u32("ssrc", true);
	v.pt = r.get_i("pt", 0, 127, false, 96);
	v.vps = r.get_b64("vps", kMaxParamSetLen, false);
	v.sps = r.get_b64("sps", kMaxParamSetLen, false);
	v.pps = r.get_b64("pps", kMaxParamSetLen, false);
	v.orientation = r.get_i("orientation", 0, 359, false, 0);
}

void parse_audio(const Json &aj, AudioParams &a)
{
	if (!aj.is_object())
		throw Fail{"audio nao e objeto"};
	Reader r(aj);
	a.codec = r.get_str("codec", 16, true);
	if (audio_codec_from(a.codec) == AudioCodec::Unknown)
		throw Fail{"codec de audio nao suportado"};
	a.rate = r.get_i("rate", 8000, 192000, false, 48000);
	a.channels = r.get_i("channels", 1, 8, false, 2);
	a.ssrc = r.get_u32("ssrc", true);
	a.pt = r.get_i("pt", 0, 127, false, 97);
	a.config = r.get_b64("config", kMaxParamSetLen, false);
}

void parse_welcome_fields(const Reader &r, const Json &root, Welcome &w, bool is_format)
{
	if (!is_format) {
		w.protocol_version = r.get_i("protocolVersion", 0, 1000, true);
		if (w.protocol_version != kProtocolVersion)
			throw Fail{"versao do protocolo nao suportada"};
		w.session_id = r.get_u32("sessionId", true);
		w.device_name = r.get_str("deviceName", kMaxNameLen, false, true);
		w.nonce = r.get_b64("nonce", kNonceLen, true, kNonceLen);
		w.keyframe_interval_ms = r.get_i("keyframeIntervalMs", 0, 60000, false, 2000);
		if (const Json *a = root.find("auth"); a && a->is_object())
			w.source_proof = Reader(*a).get_b64("proof", kSha256Len, false, kSha256Len);
	}
	const Json *v = root.find("video");
	if (!v)
		throw Fail{"campo ausente: video"};
	parse_video(*v, w.video);
	if (const Json *a = root.find("audio"); a && !a->is_null()) {
		parse_audio(*a, w.audio);
		w.has_audio = true;
	}
	if (const Json *n = root.find("net"); n && n->is_object()) {
		Reader nr(*n);
		w.net.mtu = nr.get_i("mtu", 200, 1452, false, 1200);
		w.net.latency_ms = nr.get_i("latencyMs", 0, 2000, false, 80);
		w.net.fec_k = nr.get_i("fecK", 0, 64, false, 0);
		w.net.fec_ssrc = nr.get_u32("fecSsrc", false, 0);
		w.net.fec_pt = nr.get_i("fecPt", 96, 127, false, 98);
		if (w.net.fec_ssrc == 0)
			w.net.fec_k = 0; // sem SSRC anunciado nao ha como reconhecer o fluxo FEC
		w.net.nack = nr.get_bool("nack", false);
		w.net.feedback_port = nr.get_i("feedbackPort", 0, 65535, false, 0);
		w.net.aead = nr.get_bool("aead", false);
	}
}

std::string b64(const Bytes &b) { return base64_encode(to_string(b)); }

} // namespace

// ------------------------------------------------------------------------------ parse
ParseResult parse_control_line(const std::string &line, ControlMessage &out)
{
	ParseResult res;
	if (line.size() > kMaxControlLine) {
		res.error = "linha de controle acima de 8 KiB";
		return res;
	}
	Json root;
	std::string jerr;
	if (!parse_json(line, root, &jerr) || !root.is_object()) {
		res.error = "JSON invalido";
		return res;
	}
	const Json *tj = root.find("type");
	if (!tj || !tj->is_string()) {
		res.error = "mensagem sem 'type'";
		return res;
	}
	const std::string &type = tj->str;
	try {
		Reader r(root);
		ControlMessage m;
		if (type == "WELCOME" || type == "FORMAT") {
			m.type = type == "WELCOME" ? MsgType::Welcome : MsgType::Format;
			parse_welcome_fields(r, root, m.welcome, type == "FORMAT");
		} else if (type == "ERROR") {
			m.type = MsgType::Error;
			m.error.code = r.get_str("code", kMaxCodeLen, false, true);
			m.error.message = r.get_str("message", kMaxMessageLen, false, true);
			if (const Json *s = root.find("supported"); s && s->is_array()) {
				for (const auto &it : s->items)
					if (it.is_number() && m.error.supported.size() < 8)
						m.error.supported.push_back((int)it.number);
			}
		} else if (type == "HEARTBEAT" || type == "HEARTBEAT_ACK") {
			m.type = type == "HEARTBEAT" ? MsgType::Heartbeat : MsgType::HeartbeatAck;
			const int64_t kLim = 9007199254740992LL; // 2^53: exato em double
			r.get_int("id", -kLim, kLim, m.heartbeat.id, true);
			r.get_int("ts", -kLim, kLim, m.heartbeat.ts, false, 0);
		} else if (type == "META") {
			m.type = MsgType::Meta;
			m.meta.orientation = r.get_i("orientation", 0, 359, false, 0);
			m.meta.lens = r.get_str("lens", 32, false, true);
			m.meta.battery = r.get_i("battery", 0, 100, false, -1);
			m.meta.rec = r.get_bool("rec", false);
			m.meta.thermal = r.get_i("thermal", 0, 10, false, 0);
		} else if (type == "SR") {
			m.type = MsgType::Sr;
			int64_t v;
			const int64_t kLim = 9007199254740992LL;
			if (root.find("ntpSec")) { // formato do app: NTP 32.32 + objetos video/audio com o `rtp`
				int64_t sec, frac;
				const int64_t kNtpToUnix = 2208988800LL;
				r.get_int("ntpSec", kNtpToUnix, 4294967295LL, sec, true);
				r.get_int("ntpFrac", 0, 4294967295LL, frac, false, 0);
				m.sr.ntp_ms = (sec - kNtpToUnix) * 1000 + ((frac * 1000) >> 32);
				for (int k = 0; k < 2; ++k) {
					const Json *o = root.find(k == 0 ? "video" : "audio");
					if (!o || !o->is_object())
						continue;
					Reader orr(*o);
					orr.get_int("rtp", 0, 4294967295LL, v, true);
					(k == 0 ? m.sr.has_video : m.sr.has_audio) = true;
					(k == 0 ? m.sr.vrtp : m.sr.artp) = (uint32_t)v;
				}
			} else { // formato simples
				r.get_int("ntpMs", 0, kLim, m.sr.ntp_ms, true);
				m.sr.has_video = r.get_int("vrtp", 0, 4294967295LL, v, false);
				m.sr.vrtp = (uint32_t)v;
				m.sr.has_audio = r.get_int("artp", 0, 4294967295LL, v, false);
				m.sr.artp = (uint32_t)v;
			}
			if (!m.sr.has_video && !m.sr.has_audio)
				throw Fail{"SR sem referencia RTP de video nem de audio"};
		} else if (type == "READY") {
			m.type = MsgType::Ready;
			m.ready_udp_port = r.get_i("udpPort", 1, 65535, true);
		} else if (type == "START") {
			m.type = MsgType::Start;
		} else if (type == "STOP") {
			m.type = MsgType::Stop;
		} else if (type == "BYE") {
			m.type = MsgType::Bye;
		} else if (type == "TALLY") {
			m.type = MsgType::Tally;
			m.tally_state = r.get_str("state", 16, true);
		} else if (type == "HELLO") { // a fonte nunca envia, mas e util em testes e simuladores
			m.type = MsgType::Hello;
		} else {
			res.status = ParseStatus::Ignored; // tipos novos de versoes futuras
			return res;
		}
		out = std::move(m);
		res.status = ParseStatus::Ok;
	} catch (const Fail &f) {
		res.status = ParseStatus::Invalid;
		res.error = f.msg;
	}
	return res;
}

// ------------------------------------------------------------------------------ build
static std::string q(const std::string &s) { return json_quote(s); }

static std::string str_array(const std::vector<std::string> &v)
{
	std::string s = "[";
	for (size_t i = 0; i < v.size(); ++i) {
		if (i)
			s += ",";
		s += q(v[i]);
	}
	return s + "]";
}

std::string build_hello(const HelloMsg &h)
{
	std::string s = "{\"type\":\"HELLO\",\"protocolVersion\":" + std::to_string(h.protocol_version);
	s += ",\"clientId\":" + q(h.client_id);
	s += ",\"clientName\":" + q(h.client_name);
	s += ",\"nonce\":" + q(b64(h.nonce));
	s += ",\"caps\":{\"video\":" + str_array(h.caps.video) + ",\"audio\":" + str_array(h.caps.audio);
	s += std::string(",\"nack\":") + (h.caps.nack ? "true" : "false");
	s += std::string(",\"fec\":") + (h.caps.fec ? "true" : "false");
	s += std::string(",\"aead\":") + (h.caps.aead ? "true" : "false") + "}";
	s += ",\"udpPort\":" + std::to_string(h.udp_port);
	s += ",\"auth\":{\"scheme\":" + q(h.auth_scheme) + ",\"proof\":" + q(b64(h.proof)) + "}}\n";
	return s;
}

std::string build_ready(int udp_port) { return "{\"type\":\"READY\",\"udpPort\":" + std::to_string(udp_port) + "}\n"; }

std::string build_heartbeat(int64_t id, int64_t ts)
{
	return "{\"type\":\"HEARTBEAT\",\"id\":" + std::to_string(id) + ",\"ts\":" + std::to_string(ts) + "}\n";
}

std::string build_heartbeat_ack(int64_t id, int64_t ts)
{
	return "{\"type\":\"HEARTBEAT_ACK\",\"id\":" + std::to_string(id) + ",\"ts\":" + std::to_string(ts) + "}\n";
}

std::string build_bye() { return "{\"type\":\"BYE\"}\n"; }

std::string build_tally(const std::string &state)
{
	std::string st = (state == "PROGRAM" || state == "PREVIEW") ? state : "OFF";
	return "{\"type\":\"TALLY\",\"state\":\"" + st + "\"}\n";
}

std::string build_welcome(const Welcome &w)
{
	std::string s = "{\"type\":\"WELCOME\",\"protocolVersion\":" + std::to_string(w.protocol_version);
	s += ",\"sessionId\":" + std::to_string(w.session_id);
	s += ",\"deviceName\":" + q(w.device_name);
	s += ",\"nonce\":" + q(b64(w.nonce));
	s += ",\"video\":{\"codec\":" + q(w.video.codec) + ",\"width\":" + std::to_string(w.video.width);
	s += ",\"height\":" + std::to_string(w.video.height) + ",\"fps\":" + std::to_string(w.video.fps);
	s += ",\"bitrateKbps\":" + std::to_string(w.video.bitrate_kbps);
	s += ",\"ssrc\":" + std::to_string(w.video.ssrc) + ",\"pt\":" + std::to_string(w.video.pt);
	if (!w.video.vps.empty())
		s += ",\"vps\":" + q(b64(w.video.vps));
	if (!w.video.sps.empty())
		s += ",\"sps\":" + q(b64(w.video.sps));
	if (!w.video.pps.empty())
		s += ",\"pps\":" + q(b64(w.video.pps));
	s += ",\"orientation\":" + std::to_string(w.video.orientation) + "}";
	if (w.has_audio) {
		s += ",\"audio\":{\"codec\":" + q(w.audio.codec) + ",\"rate\":" + std::to_string(w.audio.rate);
		s += ",\"channels\":" + std::to_string(w.audio.channels) + ",\"ssrc\":" + std::to_string(w.audio.ssrc);
		s += ",\"pt\":" + std::to_string(w.audio.pt);
		if (!w.audio.config.empty())
			s += ",\"config\":" + q(b64(w.audio.config));
		s += "}";
	}
	s += ",\"net\":{\"mtu\":" + std::to_string(w.net.mtu) + ",\"latencyMs\":" + std::to_string(w.net.latency_ms);
	s += ",\"fecK\":" + std::to_string(w.net.fec_k) + std::string(",\"nack\":") + (w.net.nack ? "true" : "false");
	if (w.net.fec_k > 0)
		s += ",\"fecSsrc\":" + std::to_string(w.net.fec_ssrc) + ",\"fecPt\":" + std::to_string(w.net.fec_pt);
	s += ",\"feedbackPort\":" + std::to_string(w.net.feedback_port);
	s += std::string(",\"aead\":") + (w.net.aead ? "true" : "false") + "}";
	s += ",\"keyframeIntervalMs\":" + std::to_string(w.keyframe_interval_ms);
	if (!w.source_proof.empty())
		s += ",\"auth\":{\"proof\":" + q(b64(w.source_proof)) + "}";
	s += "}\n";
	return s;
}

} // namespace bdsm::bsp
