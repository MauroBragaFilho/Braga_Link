#include "bsp_media_worker.hpp"

#include <algorithm>
#include <chrono>

#include <QByteArray>
#include <QUdpSocket>
#include <QVariant>

#include "bsp_feedback.hpp"

namespace bdsm_qt {

using namespace bdsm::bsp;

int64_t BspMediaWorker::steady_ns()
{
	return (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

BspMediaWorker::BspMediaWorker(IBspSink *sink, QObject *parent) : QThread(parent), sink_(sink) {}

BspMediaWorker::~BspMediaWorker()
{
	requestStop();
	wait();
}

int BspMediaWorker::startAndBind(int timeout_ms)
{
	stop_ = false;
	{
		QMutexLocker l(&mu_);
		bound_ = false;
		port_ = 0;
	}
	start(QThread::HighPriority);
	QMutexLocker l(&mu_);
	if (!bound_)
		bound_cv_.wait(&mu_, (unsigned long)timeout_ms);
	return bound_ ? port_ : 0;
}

void BspMediaWorker::requestStop() { stop_ = true; }

void BspMediaWorker::configure(const WorkerConfig &cfg)
{
	QMutexLocker l(&mu_);
	cfg_ = cfg;
	preset_ = cfg.pipeline.preset;
	have_cfg_ = true;
	have_unconfigure_ = false;
}

void BspMediaWorker::applyFormat(const Welcome &w)
{
	QMutexLocker l(&mu_);
	format_ = w;
	have_format_ = true;
}

void BspMediaWorker::applySr(const SrMsg &sr)
{
	QMutexLocker l(&mu_);
	if (sr_queue_.size() < 16)
		sr_queue_.push_back(sr);
}

void BspMediaWorker::setPreset(LatencyPreset p)
{
	QMutexLocker l(&mu_);
	preset_ = p;
	have_preset_ = true;
}

void BspMediaWorker::unconfigure()
{
	QMutexLocker l(&mu_);
	have_unconfigure_ = true;
	have_cfg_ = false;
	clear_sink_ = true;
}

WorkerSnapshot BspMediaWorker::snapshot() const
{
	QMutexLocker l(&mu_);
	return snap_;
}

void BspMediaWorker::publish(const WorkerSnapshot &s)
{
	QMutexLocker l(&mu_);
	snap_ = s;
}

// Estado local da thread (pipeline + decodificadores + contadores).
struct BspMediaWorker::Run {
	std::unique_ptr<ICrypto> crypto = make_default_crypto();
	std::unique_ptr<ReceiverPipeline> pl;
	VideoDecoder vdec;
	AudioDecoder adec;
	WorkerConfig cfg;
	QHostAddress source;
	int feedback_port = 0;
	bool aead = false;
	int video_fail_streak = 0;
	int width = 0, height = 0;
	uint64_t audio_frames = 0, plis = 0, nacks = 0;
	std::vector<FbNack> nack_out;
	std::string video_error, audio_error;
	int64_t last_publish_ns = 0;

	bool open_decoders(const Welcome &w)
	{
		vdec.close();
		adec.close();
		video_error.clear();
		audio_error.clear();
		bool ok = true;
		NalCodec nc = video_codec_from(w.video.codec) == VideoCodec::Hevc ? NalCodec::Hevc : NalCodec::H264;
		if (!vdec.open(nc)) {
			video_error = vdec.error();
			ok = false;
		}
		if (w.has_audio) {
			AudioCodec ac = audio_codec_from(w.audio.codec);
			Bytes cfgb = w.audio.config;
			if (ac == AudioCodec::Aac && cfgb.empty())
				cfgb = make_audio_specific_config(2, w.audio.rate, w.audio.channels);
			if (!adec.open(ac, w.audio.rate, w.audio.channels, cfgb))
				audio_error = adec.error(); // video segue sem audio
		}
		return ok;
	}
};

void BspMediaWorker::run()
{
	QUdpSocket sock;
	bool ok = sock.bind(QHostAddress::AnyIPv4, 0);
	if (ok)
		sock.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, QVariant(4 * 1024 * 1024));
	{
		QMutexLocker l(&mu_);
		bound_ = ok;
		port_ = ok ? (int)sock.localPort() : 0;
		bound_cv_.wakeAll();
	}
	if (!ok)
		return;

	Run r;
	std::vector<TimedVideo> vout;
	std::vector<TimedAudio> aout;
	QByteArray buf(2048, 0);

	while (!stop_.load()) {
		// ---- comandos vindos da UI
		bool clear_sink = false;
		{
			QMutexLocker l(&mu_);
			if (have_unconfigure_) {
				have_unconfigure_ = false;
				r.pl.reset();
				r.vdec.close();
				r.adec.close();
			}
			// A UI ja limpou a fonte, mas um quadro do jitter buffer pode ter saido depois disso nesta
			// thread (o unconfigure e assincrono). Limpa de novo aqui, antes de qualquer quadro do
			// pipeline novo (que, se houver, e criado logo abaixo) e fora do lock (o sink chama o OBS).
			if (clear_sink_) {
				clear_sink_ = false;
				clear_sink = true;
			}
			if (have_cfg_) {
				have_cfg_ = false;
				r.cfg = cfg_;
				r.source = cfg_.source;
				r.feedback_port = cfg_.feedback_port;
				r.aead = cfg_.pipeline.welcome.net.aead;
				r.pl = std::make_unique<ReceiverPipeline>(*r.crypto, cfg_.pipeline);
				if (!r.pl->ok()) {
					r.video_error = r.pl->error();
					r.pl.reset();
				} else {
					r.open_decoders(cfg_.pipeline.welcome);
				}
			}
			if (have_format_ && r.pl) {
				have_format_ = false;
				r.pl->reconfigure(format_);
				r.cfg.pipeline.welcome.video = format_.video;
				r.cfg.pipeline.welcome.has_audio = format_.has_audio;
				r.cfg.pipeline.welcome.audio = format_.audio;
				r.open_decoders(r.cfg.pipeline.welcome);
			} else {
				have_format_ = false;
			}
			if (have_preset_) {
				have_preset_ = false;
				if (r.pl)
					r.pl->set_preset(preset_);
			}
			if (r.pl)
				for (const auto &sr : sr_queue_)
					r.pl->on_sr(sr);
			sr_queue_.clear();
		}
		if (clear_sink && sink_)
			sink_->on_no_signal();

		// ---- espera por datagramas ate o proximo instante util
		int64_t now = steady_ns();
		int wait_ms = 20;
		if (r.pl) {
			int64_t nw = r.pl->next_wakeup_ns();
			if (nw >= 0)
				wait_ms = (int)std::clamp<int64_t>((nw - now) / 1000000, 0, 20);
		}
		if (sock.hasPendingDatagrams() || sock.waitForReadyRead(wait_ms)) {
			int budget = 512; // nao monopoliza: processa no maximo 512 datagramas por volta
			while (budget-- > 0 && sock.hasPendingDatagrams()) {
				QHostAddress from;
				quint16 fport = 0;
				qint64 n = sock.readDatagram(buf.data(), buf.size(), &from, &fport);
				if (n <= 0)
					continue;
				now = steady_ns();
				if (!r.pl)
					continue;
				// sem AEAD o unico filtro contra pacotes forjados e o IP do remetente
				if (!r.aead && !r.source.isNull() && from != r.source)
					continue;
				r.pl->on_datagram((const uint8_t *)buf.constData(), (size_t)n, now);
			}
		}

		if (!r.pl) {
			now = steady_ns();
			if (now - r.last_publish_ns > 250 * 1000000LL) {
				WorkerSnapshot s;
				s.bound = true;
				s.configured = false;
				s.taken_at_steady_ns = now;
				s.video_error = r.video_error;
				publish(s);
				r.last_publish_ns = now;
			}
			continue;
		}

		// ---- saida: reordenacao/jitter buffer -> decodificacao -> sink
		now = steady_ns();
		vout.clear();
		aout.clear();
		r.pl->poll(now, vout, aout);
		for (const auto &tv : vout) {
			if (!r.vdec.is_open())
				continue;
			bool okd = r.vdec.decode(tv.au.data.data(), tv.au.data.size(), (int64_t)tv.au.rtp_ts,
						 [&](const VideoFrameView &v) {
							 r.width = v.width;
							 r.height = v.height;
							 if (sink_)
								 sink_->on_video(v);
						 });
			if (okd) {
				r.video_fail_streak = 0;
			} else if (++r.video_fail_streak >= 2) {
				r.video_fail_streak = 0;
				r.vdec.flush();
				r.pl->need_keyframe(); // exige IDR e passa a pedir PLI
			}
		}
		for (const auto &ta : aout) {
			if (!r.adec.is_open())
				continue;
			r.adec.decode(ta.au.data.data(), ta.au.data.size(), (int64_t)ta.au.rtp_ts, [&](const AudioFrameView &a) {
				r.audio_frames += (uint64_t)a.frames;
				if (sink_)
					sink_->on_audio(a);
			});
		}

		// ---- retorno: NACK, PLI e REPORT
		now = steady_ns();
		if (r.feedback_port > 0 && !r.source.isNull()) {
			r.pl->set_rtt_ms(rtt_ms_.load());
			r.nack_out.clear();
			r.pl->take_nacks(now, r.nack_out);
			for (const auto &nk : r.nack_out) {
				Bytes p = build_feedback_nack(nk);
				sock.writeDatagram((const char *)p.data(), (qint64)p.size(), r.source, (quint16)r.feedback_port);
				++r.nacks;
			}
			if (r.pl->take_pli_request(now)) {
				Bytes p = build_feedback_pli(r.pl->video_ssrc());
				sock.writeDatagram((const char *)p.data(), (qint64)p.size(), r.source, (quint16)r.feedback_port);
				++r.plis;
			}
			FbReport rep;
			if (r.pl->take_report(now, rep)) {
				Bytes p = build_feedback_report(rep);
				sock.writeDatagram((const char *)p.data(), (qint64)p.size(), r.source, (quint16)r.feedback_port);
			}
		}

		// ---- estado para a UI (4 Hz)
		if (now - r.last_publish_ns > 250 * 1000000LL) {
			WorkerSnapshot s;
			s.bound = true;
			s.configured = true;
			s.taken_at_steady_ns = now;
			s.last_media_steady_ns = r.pl->last_media_ns();
			s.stats = r.pl->stats(now);
			s.width = r.width;
			s.height = r.height;
			s.decoded_frames = r.vdec.frames_out();
			s.decode_errors = r.vdec.errors();
			s.audio_frames = r.audio_frames;
			s.video_error = r.video_error.empty() ? (r.vdec.is_open() ? std::string() : r.vdec.error()) : r.video_error;
			s.audio_error = r.audio_error;
			s.plis_sent = r.plis;
			s.nacks_sent = r.nacks;
			publish(s);
			r.last_publish_ns = now;
		}
	}
	sock.close();
}

} // namespace bdsm_qt
