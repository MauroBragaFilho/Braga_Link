#include "bsp_jitter.hpp"

#include <cmath>

namespace bdsm::bsp {

// ------------------------------------------------------------------------------ ReorderBuffer
void ReorderBuffer::reset()
{
	ext_ = SeqExtender();
	started_ = false;
	next_ = 0;
	last_index_ = -1;
	buf_.clear();
}

ReorderBuffer::Insert ReorderBuffer::push(BufferedPacket &&p)
{
	++stats_.received;
	int64_t idx = ext_.estimate(p.seq);
	bool reset_now = false;
	if (idx < 0) {
		if (started_) {
			++stats_.late;
			return Insert::Late;
		}
		idx = p.seq;
	}
	if (!started_) {
		started_ = true;
		next_ = idx;
		ext_.commit(idx);
	} else {
		int64_t diff = idx - next_;
		if (diff > 3000 || diff < -3000) { // a fonte reiniciou a numeracao: recomeca
			++stats_.resets;
			buf_.clear();
			ext_ = SeqExtender();
			idx = p.seq;
			ext_.commit(idx);
			next_ = idx;
			reset_now = true;
		} else if (idx < next_) {
			++stats_.late;
			return Insert::Late;
		} else {
			if (!buf_.empty() && idx < buf_.rbegin()->first)
				++stats_.reordered;
			ext_.commit(idx);
		}
	}
	if (buf_.count(idx)) {
		++stats_.duplicates;
		return Insert::Duplicate;
	}
	p.index = idx;
	last_index_ = idx;
	buf_.emplace(idx, std::move(p));
	return reset_now ? Insert::Reset : Insert::Ok;
}

void ReorderBuffer::missing(int64_t max_wait_ns, std::vector<MissingPacket> &out, size_t max_out) const
{
	if (!started_ || buf_.empty())
		return;
	int64_t expect = next_;
	int64_t give_up = 0; // uma lacuna so e examinada depois de resolvida a anterior
	for (const auto &kv : buf_) {
		if (out.size() >= max_out)
			break;
		if (kv.first > expect) {
			give_up = std::max(give_up, kv.second.arrival_ns + max_wait_ns);
			for (int64_t i = expect; i < kv.first && out.size() < max_out; ++i)
				out.push_back({i, give_up});
		}
		expect = kv.first + 1;
	}
}

void ReorderBuffer::pop_ready(int64_t now_ns, int64_t max_wait_ns, std::vector<BufferedPacket> &out)
{
	while (!buf_.empty()) {
		auto it = buf_.begin();
		if (it->first != next_) {
			bool span_exceeded = buf_.rbegin()->first - next_ >= (int64_t)window_;
			bool waited = now_ns - it->second.arrival_ns >= max_wait_ns;
			if (!span_exceeded && !waited)
				break;
			stats_.lost += (uint64_t)(it->first - next_); // pula a lacuna
			next_ = it->first;
		}
		out.push_back(std::move(it->second));
		buf_.erase(it);
		++next_;
	}
}

int64_t ReorderBuffer::next_deadline_ns(int64_t max_wait_ns) const
{
	if (buf_.empty())
		return -1;
	auto it = buf_.begin();
	if (it->first == next_)
		return 0;
	return it->second.arrival_ns + max_wait_ns;
}

// ------------------------------------------------------------------------------ adaptacao
int preset_min_delay_ms(LatencyPreset p)
{
	switch (p) {
	case LatencyPreset::Low:
		return 40;
	case LatencyPreset::Stable:
		return 150;
	case LatencyPreset::Balanced:
	default:
		return 80;
	}
}

LatencyPreset preset_from_int(int v)
{
	if (v == 0)
		return LatencyPreset::Low;
	if (v == 2)
		return LatencyPreset::Stable;
	return LatencyPreset::Balanced;
}

void JitterEstimator::on_packet(uint32_t rtp_ts, int64_t arrival_ns)
{
	if (!have_) {
		have_ = true;
	} else {
		int32_t dts = (int32_t)(rtp_ts - last_ts_);
		double d_ms = (double)(arrival_ns - last_arrival_ns_) / 1e6 - (double)dts * 1000.0 / (double)hz_;
		jitter_ms_ += (std::fabs(d_ms) - jitter_ms_) / 16.0;
	}
	last_ts_ = rtp_ts;
	last_arrival_ns_ = arrival_ns;
}

AdaptiveDelay::AdaptiveDelay(LatencyPreset preset, int welcome_latency_ms)
	: min_ms_(preset_min_delay_ms(preset)), welcome_ms_(std::clamp(welcome_latency_ms, 0, 250)),
	  target_ms_((double)std::clamp(preset_min_delay_ms(preset), 40, 250))
{
}

void AdaptiveDelay::set_preset(LatencyPreset p)
{
	min_ms_ = preset_min_delay_ms(p);
	init_ = false;
	target_ms_ = (double)std::clamp(min_ms_, 40, 250);
}

double AdaptiveDelay::raw_target(double jitter_ms) const
{
	return std::clamp(std::max((double)min_ms_, 2.0 * jitter_ms + 5.0), kMinMs, kMaxMs);
}

void AdaptiveDelay::update(double jitter_ms, int64_t now_ns)
{
	double raw = raw_target(jitter_ms);
	if (!init_) {
		init_ = true;
		target_ms_ = raw;
	} else if (raw >= target_ms_) {
		target_ms_ = raw; // sobe na hora
	} else {
		double dt = std::max(0.0, (double)(now_ns - last_ns_) / 1e9);
		target_ms_ = std::max(raw, target_ms_ - kDownMsPerS * dt);
	}
	last_ns_ = now_ns;
}

// ------------------------------------------------------------------------------ timeline
int64_t StreamTimeline::unwrap(uint32_t ts)
{
	if (!have_) {
		have_ = true;
		base_ext_ = ts;
		last_raw_ = ts;
		last_ext_ = ts;
		return last_ext_;
	}
	int32_t delta = (int32_t)(ts - last_raw_);
	int64_t ext = last_ext_ + delta;
	if (delta > 0 || ext > last_ext_) { // so avanca a referencia para frente (pacotes atrasados nao recuam)
		last_raw_ = ts;
		last_ext_ = ext;
	}
	return ext;
}

void StreamTimeline::on_sr(int64_t ntp_ms, uint32_t rtp_ts)
{
	int64_t ext;
	if (!have_) {
		have_ = true;
		base_ext_ = rtp_ts;
		last_raw_ = rtp_ts;
		last_ext_ = rtp_ts;
		ext = rtp_ts;
	} else {
		ext = last_ext_ + (int32_t)(rtp_ts - last_raw_); // sem alterar a referencia
	}
	has_sr_ = true;
	sr_ext_ = ext;
	sr_wall_ns_ = ntp_ms * kNsPerMs;
}

int64_t StreamTimeline::media_ns(int64_t ext_ts, bool use_sr) const
{
	if (use_sr && has_sr_)
		return sr_wall_ns_ + (ext_ts - sr_ext_) * kNsPerSec / (int64_t)hz_;
	return (ext_ts - base_ext_) * kNsPerSec / (int64_t)hz_;
}

void OffsetTracker::observe(int64_t media_ns, int64_t arrival_ns)
{
	int64_t transit = arrival_ns - media_ns;
	int64_t bucket = arrival_ns / bucket_ns_;
	if (!mins_.empty() && mins_.back().first == bucket) {
		mins_.back().second = std::min(mins_.back().second, transit);
	} else {
		mins_.emplace_back(bucket, transit);
		while ((int)mins_.size() > n_)
			mins_.pop_front();
	}
}

int64_t OffsetTracker::offset_ns() const
{
	int64_t m = INT64_MAX;
	for (const auto &b : mins_)
		m = std::min(m, b.second);
	return mins_.empty() ? 0 : m;
}

// ------------------------------------------------------------------------------ MediaSync
MediaSync::MediaSync(uint32_t video_hz, uint32_t audio_hz, bool has_audio)
	: tl_{StreamTimeline(video_hz), StreamTimeline(audio_hz)}, has_audio_(has_audio)
{
}

bool MediaSync::shared_domain() const
{
	return tl_[0].has_sr() && (!has_audio_ || tl_[1].has_sr());
}

void MediaSync::on_sr(int64_t ntp_ms, bool has_v, uint32_t vrtp, bool has_a, uint32_t artp)
{
	bool was_shared = shared_domain();
	if (has_v)
		tl_[0].on_sr(ntp_ms, vrtp);
	if (has_a && has_audio_)
		tl_[1].on_sr(ntp_ms, artp);
	if (!was_shared && shared_domain())
		off_shared_.reset(); // dominio novo (tempo de parede): reinicia a referencia
}

void MediaSync::observe(StreamKind s, uint32_t rtp_ts, int64_t arrival_ns)
{
	int64_t ext = tl_[(int)s].unwrap(rtp_ts);
	bool shared = shared_domain();
	int64_t m = tl_[(int)s].media_ns(ext, shared);
	(shared ? off_shared_ : off_[(int)s]).observe(m, arrival_ns);
}

int64_t MediaSync::playout_ns(StreamKind s, int64_t ext_ts, int64_t delay_ns) const
{
	bool shared = shared_domain();
	const OffsetTracker &o = shared ? off_shared_ : off_[(int)s];
	if (!o.ready())
		return -1;
	int64_t m = tl_[(int)s].media_ns(ext_ts, shared);
	return m + o.offset_ns() + delay_ns;
}

void MediaSync::reset()
{
	tl_[0] = StreamTimeline(tl_[0].clock_hz());
	tl_[1] = StreamTimeline(tl_[1].clock_hz());
	off_shared_.reset();
	off_[0].reset();
	off_[1].reset();
}

// ------------------------------------------------------------------------------ medidores
void BitrateMeter::reset()
{
	init_ = false;
	for (auto &b : bins_)
		b = 0;
	cur_ = 0;
}

void BitrateMeter::advance(int64_t now_ns)
{
	const int64_t kBin = 100 * kNsPerMs;
	if (!init_) {
		init_ = true;
		bin_start_ns_ = now_ns;
		return;
	}
	if (now_ns - bin_start_ns_ >= 10 * kBin) { // parou por mais de 1 s: zera tudo
		for (auto &b : bins_)
			b = 0;
		bin_start_ns_ = now_ns;
		return;
	}
	while (now_ns - bin_start_ns_ >= kBin) {
		cur_ = (cur_ + 1) % 10;
		bins_[cur_] = 0;
		bin_start_ns_ += kBin;
	}
}

void BitrateMeter::add(size_t bytes, int64_t now_ns)
{
	advance(now_ns);
	bins_[cur_] += bytes;
}

uint32_t BitrateMeter::kbps(int64_t now_ns)
{
	advance(now_ns);
	uint64_t sum = 0;
	for (auto b : bins_)
		sum += b;
	return (uint32_t)(sum * 8 / 1000);
}

uint64_t BitrateMeter::sum(int64_t now_ns)
{
	advance(now_ns);
	uint64_t s = 0;
	for (auto b : bins_)
		s += b;
	return s;
}

void IntervalLoss::add(uint64_t received_total, uint64_t lost_total)
{
	cur_recv_ = received_total;
	cur_lost_ = lost_total;
}

uint8_t IntervalLoss::take()
{
	uint64_t dr = cur_recv_ - last_recv_, dl = cur_lost_ - last_lost_;
	last_recv_ = cur_recv_;
	last_lost_ = cur_lost_;
	if (dr + dl == 0)
		return 0;
	uint64_t f = dl * 256 / (dr + dl);
	return (uint8_t)std::min<uint64_t>(f, 255);
}

} // namespace bdsm::bsp
