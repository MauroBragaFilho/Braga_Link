// Thread de MIDIA do BSP: recebe os datagramas UDP (QUdpSocket criado e usado SO nesta thread, com
// waitForReadyRead: nao depende do loop de eventos da UI), roda o ReceiverPipeline (core/), decodifica
// com libavcodec (bsp_decoder) e entrega quadros/audio ao `IBspSink` no instante de reproducao. Tambem
// envia os pacotes de retorno (NACK, PLI e REPORT de 250 ms) pelo mesmo socket.
//
// REGRAS DE THREAD
//  - Esta thread NUNCA espera pela UI (nenhum BlockingQueuedConnection, nenhum mutex da UI).
//  - A UI fala com ela por metodos thread-safe (configure/applyFormat/applySr/...) e le o estado por
//    snapshot(); nao ha sinais por pacote.
//  - Quem destroi a thread (BspSession) chama requestStop() e wait() antes de liberar o sink.
#pragma once

#include <QHostAddress>
#include <QMutex>
#include <QThread>
#include <QWaitCondition>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "bsp_decoder.hpp"
#include "bsp_pipeline.hpp"

namespace bdsm_qt {

// Destino dos quadros decodificados (implementado pela fonte do OBS). Chamado na thread de midia.
class IBspSink {
public:
	virtual ~IBspSink() = default;
	virtual void on_video(const VideoFrameView &v) = 0;
	virtual void on_audio(const AudioFrameView &a) = 0;
	// "Sem sinal": a fonte deve parar de mostrar o ultimo quadro. Chamado na thread da UI (troca de
	// estado da sessao) E na thread de midia (ao parar a midia); a implementacao precisa ser thread-safe.
	virtual void on_no_signal() {}
};

struct WorkerConfig {
	bdsm::bsp::PipelineConfig pipeline; // WELCOME + nonce + Kt + preset
	QHostAddress source;                // IP do celular (retorno + filtro do remetente sem AEAD)
	int feedback_port = 0;              // 0 = sem retorno
};

struct WorkerSnapshot {
	bool configured = false;
	bool bound = false;
	int64_t last_media_steady_ns = -1; // relogio steady do ultimo datagrama valido (-1 = nenhum)
	int64_t taken_at_steady_ns = 0;
	bdsm::bsp::PipelineStats stats;
	int width = 0, height = 0;
	uint64_t decoded_frames = 0, decode_errors = 0, audio_frames = 0;
	std::string video_error, audio_error; // vazios se tudo bem
	uint64_t plis_sent = 0;
	uint64_t nacks_sent = 0; // datagramas NACK
};

class BspMediaWorker : public QThread {
public:
	explicit BspMediaWorker(IBspSink *sink, QObject *parent = nullptr);
	~BspMediaWorker() override;

	// Inicia a thread e espera (ate `timeout_ms`) o socket UDP estar ligado. Devolve a porta local ou 0.
	int startAndBind(int timeout_ms = 1500);
	void requestStop();

	// Thread-safe:
	void configure(const WorkerConfig &cfg);           // depois do WELCOME
	void applyFormat(const bdsm::bsp::Welcome &w);     // FORMAT
	void applySr(const bdsm::bsp::SrMsg &sr);          // SR do controle
	void setPreset(bdsm::bsp::LatencyPreset p);
	void setRtt(double ms) { rtt_ms_.store(ms); }      // RTT suavizado do heartbeat (prazo do NACK)
	void unconfigure();                                 // volta a ignorar pacotes (reconexao)
	WorkerSnapshot snapshot() const;

	static int64_t steady_ns();

protected:
	void run() override;

private:
	struct Run; // estado local da thread
	void publish(const WorkerSnapshot &s);

	IBspSink *sink_;
	std::atomic<bool> stop_{false};
	std::atomic<double> rtt_ms_{0.0};

	mutable QMutex mu_;
	QWaitCondition bound_cv_;
	bool bound_ = false;
	int port_ = 0;
	bool have_cfg_ = false, have_format_ = false, have_unconfigure_ = false, have_preset_ = false;
	// Limpar a fonte na thread de midia: posto pelo unconfigure() e NAO apagado pelo configure() seguinte
	// (uma reconexao rapida pode chegar antes de o laco rodar).
	bool clear_sink_ = false;
	WorkerConfig cfg_;
	bdsm::bsp::Welcome format_;
	bdsm::bsp::LatencyPreset preset_ = bdsm::bsp::LatencyPreset::Balanced;
	std::vector<bdsm::bsp::SrMsg> sr_queue_;
	WorkerSnapshot snap_;
};

} // namespace bdsm_qt
