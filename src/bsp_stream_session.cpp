#include "bsp_stream_session.hpp"

#include <algorithm>

#include <QAbstractSocket>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QTcpSocket>

#include "device_manager.hpp"

namespace bdsm_qt {

using namespace bdsm::bsp;
using Act = SessionAction::Type;

BspSession::BspSession(BspManager *mgr, IBspSink *sink, const BspConfig &cfg, QObject *parent)
	: QObject(parent), mgr_(mgr), sink_(sink), cfg_(cfg), crypto_(make_default_crypto())
{
	clock_.start();
	tick_.setInterval(250);
	reconnect_timer_.setSingleShot(true);
	connect(&tick_, &QTimer::timeout, this, [this] { onTick(); });
	connect(&reconnect_timer_, &QTimer::timeout, this, [this] {
		Resolved r;
		exec(sm_.on_reconnect_due(resolve(r), nowMs()));
	});
}

BspSession::~BspSession() { shutdown(); }

// ------------------------------------------------------------------------------ ciclo de vida
void BspSession::start()
{
	if (started_ || shut_)
		return;
	started_ = true;
	mgr_->browser()->acquire();
	browser_ref_ = true;
	tick_.start();
	Resolved r;
	exec(sm_.start(resolve(r), nowMs()));
	publish();
}

void BspSession::shutdown()
{
	if (shut_)
		return;
	shut_ = true;
	tick_.stop();
	reconnect_timer_.stop();
	if (sock_ && sock_->state() == QAbstractSocket::ConnectedState) {
		sendLine(build_bye()); // despede-se: a fonte para de enviar na hora
		sock_->flush();
		sock_->waitForBytesWritten(100);
	}
	closeTcp();
	if (worker_) {
		worker_->requestStop();
		worker_->wait(); // junta a thread de midia (ela nunca espera pela UI)
		worker_.reset();
	}
	sm_.stop();
	if (browser_ref_ && mgr_) {
		mgr_->browser()->release();
		browser_ref_ = false;
	}
	snap_ = WorkerSnapshot();
}

void BspSession::applyConfig(const BspConfig &cfg)
{
	if (shut_)
		return;
	bool target_changed = !cfg_.same_target(cfg);
	bool preset_changed = cfg_.preset != cfg.preset;
	cfg_ = cfg;
	if (preset_changed && worker_)
		worker_->setPreset(preset_from_int(cfg_.preset));
	if (target_changed && started_) {
		have_target_ = false;
		Resolved r;
		exec(sm_.reconnect_now(resolve(r), nowMs()));
	}
	publish();
}

void BspSession::reconnect()
{
	if (shut_)
		return;
	if (!started_) {
		start();
		return;
	}
	have_target_ = false;
	mgr_->browser()->kick();
	Resolved r;
	exec(sm_.reconnect_now(resolve(r), nowMs()));
	publish();
}

// ------------------------------------------------------------------------------ resolucao
bool BspSession::resolve(Resolved &out)
{
	Resolved r;
	if (!cfg_.manual.empty()) {
		bdsm::Endpoint ep;
		if (!parse_bsp_endpoint(cfg_.manual, ep))
			return false;
		r.host = ep.host;
		r.port = ep.port;
		r.name = cfg_.device_name;
	} else if (!cfg_.device_name.empty() || !cfg_.last_host.empty()) {
		// 1) anuncio mDNS pelo nome (segue o celular quando o IP muda); 2) anuncio no ultimo IP conhecido
		// (nome anunciado diferente do gravado, ex.: renomeado no NDI; pega a porta real); 3) ultimo IP
		// na porta padrao, sem anuncio visto ainda. Fonte criada pelo dock sem nome conhecido: so 2 e 3.
		std::optional<BspEndpoint> e;
		if (!cfg_.device_name.empty())
			e = mgr_->browser()->findByName(cfg_.device_name, cfg_.last_host);
		if (!e)
			e = mgr_->browser()->findByHost(cfg_.last_host);
		if (e) {
			r.host = e->host;
			r.port = e->port;
			r.link_port = e->link_port;
			r.name = e->name;
		} else if (!cfg_.last_host.empty()) {
			r.host = cfg_.last_host;
			r.port = kDefaultControlPort;
			r.name = cfg_.device_name;
		} else {
			return false;
		}
	} else {
		return false;
	}
	out = r;
	target_ = r;
	have_target_ = true;
	return true;
}

// ------------------------------------------------------------------------------ acoes
void BspSession::exec(const SessionActions &acts)
{
	for (const auto &a : acts) {
		switch (a.type) {
		case Act::ResolveEndpoint:
			mgr_->browser()->kick();
			last_resolve_kick_ms_ = nowMs();
			break;
		case Act::ConnectTcp:
			openTcp();
			break;
		case Act::SendHello:
			sendHello();
			break;
		case Act::SendReady:
			sendLine(build_ready(udp_port_));
			break;
		case Act::StartMedia:
			break; // o worker ja foi configurado no WELCOME
		case Act::StopMedia:
			if (worker_)
				worker_->unconfigure();
			break;
		case Act::CloseTcp:
			closeTcp();
			break;
		case Act::ScheduleReconnect:
			reconnect_timer_.start((int)a.arg);
			break;
		}
	}
	// Depois das acoes. O StopMedia so PEDE ao worker para parar (assincrono): um quadro que ja estava
	// saindo pode aparecer depois desta limpeza, por isso o worker limpa de novo ao processar o pedido.
	noteStateChange();
	publish();
}

void BspSession::noteStateChange()
{
	if (shut_)
		return; // a fonte esta sendo destruida
	const SessionState st = sm_.state();
	if (st == notified_state_)
		return;
	const SessionState before = notified_state_;
	notified_state_ = st;
	auto live = [](SessionState s) { return s == SessionState::Ready || s == SessionState::Receiving; };
	// Qualquer saida de Ready/Receiving (inclusive fora do tick: TCP fechado, BYE, ERROR, "Reconectar
	// agora") limpa a fonte; antes so o tick limpava e o ultimo quadro ficava congelado.
	if (live(before) && !live(st) && sink_)
		sink_->on_no_signal();
	bsp_log(QStringLiteral("BSP '%1': estado: %2")
			.arg(QString::fromStdString(cfg_.device_name), QString::fromUtf8(state_name(st))));
}

void BspSession::fail(SessionError e, const char *why)
{
	bsp_log(QStringLiteral("BSP '%1': %2 (%3)")
			.arg(QString::fromStdString(cfg_.device_name), QString::fromUtf8(why), QString::fromUtf8(error_name(e))));
	exec(sm_.fail(e, nowMs()));
}

void BspSession::openTcp()
{
	closeTcp();
	Resolved r;
	if (!resolve(r)) {
		fail(SessionError::Timeout, "celular nao encontrado na rede");
		return;
	}
	// credencial do Link (token pareado, protegido por DPAPI no plugin); so o Kt fica em memoria
	if (!mgr_->devices()) { // fonte criada ao carregar a colecao, antes de o dock/gerenciador subir
		fail(SessionError::Timeout, "aguardando o gerenciador de dispositivos do Link");
		return;
	}
	std::optional<BspCredentials> cred =
		mgr_->devices()->bspCredentials(r.host, r.link_port, cfg_.device_name, cfg_.link_key);
	if (!cred) {
		fail(SessionError::NoCredentials, "celular nao pareado no dock BDSM Link");
		return;
	}
	kt_ = derive_kt(*crypto_, cred->token);
	std::fill(cred->token.begin(), cred->token.end(), '\0');
	client_id_ = cred->client_id;
	client_name_ = cred->client_name;

	if (!worker_) {
		worker_ = std::make_unique<BspMediaWorker>(sink_);
		udp_port_ = worker_->startAndBind();
		if (udp_port_ <= 0) {
			worker_.reset();
			fail(SessionError::Internal, "nao foi possivel abrir a porta UDP de midia");
			return;
		}
		worker_->setPreset(preset_from_int(cfg_.preset));
	}

	framer_.reset();
	sock_ = new QTcpSocket(this);
	sock_->setProxy(QNetworkProxy::NoProxy); // celular na LAN: nunca por proxy
	sock_->setSocketOption(QAbstractSocket::LowDelayOption, 1);
	connect(sock_, &QTcpSocket::connected, this, [this] { exec(sm_.on_tcp_connected(nowMs())); });
	connect(sock_, &QTcpSocket::readyRead, this, [this] { onReadyRead(); });
	connect(sock_, &QAbstractSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
		if (sock_ && sm_.state() != SessionState::Reconnecting) {
			bsp_log(QStringLiteral("BSP '%1': erro de conexao: %2")
					.arg(QString::fromStdString(cfg_.device_name), sock_->errorString()));
			exec(sm_.on_tcp_closed(nowMs()));
		}
	});
	connect(sock_, &QTcpSocket::disconnected, this, [this] {
		if (sock_ && sm_.state() != SessionState::Reconnecting && sm_.state() != SessionState::Idle)
			exec(sm_.on_tcp_closed(nowMs()));
	});
	bsp_log(QStringLiteral("BSP '%1': conectando ao controle (porta %2)")
			.arg(QString::fromStdString(cfg_.device_name)).arg(r.port));
	sock_->connectToHost(QString::fromStdString(r.host), (quint16)r.port);
}

