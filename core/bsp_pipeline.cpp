#include "bsp_pipeline.hpp"

#include <algorithm>
#include <cmath>

namespace bdsm::bsp {

ReceiverPipeline::ReceiverPipeline(ICrypto &crypto, const PipelineConfig &cfg)
	: crypto_(crypto), cfg_(cfg), reo_v_(64), reo_a_(64), jit_v_(90000), jit_a_(48000),
	  delay_(cfg.preset, cfg.welcome.net.latency_ms), sync_(90000, 48000, cfg.welcome.has_audio)
{
	aead_ = cfg_.welcome.net.aead;
	if (aead_) {
		if (cfg_.kt.empty() || cfg_.nonce_r.size() != kNonceLen || cfg_.welcome.nonce.size() != kNonceLen) {
			error_ = "AEAD ligado, mas faltam a credencial ou os nonces";
			return;
		}
		keys_ = derive_session_keys(crypto_, cfg_.kt, cfg_.nonce_r, cfg_.welcome.nonce, cfg_.welcome.session_id);
		gcm_ = crypto_.make_aes128_gcm(keys_.key.data(), keys_.key.size());
		if (!gcm_) {
			error_ = "nao foi possivel criar a chave AES-GCM";
			return;
		}
	}
	reconfigure(cfg_.welcome);
}

void ReceiverPipeline::reconfigure(const Welcome &w)
{
	cfg_.welcome.video = w.video;
	cfg_.welcome.has_audio = w.has_audio;
	cfg_.welcome.audio = w.audio;
	if (w.net.latency_ms > 0)
		delay_.set_welcome_latency(w.net.latency_ms);
	else
		delay_.set_welcome_latency(cfg_.welcome.net.latency_ms);
	setup_streams();
}

void ReceiverPipeline::setup_streams()
{
	const Welcome &w = cfg_.welcome;
	video_ssrc_ = w.video.ssrc;
	nal_codec_ = video_codec_from(w.video.codec) == VideoCodec::Hevc ? NalCodec::Hevc : NalCodec::H264;
	has_audio_ = w.has_audio;
	audio_ssrc_ = has_audio_ ? w.audio.ssrc : 0;
	audio_opus_ = has_audio_ && audio_codec_from(w.audio.codec) == AudioCodec::Opus;
	uint32_t a_clock = audio_opus_ ? 48000u : (uint32_t)std::max(8000, w.audio.rate);
	audio_frame_len_ = 1024;
	if (has_audio_ && !audio_opus_) {
		Bytes asc = w.audio.config.empty() ? make_audio_specific_config(2, w.audio.rate, w.audio.channels)
						    : w.audio.config;
		AscInfo ai = parse_audio_specific_config(asc.data(), asc.size());
		if (ai.ok)
			audio_frame_len_ = ai.frame_length;
	}
	nack_enabled_ = cfg_.welcome.net.nack;
	fec_enabled_ = cfg_.welcome.net.fec_k > 0 && cfg_.welcome.net.fec_ssrc != 0;
	fec_ssrc_ = fec_enabled_ ? cfg_.welcome.net.fec_ssrc : 0;
	// Com NACK quem limita a espera por uma lacuna e o tempo (reorder_wait_ns), nao a contagem: a 10-25 Mbps
	// 64 pacotes passam antes de a retransmissao chegar (0.2 item 4).
	lost_carry_v_ += reo_v_.stats().lost; // os totais do REPORT nao podem voltar para tras
	lost_carry_a_ += reo_a_.stats().lost;
	reo_v_ = ReorderBuffer(nack_enabled_ ? 512 : 64);
	reo_a_ = ReorderBuffer(64);
	fec_.reset();
	nack_v_.reset();
	nack_a_.reset();
	nack_v_.set_ssrc(video_ssrc_);
	nack_a_.set_ssrc(audio_ssrc_);
	grad_.reset();
	dep_v_ = std::make_unique<VideoDepacketizer>(nal_codec_);
	dep_v_->set_param_sets(w.video.vps, w.video.sps, w.video.pps);
	dep_aac_ = AacDepacketizer(audio_frame_len_);
	dep_opus_ = OpusDepacketizer();
	jit_v_ = JitterEstimator(90000);
	jit_a_ = JitterEstimator(a_clock);
	sync_ = MediaSync(90000, a_clock, has_audio_);
	sch_v_.clear();
	sch_a_.clear();
	have_last_vts_ = false;
	first_video_ns_ = -1;
	last_key_ns_ = -1;
	key_pending_ = false;
	if (aead_) {
		dec_v_ = std::make_unique<RtpDecryptor>(gcm_.get(), keys_.salt32, video_ssrc_);
		dec_a_ = has_audio_ ? std::make_unique<RtpDecryptor>(gcm_.get(), keys_.salt32, audio_ssrc_) : nullptr;
		dec_f_ = fec_enabled_ ? std::make_unique<RtpDecryptor>(gcm_.get(), keys_.salt32, fec_ssrc_) : nullptr;
	}
}

void ReceiverPipeline::on_sr(const SrMsg &sr) { sync_.on_sr(sr.ntp_ms, sr.has_video, sr.vrtp, sr.has_audio, sr.artp); }

void ReceiverPipeline::handle_rtcp(const uint8_t *d, size_t n)
{
	if (aead_)
		return; // RTCP em claro nao e autenticado: com AEAD so vale o SR do canal de controle
	RtcpSr sr;
	if (!parse_rtcp_sr(d, n, sr))
		return;
	if (sr.ssrc == video_ssrc_)
		sync_.on_sr(sr.unix_ms(), true, sr.rtp_ts, false, 0);
	else if (has_audio_ && sr.ssrc == audio_ssrc_)
		sync_.on_sr(sr.unix_ms(), false, 0, true, sr.rtp_ts);
}

void ReceiverPipeline::on_datagram(const uint8_t *d, size_t n, int64_t now_ns)
{
	++st_.datagrams;
	if (n < kRtpHeaderLen || n > 4096) {
		++st_.malformed;
		return;
	}
	if (is_rtcp(d, n)) {
		handle_rtcp(d, n);
		return;
	}
	uint32_t ssrc = ((uint32_t)d[8] << 24) | ((uint32_t)d[9] << 16) | ((uint32_t)d[10] << 8) | d[11];
	bool is_video = ssrc == video_ssrc_;
	bool is_audio = has_audio_ && ssrc == audio_ssrc_;
	if (!is_video && !is_audio && fec_enabled_ && ssrc == fec_ssrc_) {
		handle_fec(d, n, now_ns);
		return;
	}
	if (!is_video && !is_audio) {
		++st_.unknown_ssrc;
		return;
	}
	BufferedPacket bp;
	bp.arrival_ns = now_ns;
	RtpHeader h;
	if (aead_) {
		Bytes payload;
		DecryptResult r = (is_video ? dec_v_ : dec_a_)->decrypt(d, n, payload, h);
		if (r == DecryptResult::AuthFail) {
			++st_.auth_failures;
			return;
		}
		if (r == DecryptResult::Replay) {
			++st_.replays;
			return;
		}
		if (r != DecryptResult::Ok) {
			++st_.malformed;
			return;
		}
		bp.payload = std::move(payload);
	} else {
		if (!parse_rtp(d, n, h)) {
			++st_.malformed;
			return;
		}
		bp.payload.assign(d + h.payload_off, d + h.payload_off + h.payload_len);
	}
	bp.seq = h.seq;
	bp.ts = h.ts;
	bp.marker = h.marker;
	st_.bytes += n;
	rate_.add(n, now_ns);
	last_media_ns_ = now_ns;
	if (is_video) {
		++st_.video_packets;
		if (first_video_ns_ < 0)
			first_video_ns_ = now_ns;
		// jitter e tendencia por quadro NOVO: o pacing dentro do quadro nao conta, e um pacote de quadro
		// antigo (retransmissao, reordenacao) nao e chegada de quadro
		if (!have_last_vts_ || (int32_t)(h.ts - last_vts_) > 0) {
			jit_v_.on_packet(h.ts, now_ns);
			have_last_vts_ = true;
			last_vts_ = h.ts;
		}
		grad_.on_packet(h.ts, now_ns);
		sync_.observe(StreamKind::Video, h.ts, now_ns);
		std::vector<FecSource> rec;
		if (fec_enabled_)
			fec_.on_media(h.seq, h.ts, h.marker, bp.payload.data(), bp.payload.size(), rec);
		ReorderBuffer::Insert ins = reo_v_.push(std::move(bp));
		if (ins == ReorderBuffer::Insert::Ok || ins == ReorderBuffer::Insert::Reset) {
			++accepted_v_;
			if (nack_v_.on_arrival(reo_v_.last_index()))
				++recovered_v_;
		}
		if (!rec.empty())
			push_recovered(rec, now_ns);
	} else {
		++st_.audio_packets;
		jit_a_.on_packet(h.ts, now_ns);
		sync_.observe(StreamKind::Audio, h.ts, now_ns);
		ReorderBuffer::Insert ins = reo_a_.push(std::move(bp));
		if (ins == ReorderBuffer::Insert::Ok || ins == ReorderBuffer::Insert::Reset) {
			++accepted_a_;
			if (nack_a_.on_arrival(reo_a_.last_index()))
				++recovered_a_;
		}
	}
}

void ReceiverPipeline::handle_fec(const uint8_t *d, size_t n, int64_t now_ns)
{
	Bytes payload;
	RtpHeader h;
	if (aead_) {
		DecryptResult r = dec_f_->decrypt(d, n, payload, h);
		if (r == DecryptResult::AuthFail) {
			++st_.auth_failures;
			return;
		}
		if (r == DecryptResult::Replay) {
			++st_.replays;
			return;
		}
		if (r != DecryptResult::Ok) {
			++st_.malformed;
			return;
		}
	} else {
		if (!parse_rtp(d, n, h)) {
			++st_.malformed;
			return;
		}
		payload.assign(d + h.payload_off, d + h.payload_off + h.payload_len);
	}
	if (h.pt != (uint8_t)cfg_.welcome.net.fec_pt) {
		++st_.malformed;
		return;
	}
	st_.bytes += n;
	rate_.add(n, now_ns);
	last_media_ns_ = now_ns;
	std::vector<FecSource> rec;
	fec_.on_fec(payload.data(), payload.size(), rec);
	if (!rec.empty())
		push_recovered(rec, now_ns);
}

void ReceiverPipeline::push_recovered(std::vector<FecSource> &rec, int64_t now_ns)
{
	for (auto &r : rec) {
		BufferedPacket bp;
		bp.seq = r.seq;
		bp.ts = r.ts;
		bp.marker = r.marker;
		bp.payload = std::move(r.payload);
		bp.arrival_ns = now_ns;
		ReorderBuffer::Insert ins = reo_v_.push(std::move(bp));
		if (ins == ReorderBuffer::Insert::Ok || ins == ReorderBuffer::Insert::Reset) {
			++accepted_v_;
			++recovered_v_;
			nack_v_.forget(reo_v_.last_index());
		}
	}
}

// Instante de saida confiavel: se o relogio comum ainda nao tem referencia (-1) ou deu um valor absurdo
// (mais de 1 s no futuro), cai para chegada + atraso. Um valor no futuro distante travaria a fila inteira.
int64_t ReceiverPipeline::sane_playout(int64_t computed, int64_t arrival_ns, int64_t now_ns, int64_t delay_ns)
{
	if (computed < 0 || computed > now_ns + kNsPerSec + delay_ns)
		return arrival_ns + delay_ns;
	return computed;
}

int64_t ReceiverPipeline::reorder_wait_ns() const
{
	int64_t half = (int64_t)(delay_.delay_ms() * 0.5 * 1e6);
	return std::clamp<int64_t>(half, 15 * kNsPerMs, 60 * kNsPerMs);
}

void ReceiverPipeline::pump(int64_t now_ns)
{
	std::vector<BufferedPacket> pk;
	const int64_t wait = reorder_wait_ns();
	const int64_t delay = delay_.delay_ns();

	reo_v_.pop_ready(now_ns, wait, pk);
	std::vector<VideoAu> aus;
	for (auto &p : pk)
		dep_v_->push(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size(), p.arrival_ns, aus);
	for (auto &au : aus) {
		if (au.key) {
			last_key_ns_ = au.last_arrival_ns; // o proximo IDR agendado conta da chegada deste
			key_pending_ = false;
		}
		int64_t ext = sync_.unwrap(StreamKind::Video, au.rtp_ts);
		TimedVideo tv;
		const int64_t po = sane_playout(sync_.playout_ns(StreamKind::Video, ext, delay), au.last_arrival_ns, now_ns, delay);
		tv.playout_ns = po;
		tv.au = std::move(au);
		sch_v_.push(std::move(tv), po);
	}
	if (dep_v_->take_frame_lost())
		key_pending_ = true;

	pk.clear();
	reo_a_.pop_ready(now_ns, wait, pk);
	std::vector<AudioAu> aaus;
	for (auto &p : pk) {
		if (audio_opus_)
			dep_opus_.push(p.seq, p.ts, p.payload.data(), p.payload.size(), p.arrival_ns, aaus);
		else
			dep_aac_.push(p.seq, p.ts, p.payload.data(), p.payload.size(), p.arrival_ns, aaus);
	}
	for (auto &au : aaus) {
		int64_t ext = sync_.unwrap(StreamKind::Audio, au.rtp_ts);
		TimedAudio ta;
		const int64_t po = sane_playout(sync_.playout_ns(StreamKind::Audio, ext, delay), au.arrival_ns, now_ns, delay);
		ta.playout_ns = po;
		ta.au = std::move(au);
		sch_a_.push(std::move(ta), po);
	}
}

void ReceiverPipeline::poll(int64_t now_ns, std::vector<TimedVideo> &video, std::vector<TimedAudio> &audio)
{
	pump(now_ns);
	delay_.update(std::max(jit_v_.jitter_ms(), has_audio_ ? jit_a_.jitter_ms() : 0.0), now_ns);
	size_t v0 = video.size();
	sch_v_.pop_due(now_ns, video);
	sch_a_.pop_due(now_ns, audio, 400);
	for (size_t i = v0; i < video.size(); ++i)
		fps_.add(1, now_ns);
}

int64_t ReceiverPipeline::next_wakeup_ns() const
{
	int64_t t = -1;
	auto take = [&](int64_t v) {
		if (v >= 0 && (t < 0 || v < t))
			t = v;
	};
	take(sch_v_.next_due_ns());
	take(sch_a_.next_due_ns());
	int64_t wait = reorder_wait_ns();
	int64_t dv = reo_v_.next_deadline_ns(wait), da = reo_a_.next_deadline_ns(wait);
	take(dv == 0 ? 0 : dv);
	take(da == 0 ? 0 : da);
	return t;
}

void ReceiverPipeline::need_keyframe()
{
	dep_v_->require_key();
	key_pending_ = true;
}

bool ReceiverPipeline::take_pli_request(int64_t now_ns)
{
	bool need = key_pending_;
	if (!need && dep_v_->waiting_for_key() && first_video_ns_ >= 0 && now_ns - first_video_ns_ >= kStartupKeyGraceNs)
		need = true; // chegou video, mas o IDR inicial nao veio
	if (!need)
		return false;
	if (last_pli_ns_ >= 0 && now_ns - last_pli_ns_ < kPliMinIntervalNs)
		return false;
	int interval = cfg_.welcome.keyframe_interval_ms;
	if (last_key_ns_ >= 0 && interval > 0) {
		int64_t until_next = last_key_ns_ + (int64_t)interval * kNsPerMs - now_ns;
		if (until_next >= 0 && until_next <= kPliIdrSoonNs)
			return false; // o proximo IDR agendado chega logo: espera
	}
	last_pli_ns_ = now_ns;
	++st_.plis;
	return true;
}

bool ReceiverPipeline::take_report(int64_t now_ns, FbReport &out)
{
	if (last_report_ns_ >= 0 && now_ns - last_report_ns_ < kReportIntervalNs)
		return false;
	last_report_ns_ = now_ns;
	// perda ANTES da recuperacao: perdidos de vez + recuperados por NACK/FEC (0.2 item 6)
	loss_v_.add(accepted_v_ - recovered_v_, lost_carry_v_ + reo_v_.stats().lost + recovered_v_);
	loss_a_.add(accepted_a_ - recovered_a_, lost_carry_a_ + reo_a_.stats().lost + recovered_a_);
	out = FbReport();
	out.ts_ms = (uint32_t)(now_ns / kNsPerMs);
	out.highest_seq_v = reo_v_.highest_seq();
	out.loss_frac_v = loss_v_.take();
	out.jitter_ms = (uint16_t)std::min(65535.0, jit_v_.jitter_ms());
	out.delay_grad_us = grad_.take();
	double queued = sch_v_.last_due_ns() >= 0 ? (double)(sch_v_.last_due_ns() - now_ns) / 1e6 : 0.0;
	out.buffer_ms = (uint16_t)std::clamp(queued, 0.0, 65535.0);
	out.recv_kbps = (uint16_t)std::min<uint32_t>(rate_.kbps(now_ns), 65535);
	out.loss_frac_a = loss_a_.take();
	return true;
}

PipelineStats ReceiverPipeline::stats(int64_t now_ns)
{
	PipelineStats s = st_;
	s.aead = aead_;
	s.video_lost = reo_v_.stats().lost;
	s.audio_lost = reo_a_.stats().lost;
	s.video_late = reo_v_.stats().late;
	s.video_duplicates = reo_v_.stats().duplicates;
	s.video_reordered = reo_v_.stats().reordered;
	s.frames_ok = dep_v_->stats().aus_ok;
	s.frames_corrupt = dep_v_->stats().aus_corrupt;
	s.frames_skipped = dep_v_->stats().aus_skipped_waiting_key;
	s.audio_aus = audio_opus_ ? dep_opus_.stats().aus : dep_aac_.stats().aus;
	s.kbps = rate_.kbps(now_ns);
	s.fps = (uint32_t)fps_.sum(now_ns);
	s.jitter_ms = std::max(jit_v_.jitter_ms(), has_audio_ ? jit_a_.jitter_ms() : 0.0);
	s.delay_ms = delay_.delay_ms();
	s.buffer_ms = sch_v_.last_due_ns() >= 0 ? std::max(0.0, (double)(sch_v_.last_due_ns() - now_ns) / 1e6) : 0.0;
	uint64_t tot = reo_v_.stats().received + reo_v_.stats().lost;
	s.loss_pct = tot ? 100.0 * (double)reo_v_.stats().lost / (double)tot : 0.0;
	s.shared_clock = sync_.shared_domain();
	s.nack = nack_enabled_;
	s.fec = fec_enabled_;
	s.nack_packets = nack_v_.stats().packets + nack_a_.stats().packets;
	s.nack_messages = nack_v_.stats().messages + nack_a_.stats().messages;
	s.nack_recovered = nack_v_.stats().recovered + nack_a_.stats().recovered;
	s.fec_packets = fec_.stats().fec_packets;
	s.fec_recovered = fec_.stats().recovered;
	s.fec_unrecoverable = fec_.stats().unrecoverable;
	return s;
}

void ReceiverPipeline::take_nacks(int64_t now_ns, std::vector<FbNack> &out)
{
	if (!nack_enabled_)
		return;
	const int64_t wait = reorder_wait_ns();
	std::vector<MissingPacket> miss;
	nack_v_.forget_before(reo_v_.next_index());
	reo_v_.missing(wait, miss);
	nack_v_.take(miss, rtt_ms_, now_ns, nack_budget_, out);
	if (has_audio_) {
		miss.clear();
		nack_a_.forget_before(reo_a_.next_index());
		reo_a_.missing(wait, miss);
		nack_a_.take(miss, rtt_ms_, now_ns, nack_budget_, out);
	}
}

} // namespace bdsm::bsp
