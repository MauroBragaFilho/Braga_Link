// BSP v2: mensagens do CANAL DE CONTROLE (secao 4 da especificacao): um objeto JSON por linha
// (UTF-8, '\n', no maximo 8 KiB). Logica pura (sem rede): serializa as mensagens do receptor
// (HELLO, READY, HEARTBEAT, ...) e interpreta as da fonte (WELCOME, META, ERROR, ...) com LIMITES
// em todos os campos externos. Campos desconhecidos sao ignorados; `type` desconhecido e ignorado.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "bsp_crypto.hpp"

namespace bdsm::bsp {

constexpr size_t kMaxControlLine = 8 * 1024; // secao 4: acima disso, erro e fechamento
constexpr int kProtocolVersion = 2;
constexpr int kDefaultControlPort = 7070;
constexpr size_t kNonceLen = 16;

// ---- divisao do fluxo TCP em linhas ----------------------------------------------------------

// Acumula bytes do TCP e entrega linhas completas (sem o '\n'; '\r' final removido). Se uma linha
// passar de 8 KiB (com ou sem '\n'), `overflow()` fica true e nada mais e entregue.
class LineFramer {
public:
	// Alimenta os bytes recebidos e anexa as linhas completas a `lines`.
	void feed(const char *data, size_t len, std::vector<std::string> &lines);
	bool overflow() const { return overflow_; }
	void reset()
	{
		buf_.clear();
		overflow_ = false;
	}

private:
	std::string buf_;
	bool overflow_ = false;
};

// ---- estruturas ------------------------------------------------------------------------------

struct Caps {
	std::vector<std::string> video{"h264", "hevc"};
	std::vector<std::string> audio{"aac", "opus"};
	bool nack = true;
	bool fec = true;
	bool aead = true;
};

struct HelloMsg {
	int protocol_version = kProtocolVersion;
	std::string client_id;   // "obs-<uuid>"
	std::string client_name; // "OBS (PC)"
	Bytes nonce;             // 16 bytes (nonceR)
	Caps caps;
	int udp_port = 0;
	std::string auth_scheme = "link-token";
	Bytes proof; // HMAC-SHA256 (32 bytes); vazio = sem auth (a fonte vai recusar)
};

struct VideoParams {
	std::string codec; // "h264" | "hevc"
	int width = 0, height = 0, fps = 0, bitrate_kbps = 0;
	uint32_t ssrc = 0;
	int pt = 96;
	Bytes vps, sps, pps; // NAL sem start code (vps so HEVC)
	int orientation = 0;
};

struct AudioParams {
	std::string codec; // "aac" | "opus"
	int rate = 48000, channels = 2;
	uint32_t ssrc = 0;
	int pt = 97;
	Bytes config; // AudioSpecificConfig (AAC); opcional (Opus)
};

struct NetParams {
	int mtu = 1200; // maximo de bytes de payload RTP
	int latency_ms = 80;
	int fec_k = 0;          // tamanho de grupo do FEC quando ativo (0 = a fonte nao manda FEC); 0.2 item 1
	uint32_t fec_ssrc = 0;  // SSRC do fluxo FEC (so com fec_k > 0)
	int fec_pt = 98;
	bool nack = false;
	int feedback_port = 0;
	bool aead = false;
};

struct Welcome {
	int protocol_version = kProtocolVersion;
	uint32_t session_id = 0;
	std::string device_name;
	Bytes nonce; // nonceS (16 bytes)
	VideoParams video;
	bool has_audio = false;
	AudioParams audio;
	NetParams net;
	int keyframe_interval_ms = 2000;
	Bytes source_proof; // `auth.proof` opcional do WELCOME (HMAC-SHA256 de 32 bytes); vazio = ausente
};

struct Meta {
	int orientation = 0;
	std::string lens;
	int battery = -1;
	bool rec = false;
	int thermal = 0;
};

struct ErrorMsg {
	std::string code; // AUTH BUSY VERSION CODEC FORMAT INTERNAL RATE
	std::string message;
	std::vector<int> supported; // VERSION
};

struct Heartbeat {
	int64_t id = 0;
	int64_t ts = 0;
};

// Mapeamento NTP<->RTP enviado pela fonte a cada 1 s pelo controle (a spec nao define o formato). Aceitos:
//  - formato do app BDSM: {"type":"SR","ntpSec":<s desde 1900>,"ntpFrac":<fracao de 32 bits>,
//      "video":{"ssrc":..,"rtp":<ts RTP>,"packets":..,"octets":..},"audio":{...}}
//  - formato simples: {"type":"SR","ntpMs":<ms Unix>,"vrtp":<ts RTP de video>,"artp":<ts RTP de audio>}
struct SrMsg {
	int64_t ntp_ms = 0;
	bool has_video = false, has_audio = false;
	uint32_t vrtp = 0, artp = 0;
};

enum class MsgType {
	Hello,
	Welcome,
	Ready,
	Start,
	Stop,
	Bye,
	Error,
	Heartbeat,
	HeartbeatAck,
	Meta,
	Tally,
	Format,
	Sr,
};

struct ControlMessage {
	MsgType type = MsgType::Bye;
	Welcome welcome; // Welcome e Format (mesmos campos de video/audio)
	ErrorMsg error;
	Heartbeat heartbeat; // Heartbeat / HeartbeatAck
	Meta meta;
	SrMsg sr;
	int ready_udp_port = 0;
	std::string tally_state;
};

enum class ParseStatus {
	Ok,
	Ignored, // JSON valido, mas type desconhecido/ausente de algo que nao usamos: ignorar
	Invalid, // JSON malformado, grande demais ou campo fora dos limites
};

struct ParseResult {
	ParseStatus status = ParseStatus::Invalid;
	std::string error; // descricao (sem dados sensiveis) quando Invalid
};

// Interpreta UMA linha (sem '\n') vinda da fonte. `out` so e valido se status == Ok.
ParseResult parse_control_line(const std::string &line, ControlMessage &out);

// ---- serializacao (receptor -> fonte); todas devolvem a linha COM '\n' --------------------------

std::string build_hello(const HelloMsg &h);
std::string build_ready(int udp_port);
std::string build_heartbeat(int64_t id, int64_t ts);
std::string build_heartbeat_ack(int64_t id, int64_t ts);
std::string build_bye();
std::string build_tally(const std::string &state); // "PROGRAM" | "PREVIEW" | "OFF"
// Para testes/simuladores: serializa um WELCOME completo (como a fonte faria).
std::string build_welcome(const Welcome &w);

// Codec de video negociado -> enum interno
enum class VideoCodec { H264, Hevc, Unknown };
enum class AudioCodec { Aac, Opus, Unknown };
VideoCodec video_codec_from(const std::string &s);
AudioCodec audio_codec_from(const std::string &s);

} // namespace bdsm::bsp