void BspSession::closeTcp()
{
	if (!sock_)
		return;
	QTcpSocket *s = sock_;
	sock_ = nullptr;
	s->disconnect(this); // nenhum sinal chega mais (evita reconexao em cascata)
	s->abort();
	s->deleteLater();
	framer_.reset();
}

bool BspSession::sendLine(const std::string &line)
{
	if (!sock_ || sock_->state() != QAbstractSocket::ConnectedState)
		return false;
	return sock_->write(line.data(), (qint64)line.size()) == (qint64)line.size();
}

void BspSession::sendHello()
{
	HelloMsg h;
	h.client_id = client_id_;
	h.client_name = client_name_;
	h.nonce.assign(kNonceLen, 0);
	crypto_->random_bytes(h.nonce.data(), h.nonce.size());
	nonce_r_ = h.nonce;
	h.udp_port = udp_port_;
	h.caps.video = {"h264", "hevc"};
	h.caps.audio = {"aac", "opus"};
	h.caps.nack = true; // Fase 2: NACK por prazo e FEC XOR (PT 98) no receptor
	h.caps.fec = true;
	h.caps.aead = true;
	h.proof = hello_proof(*crypto_, kt_, nonce_r_);
	if (!sendLine(build_hello(h)))
		exec(sm_.on_tcp_closed(nowMs()));
}

