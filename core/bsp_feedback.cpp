#include "bsp_feedback.hpp"

namespace bdsm::bsp {

namespace {

void put16(Bytes &b, uint16_t v)
{
	b.push_back((uint8_t)v);
	b.push_back((uint8_t)(v >> 8));
}
void put32(Bytes &b, uint32_t v)
{
	for (int i = 0; i < 4; ++i)
		b.push_back((uint8_t)(v >> (8 * i)));
}
uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

Bytes frame(FeedbackType t, const Bytes &body)
{
	Bytes out = {'B', 'F', kFeedbackVersion, (uint8_t)t};
	put16(out, (uint16_t)body.size());
	out.insert(out.end(), body.begin(), body.end());
	return out;
}

} // namespace

Bytes build_feedback_report(const FbReport &r)
{
	Bytes b;
	put32(b, r.ts_ms);
	put16(b, r.highest_seq_v);
	b.push_back(r.loss_frac_v);
	put16(b, r.jitter_ms);
	put16(b, (uint16_t)r.delay_grad_us);
	put16(b, r.buffer_ms);
	put16(b, r.recv_kbps);
	b.push_back(r.loss_frac_a);
	return frame(FeedbackType::Report, b);
}

Bytes build_feedback_nack(const FbNack &n)
{
	Bytes b;
	put32(b, n.ssrc);
	put16(b, n.base_seq);
	put16(b, n.bitmask);
	return frame(FeedbackType::Nack, b);
}

Bytes build_feedback_pli(uint32_t ssrc)
{
	Bytes b;
	put32(b, ssrc);
	return frame(FeedbackType::Pli, b);
}

Bytes build_feedback_sr_echo(const Bytes &opaque)
{
	Bytes b = opaque;
	if (b.size() > kFeedbackMaxLen)
		b.resize(kFeedbackMaxLen);
	return frame(FeedbackType::SrEcho, b);
}

bool parse_feedback(const uint8_t *d, size_t n, FbMessage &out)
{
	if (n < kFeedbackHeaderLen || d[0] != 'B' || d[1] != 'F' || d[2] != kFeedbackVersion)
		return false;
	size_t len = get16(d + 4);
	if (len > kFeedbackMaxLen || n != kFeedbackHeaderLen + len)
		return false;
	const uint8_t *p = d + kFeedbackHeaderLen;
	switch (d[3]) {
	case 1:
		if (len != 16)
			return false;
		out.type = FeedbackType::Report;
		out.report.ts_ms = get32(p);
		out.report.highest_seq_v = get16(p + 4);
		out.report.loss_frac_v = p[6];
		out.report.jitter_ms = get16(p + 7);
		out.report.delay_grad_us = (int16_t)get16(p + 9);
		out.report.buffer_ms = get16(p + 11);
		out.report.recv_kbps = get16(p + 13);
		out.report.loss_frac_a = p[15];
		return true;
	case 2:
		if (len != 8)
			return false;
		out.type = FeedbackType::Nack;
		out.nack.ssrc = get32(p);
		out.nack.base_seq = get16(p + 4);
		out.nack.bitmask = get16(p + 6);
		return true;
	case 3:
		if (len != 4)
			return false;
		out.type = FeedbackType::Pli;
		out.pli_ssrc = get32(p);
		return true;
	case 4:
		out.type = FeedbackType::SrEcho;
		out.echo.assign(p, p + len);
		return true;
	default:
		return false;
	}
}

} // namespace bdsm::bsp
