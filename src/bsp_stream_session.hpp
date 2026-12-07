// Sessao BSP de UMA fonte do OBS (lado Qt, thread da UI): controle TCP (QTcpSocket, como o
// link_connection), maquina de estados e heartbeat do core/, resolucao do celular (manual, mDNS ou
// ultimo IP), credencial do Link e a thread de midia (BspMediaWorker). NUNCA registra token, Kt ou chave.
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>
#include <optional>
#include <string>

#include "bsp_crypto.hpp"
#include "bsp_link.hpp"
#include "bsp_manager.hpp"
#include "bsp_media_worker.hpp"
#include "bsp_proto.hpp"
#include "bsp_session.hpp" // core/ (bdsm::bsp::SessionMachine, HeartbeatTracker)

class QTcpSocket;

namespace bdsm_qt {

class BspSession : public QObject {
	Q_OBJECT
public:
	BspSession(BspManager *mgr, IBspSink *sink, const BspConfig &cfg, QObject *parent = nullptr);
	~BspSession() override;

	void start();
	// Sincrono: para timers, fecha o socket TCP, para e junta a thread de midia. Idempotente.
	void shutdown();
	void applyConfig(const BspConfig &cfg);
	void reconnect(); // botao "Reconectar"

	const BspConfig &config() const { return cfg_; }
	BspLiveStatus status() const;
	// Texto localizado para a propriedade "Estado" e para o log.
	QString statusText() const;

private:
	// resolucao e conexao
	struct Resolved {
		std::string host;
		int port = bdsm::bsp::kDefaultControlPort;
		int link_port = 0;
		std::string name;
	};
	bool resolve(Resolved &out);
	void exec(const bdsm::bsp::SessionActions &acts);
	void openTcp();
	void closeTcp();
	void sendHello();
	bool sendLine(const std::string &line);
	void onReadyRead();
	void handle(const bdsm::bsp::ControlMessage &m);
	void handleWelcome(const bdsm::bsp::ControlMessage &m);
	void onTick();
	void fail(bdsm::bsp::SessionError e, const char *why);
	// Chamado depois de toda mudanca da maquina de estados: registra a troca e limpa a fonte no OBS
	// quando ela deixa de estar ao vivo (queda de TCP, BYE, ERROR, Reconectar agora, timeout).
	void noteStateChange();
	int64_t nowMs() const { return clock_.elapsed(); }
	void publish();

	BspManager *mgr_;
	IBspSink *sink_;
	BspConfig cfg_;
	bool started_ = false, shut_ = false;

	QElapsedTimer clock_;
	QTimer tick_, reconnect_timer_;
	bdsm::bsp::SessionMachine sm_;
	bdsm::bsp::HeartbeatTracker hb_;
	std::unique_ptr<bdsm::bsp::ICrypto> crypto_;

	QTcpSocket *sock_ = nullptr;
	bdsm::bsp::LineFramer framer_;
	std::unique_ptr<BspMediaWorker> worker_;
	int udp_port_ = 0;

	Resolved target_;
	bool have_target_ = false;
	bdsm::bsp::Bytes nonce_r_, kt_;
	std::string client_id_, client_name_;
	bdsm::bsp::Welcome welcome_;
	int64_t last_media_seen_ = -1;
	int64_t last_resolve_kick_ms_ = -100000;
	int battery_ = -1;
	WorkerSnapshot snap_;
	std::string last_state_log_;
	bool browser_ref_ = false;
	bdsm::bsp::SessionState notified_state_ = bdsm::bsp::SessionState::Idle;
	int last_pub_state_ = -1;
	int64_t last_pub_ms_ = -100000;
};

} // namespace bdsm_qt