// ------------------------------------------------------------------------------ recepcao
void BspSession::onReadyRead()
{
	if (!sock_)
		return;
	QByteArray d = sock_->readAll();
	std::vector<std::string> lines;
	framer_.feed(d.constData(), (size_t)d.size(), lines);
	if (framer_.overflow()) {
		fail(SessionError::Protocol, "linha de controle acima de 8 KiB");
		return;
	}
	for (const auto &l : lines) {
		if (!sock_ || shut_)
			return; // um handler pode ter derrubado a conexao
		ControlMessage m;
		ParseResult pr = parse_control_line(l, m);
		if (pr.status == ParseStatus::Ignored)
			continue;
		if (pr.status == ParseStatus::Invalid) {
			fail(SessionError::Protocol, pr.error.c_str());
			return;
		}
		handle(m);
	}
}

void BspSession::handle(const ControlMessage &m)
{
	const int64_t now = nowMs();
	const SessionState st = sm_.state();
	switch (m.type) {
	case MsgType::Error: {
		SessionError e = error_from_code(m.error.code);
		bsp_log(QStringLiteral("BSP '%1': a fonte respondeu ERROR %2")
				.arg(QString::fromStdString(cfg_.device_name), QString::fromStdString(m.error.code)));
		exec(sm_.fail(e, now));
		return;
	}
	case MsgType::Welcome:
		if (st == SessionState::Authenticating)
			handleWelcome(m);
		return;
	case MsgType::Heartbeat:
		if (st == SessionState::Ready || st == SessionState::Receiving || st == SessionState::NoSignal)
			sendLine(build_heartbeat_ack(m.heartbeat.id, m.heartbeat.ts));
		return;
	case MsgType::HeartbeatAck:
		hb_.on_ack(m.heartbeat.id, now);
		if (worker_ && hb_.has_rtt())
			worker_->setRtt(hb_.srtt_ms());
		return;
	case MsgType::Bye:
		exec(sm_.on_bye(now));
		return;
	default:
		break;
	}
	// as demais so valem com a sessao estabelecida
	if (st != SessionState::Ready && st != SessionState::Receiving && st != SessionState::NoSignal)
		return;
	switch (m.type) {
	case MsgType::Sr:
		if (worker_)
			worker_->applySr(m.sr);
		break;
	case MsgType::Format:
		if (worker_) {
			welcome_.video = m.welcome.video;
			welcome_.has_audio = m.welcome.has_audio;
			welcome_.audio = m.welcome.audio;
			worker_->applyFormat(m.welcome);
		}
		break;
	case MsgType::Meta:
		battery_ = m.meta.battery;
		break;
	case MsgType::Stop:
		sm_.on_pause(true);
		break;
	case MsgType::Start:
		sm_.on_pause(false);
		break;
	default:
		break;
	}
}

