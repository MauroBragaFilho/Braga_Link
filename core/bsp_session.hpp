// BSP v2: maquina de estados da SESSAO do receptor (secoes 4, 9) e rastreador de heartbeat/RTT.
// Pura: o tempo entra por parametro (milissegundos de um relogio monotonico) e a maquina devolve
// ACOES para a camada Qt executar (conectar, enviar HELLO, agendar reconexao...).
//
// Estados: descobrindo -> conectando -> autenticando -> pronto -> recebendo -> sem sinal ->
// reconectando (recuo exponencial de 1 a 15 s, secao 9).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "util.hpp" // Backoff

namespace bdsm::bsp {

enum class SessionState {
	Idle,           // desligado (nenhuma tentativa)
	Discovering,    // procurando o celular (mDNS) / resolvendo o endereco
	Connecting,     // TCP de controle abrindo
	Authenticating, // HELLO enviado, aguardando o WELCOME
	Ready,          // WELCOME recebido e READY enviado; ainda sem midia
	Receiving,      // chegando video/audio
	NoSignal,       // sem midia ha mais de 2 s
	Reconnecting,   // aguardando o recuo para tentar de novo
};

enum class SessionError {
	None,
	NoCredentials, // celular nao pareado no dock
	Auth,          // ERROR AUTH (token recusado)
	Busy,
	Version,
	Codec,
	Format,
	Internal,
	Rate,
	Timeout,       // sem resposta (conexao, WELCOME)
	Network,       // TCP caiu / recusado
	Protocol,      // mensagem invalida
	HeartbeatLost, // 5 s sem HEARTBEAT_ACK
	SourceClosed,  // BYE da fonte
	NoMedia,       // controle ok, mas nenhum pacote de midia (firewall/UDP)
};

const char *state_name(SessionState s);   // "idle", "discovering"... (log; chaves de locale)
const char *error_name(SessionError e);
// ERROR {code} da fonte -> SessionError
SessionError error_from_code(const std::string &code);

struct SessionAction {
	enum class Type {
		ResolveEndpoint,  // descobrir/resolver o endereco da fonte
		ConnectTcp,
		SendHello,
		SendReady,
		StartMedia,       // liberar o recebimento UDP
		StopMedia,
		CloseTcp,
		ScheduleReconnect, // `arg` = atraso em ms
	};
	Type type;
	int64_t arg = 0;
};
using SessionActions = std::vector<SessionAction>;

struct SessionTimeouts {
	int64_t connect_ms = 5000;           // TCP
	int64_t auth_ms = 4000;              // HELLO -> WELCOME (a fonte tambem fecha em 4 s)
	int64_t first_media_ms = 5000;       // READY -> primeiro pacote
	int64_t no_signal_ms = 2000;         // secao 9: sem quadros por 2 s -> "sem sinal"
	int64_t reconnect_after_silence_ms = 8000; // sem sinal ha tanto tempo (e nao pausada): reconecta
};

class SessionMachine {
public:
	explicit SessionMachine(const SessionTimeouts &t = SessionTimeouts()) : to_(t), backoff_(1.0, 15.0, 2.0) {}

	SessionState state() const { return state_; }
	SessionError last_error() const { return error_; }
	bool paused() const { return paused_; }
	int64_t state_since_ms() const { return since_ms_; }
	// recuo (ms) do ultimo ScheduleReconnect
	int64_t last_reconnect_delay_ms() const { return last_delay_ms_; }
	bool active() const { return state_ != SessionState::Idle; }

	// Liga. `endpoint_known`: ja se sabe o endereco (manual ou no cache do mDNS).
	SessionActions start(bool endpoint_known, int64_t now_ms);
	SessionActions stop();
	// Botao "Reconectar": tenta agora, zerando o recuo.
	SessionActions reconnect_now(bool endpoint_known, int64_t now_ms);

	SessionActions on_endpoint_resolved(int64_t now_ms);
	SessionActions on_tcp_connected(int64_t now_ms);
	SessionActions on_tcp_closed(int64_t now_ms);            // caiu depois de conectar (ou falhou ao conectar)
	SessionActions on_welcome(int64_t now_ms);                // WELCOME valido
	SessionActions fail(SessionError e, int64_t now_ms);      // erro (ERROR da fonte, WELCOME invalido, timeouts...)
	SessionActions on_bye(int64_t now_ms) { return fail(SessionError::SourceClosed, now_ms); }
	SessionActions on_heartbeat_lost(int64_t now_ms) { return fail(SessionError::HeartbeatLost, now_ms); }
	SessionActions on_media(int64_t now_ms);                  // chegou midia valida
	void on_pause(bool paused) { paused_ = paused; }          // STOP / START da fonte
	// Quando o recuo vence: tenta de novo.
	SessionActions on_reconnect_due(bool endpoint_known, int64_t now_ms);
	// Chamar ~4 vezes por segundo.
	SessionActions tick(int64_t now_ms);

private:
	void enter(SessionState s, int64_t now_ms)
	{
		state_ = s;
		since_ms_ = now_ms;
	}
	SessionActions begin_connect(bool endpoint_known, int64_t now_ms);

	SessionTimeouts to_;
	Backoff backoff_;
	SessionState state_ = SessionState::Idle;
	SessionError error_ = SessionError::None;
	bool paused_ = false;
	int64_t since_ms_ = 0;
	int64_t last_media_ms_ = -1;
	int64_t silence_since_ms_ = 0;
	int64_t last_delay_ms_ = 0;
};

// Heartbeat de 1 por segundo; queda apos 5 s sem ACK; RTT = tempo ate o ACK (secao 4.1).
class HeartbeatTracker {
public:
	explicit HeartbeatTracker(int64_t interval_ms = 1000, int64_t timeout_ms = 5000)
		: interval_(interval_ms), timeout_(timeout_ms)
	{
	}
	void start(int64_t now_ms);
	// E hora de enviar? Em caso positivo preenche id/ts (ts = `now_ms` do relogio local).
	bool due(int64_t now_ms, int64_t &id, int64_t &ts_ms);
	// ACK recebido: devolve true se casou com um envio pendente (e atualiza o RTT).
	bool on_ack(int64_t id, int64_t now_ms);
	bool dead(int64_t now_ms) const { return started_ && now_ms - last_ack_ms_ > timeout_; }
	double rtt_ms() const { return rtt_ms_; }      // ultimo RTT
	double srtt_ms() const { return srtt_ms_; }    // suavizado (1/8)
	bool has_rtt() const { return have_rtt_; }

private:
	int64_t interval_, timeout_;
	bool started_ = false;
	int64_t next_send_ms_ = 0, last_ack_ms_ = 0, next_id_ = 1;
	std::map<int64_t, int64_t> pending_; // id -> instante do envio
	bool have_rtt_ = false;
	double rtt_ms_ = 0, srtt_ms_ = 0;
};

} // namespace bdsm::bsp
