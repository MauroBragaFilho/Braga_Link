#include "bsp_recovery.hpp"

#include <algorithm>
#include <cmath>

namespace bdsm::bsp {

// ------------------------------------------------------------------------------ FEC: formato
Bytes build_fec_payload(const std::vector<FecSource> &group)
{
	if (group.empty() || group.size() > (size_t)kFecMaxK)
		return {};
	size_t maxlen = 0;
	uint16_t len_x = 0;
	uint32_t ts_x = 0;
	uint8_t m_x = 0;
	for (const auto &p : group) {
		maxlen = std::max(maxlen, p.payload.size());
		len_x ^= (uint16_t)p.payload.size();
		ts_x ^= p.ts;
		m_x ^= p.marker ? 1 : 0;
	}
	Bytes out(kFecHeaderLen + maxlen, 0);
	const uint16_t base = group.front().seq;
	out[0] = (uint8_t)(base >> 8);
	out[1] = (uint8_t)base;
	out[2] = (uint8_t)group.size();
	out[3] = (uint8_t)(len_x >> 8);
	out[4] = (uint8_t)len_x;
	out[5] = (uint8_t)(ts_x >> 24);
	out[6] = (uint8_t)(ts_x >> 16);
	out[7] = (uint8_t)(ts_x >> 8);
	out[8] = (uint8_t)ts_x;
	out[9] = m_x;
	for (const auto &p : group)
		for (size_t i = 0; i < p.payload.size(); ++i)
			out[kFecHeaderLen + i] ^= p.payload[i];
	return out;
}

bool parse_fec_payload(const uint8_t *d, size_t n, FecHeader &h, const uint8_t *&parity, size_t &parity_len)
{
	if (!d || n <= kFecHeaderLen)
		return false;
	h.base_seq = (uint16_t)((d[0] << 8) | d[1]);
	h.k = d[2];
	h.length_recovery = (uint16_t)((d[3] << 8) | d[4]);
	h.ts_recovery = ((uint32_t)d[5] << 24) | ((uint32_t)d[6] << 16) | ((uint32_t)d[7] << 8) | d[8];
	h.m_recovery = d[9];
	if (h.k < 1 || h.k > kFecMaxK)
		return false;
	parity = d + kFecHeaderLen;
	parity_len = n - kFecHeaderLen;
	return true;
}

// ------------------------------------------------------------------------------ FEC: recuperacao
FecDecoder::FecDecoder() : hist_(kHistory) {}

void FecDecoder::reset()
{
	for (auto &s : hist_)
		s.valid = false;
	pending_.clear();
	have_newest_ = false;
}

const FecDecoder::Slot *FecDecoder::find(uint16_t seq) const
{
	const Slot &s = hist_[seq % kHistory];
	return s.valid && s.seq == seq ? &s : nullptr;
}

void FecDecoder::store(uint16_t seq, uint32_t ts, bool marker, const uint8_t *payload, size_t len)
{
	Slot &s = hist_[seq % kHistory];
	s.valid = true;
	s.seq = seq;
	s.ts = ts;
	s.marker = marker;
	s.payload.assign(payload, payload + len);
	if (!have_newest_ || (int16_t)(uint16_t)(seq - newest_) > 0) {
		newest_ = seq;
		have_newest_ = true;
	}
}

int FecDecoder::try_group(const Group &g, std::vector<FecSource> &recovered)
{
	const uint16_t last = (uint16_t)(g.h.base_seq + g.h.k - 1);
	// o historico guarda 1024 pacotes: grupo muito para tras pode ter sido sobrescrito
	const bool stale = have_newest_ && (int16_t)(uint16_t)(newest_ - last) > (int)(kHistory - 64);
	int missing = 0;
	uint16_t miss_seq = 0;
	for (int i = 0; i < g.h.k; ++i) {
		uint16_t s = (uint16_t)(g.h.base_seq + i);
		if (!find(s)) {
			++missing;
			miss_seq = s;
		}
	}
	if (missing == 0)
		return 0;
	if (missing > 1)
		return stale ? 2 : 1;
	if (stale)
		return 2;
	Bytes pay(g.parity);
	uint16_t len = g.h.length_recovery;
	uint32_t ts = g.h.ts_recovery;
	uint8_t m = g.h.m_recovery;
	for (int i = 0; i < g.h.k; ++i) {
		uint16_t s = (uint16_t)(g.h.base_seq + i);
		if (s == miss_seq)
			continue;
		const Slot *o = find(s);
		if (o->payload.size() > pay.size()) { // paridade menor que um protegido: pacote FEC incoerente
			++st_.malformed;
			return 0;
		}
		for (size_t j = 0; j < o->payload.size(); ++j)
			pay[j] ^= o->payload[j];
		len ^= (uint16_t)o->payload.size();
		ts ^= o->ts;
		m ^= o->marker ? 1 : 0;
	}
	if (len > pay.size() || len == 0) {
		++st_.malformed;
		return 0;
	}
	pay.resize(len);
	FecSource r;
	r.seq = miss_seq;
	r.ts = ts;
	r.marker = (m & 1) != 0;
	r.payload = std::move(pay);
	store(r.seq, r.ts, r.marker, r.payload.data(), r.payload.size());
	recovered.push_back(std::move(r));
	++st_.recovered;
	return 0;
}

void FecDecoder::on_media(uint16_t seq, uint32_t ts, bool marker, const uint8_t *payload, size_t len,
			  std::vector<FecSource> &recovered)
{
	store(seq, ts, marker, payload, len);
	for (size_t i = 0; i < pending_.size();) {
		const Group &g = pending_[i];
		const bool covers = (uint16_t)(seq - g.h.base_seq) < g.h.k;
		int r = covers ? try_group(g, recovered) : 1;
		if (!covers) { // so confere se ficou velho demais
			const uint16_t last = (uint16_t)(g.h.base_seq + g.h.k - 1);
			if ((int16_t)(uint16_t)(newest_ - last) > (int)(kHistory - 64))
				r = 2;
		}
		if (r == 1) {
			++i;
			continue;
		}
		if (r == 2)
			++st_.unrecoverable;
		pending_.erase(pending_.begin() + (long)i);
	}
}

bool FecDecoder::on_fec(const uint8_t *d, size_t n, std::vector<FecSource> &recovered)
{
	Group g;
	const uint8_t *par = nullptr;
	size_t plen = 0;
	if (!parse_fec_payload(d, n, g.h, par, plen)) {
		++st_.malformed;
		return false;
	}
	++st_.fec_packets;
	g.parity.assign(par, par + plen);
	int r = try_group(g, recovered);
	if (r == 2)
		++st_.unrecoverable;
	if (r != 1)
		return true;
	if (pending_.size() >= kMaxPending) {
		pending_.pop_front();
		++st_.unrecoverable;
	}
	pending_.push_back(std::move(g));
	return true;
}

// ------------------------------------------------------------------------------ NACK
void NackBudget::prune(int64_t now_ns)
{
	while (!used_.empty() && now_ns - used_.front().first >= 1000000000LL) {
		sum_ -= used_.front().second;
		used_.pop_front();
	}
}

int NackBudget::available(int64_t now_ns)
{
	prune(now_ns);
	return std::max(0, per_s_ - sum_);
}

void NackBudget::spend(int n, int64_t now_ns)
{
	if (n <= 0)
		return;
	prune(now_ns);
	used_.push_back({now_ns, n});
	sum_ += n;
}

void pack_nacks(uint32_t ssrc, const std::vector<int64_t> &indices, std::vector<FbNack> &out)
{
	size_t i = 0;
	while (i < indices.size()) {
		const int64_t base = indices[i];
		uint16_t mask = 0;
		size_t j = i + 1;
		while (j < indices.size() && indices[j] - base <= 16) {
			if (indices[j] > base)
				mask = (uint16_t)(mask | (1u << (indices[j] - base - 1)));
			++j;
		}
		FbNack n;
		n.ssrc = ssrc;
		n.base_seq = (uint16_t)base;
		n.bitmask = mask;
		out.push_back(n);
		i = j;
	}
}

void NackGenerator::reset()
{
	state_.clear();
}

void NackGenerator::take(const std::vector<MissingPacket> &missing, double rtt_ms, int64_t now_ns,
			 NackBudget &budget, std::vector<FbNack> &out)
{
	if (missing.empty())
		return;
	const double rtt = rtt_ms > 0 ? rtt_ms : kDefaultRttMs;
	const int64_t rtt_ns = (int64_t)(rtt * 1e6);
	const int64_t guard_ns = rtt_ns / 2 + kSafetyNs;
	const int64_t retry_ns = rtt_ns + kRetryExtraNs;
	int avail = budget.available(now_ns);
	std::vector<int64_t> pick;
	for (const auto &m : missing) {
		auto it = state_.find(m.index);
		if (it != state_.end()) {
			if (it->second.count >= kMaxPerPacket)
				continue;
			if (now_ns - it->second.last_ns < retry_ns)
				continue;
		}
		if (m.deadline_ns - now_ns <= guard_ns) {
			++st_.skipped_deadline;
			continue;
		}
		if ((int)pick.size() >= avail) {
			++st_.skipped_budget;
			continue;
		}
		State &s = state_[m.index];
		++s.count;
		s.last_ns = now_ns;
		pick.push_back(m.index);
	}
	if (pick.empty())
		return;
	budget.spend((int)pick.size(), now_ns);
	st_.packets += pick.size();
	size_t before = out.size();
	pack_nacks(ssrc_, pick, out);
	st_.messages += out.size() - before;
}

bool NackGenerator::on_arrival(int64_t index)
{
	auto it = state_.find(index);
	if (it == state_.end())
		return false;
	bool asked = it->second.count > 0;
	state_.erase(it);
	if (asked)
		++st_.recovered;
	return asked;
}

void NackGenerator::forget_before(int64_t first_index)
{
	state_.erase(state_.begin(), state_.lower_bound(first_index));
}

// ------------------------------------------------------------------------------ delayGradUs
void DelayGradient::reset()
{
	have_ts_ = false;
	ext_ts_ = 0;
	sum_ns_ = 0;
	n_ = 0;
	have_prev_ = false;
	smooth_ns_ = 0;
}

void DelayGradient::on_packet(uint32_t rtp_ts, int64_t arrival_ns)
{
	if (!have_ts_) {
		have_ts_ = true;
		last_ts_ = rtp_ts;
		ext_ts_ = 0;
		arrival0_ = arrival_ns;
	} else {
		int32_t d = (int32_t)(rtp_ts - last_ts_);
		if (d <= 0)
			return; // mesmo quadro ou quadro antigo (retransmissao): so o 1o pacote de cada quadro novo
		last_ts_ = rtp_ts;
		ext_ts_ += d;
	}
	const double rel = (double)(arrival_ns - arrival0_) - (double)ext_ts_ * 1e9 / (double)hz_;
	sum_ns_ += rel;
	++n_;
}

int16_t DelayGradient::take()
{
	if (n_ == 0) {
		have_prev_ = false;
		smooth_ns_ = 0;
		return 0;
	}
	const double mean = sum_ns_ / n_;
	sum_ns_ = 0;
	n_ = 0;
	if (!have_prev_) {
		have_prev_ = true;
		prev_mean_ns_ = mean;
		smooth_ns_ = 0;
		return 0;
	}
	const double raw = mean - prev_mean_ns_;
	prev_mean_ns_ = mean;
	smooth_ns_ += 0.5 * (raw - smooth_ns_);
	const double us = smooth_ns_ / 1000.0;
	if (std::fabs(us) < kDeadBandUs)
		return 0;
	return (int16_t)std::clamp(us, -32767.0, 32767.0);
}

} // namespace bdsm::bsp