void BspSession::handleWelcome(const ControlMessage &m)
{
	const Welcome &w = m.welcome;
	if (!ffmpeg_available()) {
		fail(SessionError::Codec, "plugin compilado sem FFmpeg: nao ha decodificador");
		return;
	}
	if (w.net.aead && kt_.empty()) {
		fail(SessionError::Auth, "AEAD exigido, mas sem credencial");
		return;
	}
	// Prova da FONTE (extensao opcional do app: auth.proof): confirma que quem respondeu conhece o Kt.
	if (!w.source_proof.empty()) {
		Bytes expect = welcome_proof(*crypto_, kt_, nonce_r_, w.nonce);
		if (!constant_time_equal(expect, w.source_proof)) {
			fail(SessionError::Auth, "prova da fonte invalida (ela nao conhece o token)");
			return;
		}
	} else {
		bsp_log(QStringLiteral("BSP '%1': a fonte nao enviou a prova mutua (auth.proof, opcional)")
				.arg(QString::fromStdString(cfg_.device_name)));
	}
	if (!w.net.aead)
		bsp_log(QStringLiteral("BSP '%1': AVISO: a fonte desligou a criptografia (aead=false); a midia trafega em claro")
				.arg(QString::fromStdString(cfg_.device_name)));
	WorkerConfig wc;
	wc.pipeline.welcome = w;
	wc.pipeline.nonce_r = nonce_r_;
	wc.pipeline.kt = w.net.aead ? kt_ : Bytes();
	wc.pipeline.preset = preset_from_int(cfg_.preset);
	wc.source = QHostAddress(QString::fromStdString(target_.host));
	wc.feedback_port = w.net.feedback_port;
	if (!worker_) {
		fail(SessionError::Internal, "sem thread de midia");
		return;
	}
	worker_->configure(wc);
	welcome_ = w;
	last_media_seen_ = -1;
	battery_ = -1;
	bsp_log(QStringLiteral("BSP '%1': sessao aberta: %2 %3x%4@%5, audio %6, latencia %7 ms, criptografia %8")
			.arg(QString::fromStdString(cfg_.device_name), QString::fromStdString(w.video.codec))
			.arg(w.video.width)
			.arg(w.video.height)
			.arg(w.video.fps)
			.arg(w.has_audio ? QString::fromStdString(w.audio.codec) : QStringLiteral("nao"))
			.arg(w.net.latency_ms)
			.arg(w.net.aead ? QStringLiteral("AES-128-GCM") : QStringLiteral("DESLIGADA")));
	hb_.start(nowMs());
	exec(sm_.on_welcome(nowMs())); // READY
}

// ------------------------------------------------------------------------------ tick
void BspSession::onTick()
{
	if (shut_)
		return;
	const int64_t now = nowMs();
	exec(sm_.tick(now));
	switch (sm_.state()) {
	case SessionState::Discovering: {
		Resolved r;
		if (resolve(r))
			exec(sm_.on_endpoint_resolved(now));
		else if (now - last_resolve_kick_ms_ > 5000) {
			mgr_->browser()->kick();
			last_resolve_kick_ms_ = now;
		}
		break;
	}
	case SessionState::Ready:
	case SessionState::Receiving:
	case SessionState::NoSignal: {
		int64_t id, ts;
		if (hb_.due(now, id, ts))
			sendLine(build_heartbeat(id, ts));
		if (hb_.dead(now)) {
			fail(SessionError::HeartbeatLost, "5 s sem HEARTBEAT_ACK");
			break;
		}
		if (worker_) {
			snap_ = worker_->snapshot();
			if (snap_.last_media_steady_ns >= 0 && snap_.last_media_steady_ns != last_media_seen_) {
				last_media_seen_ = snap_.last_media_steady_ns;
				// o snapshot sai a 4 Hz: so conta como midia "agora" se for recente
				int64_t age_ms = (BspMediaWorker::steady_ns() - snap_.last_media_steady_ns) / 1000000;
				if (age_ms < 1500)
					exec(sm_.on_media(now));
			}
			if (!snap_.video_error.empty() && sm_.state() != SessionState::Idle && last_state_log_ != snap_.video_error) {
				last_state_log_ = snap_.video_error;
				bsp_log(QStringLiteral("BSP '%1': erro de video: %2")
						.arg(QString::fromStdString(cfg_.device_name), QString::fromStdString(snap_.video_error)));
			}
		}
		break;
	}
	default:
		break;
	}
	publish(); // as trocas de estado do tick passam pelo exec() -> noteStateChange()
}

// Avisa o dock, no maximo 1x por segundo (ou na hora, quando o estado muda).
void BspSession::publish()
{
	const int64_t now = nowMs();
	const int st = (int)sm_.state();
	if (st == last_pub_state_ && now - last_pub_ms_ < 1000)
		return;
	last_pub_state_ = st;
	last_pub_ms_ = now;
	mgr_->notifyChanged();
}

// ------------------------------------------------------------------------------ estado
BspLiveStatus BspSession::status() const
{
	BspLiveStatus s;
	s.state = sm_.state();
	s.error = sm_.last_error();
	s.device_name = cfg_.device_name;
	s.host = have_target_ ? target_.host : (cfg_.manual.empty() ? cfg_.last_host : std::string());
	if (!cfg_.manual.empty()) {
		bdsm::Endpoint ep;
		if (parse_bsp_endpoint(cfg_.manual, ep))
			s.host = ep.host;
	}
	s.has_rtt = hb_.has_rtt();
	s.rtt_ms = hb_.srtt_ms();
	s.paused = sm_.paused();
	s.battery = battery_;
	s.aead = snap_.stats.aead;
	if (snap_.configured) {
		s.loss_pct = snap_.stats.loss_pct;
		s.kbps = snap_.stats.kbps;
		s.fps = snap_.stats.fps;
		s.width = snap_.width;
		s.height = snap_.height;
		s.delay_ms = snap_.stats.delay_ms;
	}
	if (reconnect_timer_.isActive())
		s.reconnect_in_ms = std::max(0, reconnect_timer_.remainingTime());
	return s;
}

QString BspSession::statusText() const
{
	BspLiveStatus s = status();
	auto err_text = [&]() -> QString {
		switch (s.error) {
		case SessionError::NoCredentials:
			return bsp_text("BspSource.Err.NoCredentials");
		case SessionError::Auth:
			return bsp_text("BspSource.Err.Auth");
		case SessionError::Busy:
			return bsp_text("BspSource.Err.Busy");
		case SessionError::Version:
			return bsp_text("BspSource.Err.Version");
		case SessionError::Codec:
			return bsp_text("BspSource.Err.Codec");
		case SessionError::Format:
			return bsp_text("BspSource.Err.Format");
		case SessionError::Timeout:
			return bsp_text("BspSource.Err.Timeout");
		case SessionError::Network:
			return bsp_text("BspSource.Err.Network");
		case SessionError::HeartbeatLost:
			return bsp_text("BspSource.Err.HeartbeatLost");
		case SessionError::SourceClosed:
			return bsp_text("BspSource.Err.SourceClosed");
		case SessionError::NoMedia:
			return bsp_text("BspSource.Err.NoMedia");
		case SessionError::Rate:
		case SessionError::Internal:
		case SessionError::Protocol:
			return bsp_text("BspSource.Err.Protocol");
		case SessionError::None:
		default:
			return QString();
		}
	};
	switch (s.state) {
	case SessionState::Idle:
		return bsp_text("BspSource.State.Idle");
	case SessionState::Discovering:
		return bsp_text("BspSource.State.Discovering");
	case SessionState::Connecting:
		return bsp_text("BspSource.State.Connecting");
	case SessionState::Authenticating:
		return bsp_text("BspSource.State.Authenticating");
	case SessionState::Ready:
		return bsp_text("BspSource.State.Ready");
	case SessionState::Receiving: {
		QString t = bsp_text("BspSource.State.Receiving")
				    .arg(s.width)
				    .arg(s.height)
				    .arg(s.fps)
				    .arg(s.kbps / 1000.0, 0, 'f', 1)
				    .arg(s.loss_pct, 0, 'f', 1);
		if (s.has_rtt)
			t += QStringLiteral(" | RTT %1 ms").arg(s.rtt_ms, 0, 'f', 0);
		if (!s.aead && snap_.configured)
			t += QStringLiteral(" | ") + bsp_text("BspSource.State.NoEncryption");
		return t;
	}
	case SessionState::NoSignal:
		return s.paused ? bsp_text("BspSource.State.Paused") : bsp_text("BspSource.State.NoSignal");
	case SessionState::Reconnecting: {
		QString e = err_text();
		QString t = bsp_text("BspSource.State.Reconnecting").arg((int)((s.reconnect_in_ms + 999) / 1000));
		return e.isEmpty() ? t : e + QStringLiteral(" - ") + t;
	}
	}
	return QString();
}

} // namespace bdsm_qt
