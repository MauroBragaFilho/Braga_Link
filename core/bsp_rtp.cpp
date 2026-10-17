#include "bsp_rtp.hpp"

#include <algorithm>

namespace bdsm::bsp {

static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}
static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

bool parse_rtp(const uint8_t *d, size_t n, RtpHeader &h, bool strict)
{
	if (n < kRtpHeaderLen || (d[0] >> 6) != 2)
		return false;
	h.padding = (d[0] & 0x20) != 0;
	h.has_ext = (d[0] & 0x10) != 0;
	h.cc = d[0] & 0x0F;
	if (strict && (h.padding || h.has_ext || h.cc))
		return false;
	h.marker = (d[1] & 0x80) != 0;
	h.pt = d[1] & 0x7F;
	h.seq = rd16(d + 2);
	h.ts = rd32(d + 4);
	h.ssrc = rd32(d + 8);
	size_t off = kRtpHeaderLen + (size_t)h.cc * 4;
	if (n < off)
		return false;
	if (h.has_ext) {
		if (n < off + 4)
			return false;
		size_t words = rd16(d + off + 2);
		off += 4 + words * 4;
		if (n < off)
			return false;
	}
	size_t end = n;
	if (h.padding) {
		if (n <= off)
			return false;
		size_t pad = d[n - 1];
		if (pad == 0 || pad > n - off)
			return false;
		end = n - pad;
	}
	h.payload_off = off;
	h.payload_len = end - off;
	return true;
}

Bytes build_rtp(uint8_t pt, bool marker, uint16_t seq, uint32_t ts, uint32_t ssrc, const uint8_t *payload,
		size_t payload_len)
{
	Bytes p(kRtpHeaderLen + payload_len);
	p[0] = 0x80;
	p[1] = (uint8_t)((marker ? 0x80 : 0) | (pt & 0x7F));
	wr16(&p[2], seq);
	wr32(&p[4], ts);
	wr32(&p[8], ssrc);
	if (payload_len)
		std::copy(payload, payload + payload_len, p.begin() + kRtpHeaderLen);
	return p;
}

bool is_rtcp(const uint8_t *d, size_t n) { return n >= 8 && (d[0] >> 6) == 2 && d[1] >= 192 && d[1] <= 223; }

int64_t RtcpSr::unix_ms() const
{
	const int64_t kNtpToUnix = 2208988800LL;
	int64_t sec = (int64_t)(ntp >> 32) - kNtpToUnix;
	int64_t frac_ms = (int64_t)(((ntp & 0xFFFFFFFFULL) * 1000ULL) >> 32);
	return sec * 1000 + frac_ms;
}

bool parse_rtcp_sr(const uint8_t *d, size_t n, RtcpSr &out)
{
	size_t off = 0;
	while (off + 4 <= n) {
		if ((d[off] >> 6) != 2)
			return false;
		uint8_t pt = d[off + 1];
		size_t len = ((size_t)rd16(d + off + 2) + 1) * 4;
		if (off + len > n)
			return false;
		if (pt == 200 && len >= 28) {
			out.ssrc = rd32(d + off + 4);
			out.ntp = ((uint64_t)rd32(d + off + 8) << 32) | rd32(d + off + 12);
			out.rtp_ts = rd32(d + off + 16);
			return true;
		}
		off += len;
	}
	return false;
}

Bytes build_rtcp_sr(uint32_t ssrc, int64_t unix_ms, uint32_t rtp_ts, uint32_t packets, uint32_t octets)
{
	Bytes p(28, 0);
	p[0] = 0x80; // V=2, P=0, RC=0
	p[1] = 200;
	wr16(&p[2], 6); // tamanho em palavras de 32 bits menos 1
	wr32(&p[4], ssrc);
	int64_t sec = unix_ms / 1000 + 2208988800LL;
	uint64_t frac = (uint64_t)((unix_ms % 1000) * 4294967296.0 / 1000.0);
	wr32(&p[8], (uint32_t)sec);
	wr32(&p[12], (uint32_t)frac);
	wr32(&p[16], rtp_ts);
	wr32(&p[20], packets);
	wr32(&p[24], octets);
	return p;
}

// ------------------------------------------------------------------------------ SeqExtender
int64_t SeqExtender::estimate(uint16_t seq) const
{
	if (!init_)
		return seq;
	int64_t v = roc_;
	if (s_l_ < 32768) {
		if ((int)seq - (int)s_l_ > 32768)
			v = (int64_t)roc_ - 1;
	} else {
		if ((int)s_l_ - 32768 > (int)seq)
			v = (int64_t)roc_ + 1;
	}
	if (v < 0)
		return -1;
	return v * 65536 + seq;
}

void SeqExtender::commit(int64_t index)
{
	if (index < 0)
		return;
	uint32_t v = (uint32_t)(index >> 16);
	uint16_t seq = (uint16_t)(index & 0xFFFF);
	if (!init_) {
		init_ = true;
		roc_ = v;
		s_l_ = seq;
		return;
	}
	if (v == roc_ && seq > s_l_)
		s_l_ = seq;
	else if (v == roc_ + 1) {
		roc_ = v;
		s_l_ = seq;
	}
}

// ------------------------------------------------------------------------------ ReplayWindow
bool ReplayWindow::acceptable(uint64_t index) const
{
	if (!any_)
		return true;
	if (index > highest_)
		return true;
	if (highest_ - index >= size_)
		return false; // velho demais
	return !bits_[index % size_];
}

void ReplayWindow::commit(uint64_t index)
{
	if (!any_) {
		any_ = true;
		highest_ = index;
		std::fill(bits_.begin(), bits_.end(), false);
		bits_[index % size_] = true;
		return;
	}
	if (index > highest_) {
		uint64_t gap = index - highest_;
		if (gap >= size_)
			std::fill(bits_.begin(), bits_.end(), false);
		else
			for (uint64_t i = highest_ + 1; i <= index; ++i)
				bits_[i % size_] = false;
		highest_ = index;
		bits_[index % size_] = true;
	} else if (highest_ - index < size_) {
		bits_[index % size_] = true;
	}
}

// ------------------------------------------------------------------------------ RtpDecryptor
DecryptResult RtpDecryptor::decrypt(const uint8_t *pkt, size_t n, Bytes &payload, RtpHeader &hdr)
{
	if (!gcm_ || n < kRtpHeaderLen + kGcmTagLen || n > kMaxDatagram + 64)
		return DecryptResult::Malformed;
	RtpHeader h;
	if (!parse_rtp(pkt, n, h, /*strict=*/true) || h.ssrc != ssrc_)
		return DecryptResult::Malformed;
	int64_t idx = ext_.estimate(h.seq);
	if (idx < 0 || !win_.acceptable((uint64_t)idx)) {
		++replays_;
		return DecryptResult::Replay;
	}
	size_t ct_len = n - kRtpHeaderLen - kGcmTagLen;
	auto nonce = make_gcm_nonce(salt32_, ssrc_, (uint32_t)idx);
	Bytes out(ct_len);
	if (!gcm_->open(nonce.data(), pkt, kRtpHeaderLen, pkt + kRtpHeaderLen, ct_len, pkt + n - kGcmTagLen,
			ct_len ? out.data() : nullptr)) {
		++auth_fail_;
		return DecryptResult::AuthFail; // o estado (janela/rollover) NAO avanca com pacote forjado
	}
	ext_.commit(idx);
	win_.commit((uint64_t)idx);
	payload = std::move(out);
	hdr = h;
	hdr.payload_off = 0;
	hdr.payload_len = ct_len;
	return DecryptResult::Ok;
}

Bytes seal_rtp(IGcm &gcm, const std::array<uint8_t, 4> &salt32, uint8_t pt, bool marker, uint32_t ext_seq,
	       uint32_t ts, uint32_t ssrc, const uint8_t *payload, size_t payload_len)
{
	Bytes hdr = build_rtp(pt, marker, (uint16_t)(ext_seq & 0xFFFF), ts, ssrc, nullptr, 0);
	Bytes pkt(kRtpHeaderLen + payload_len + kGcmTagLen);
	std::copy(hdr.begin(), hdr.end(), pkt.begin());
	auto nonce = make_gcm_nonce(salt32, ssrc, ext_seq);
	gcm.seal(nonce.data(), hdr.data(), hdr.size(), payload, payload_len, pkt.data() + kRtpHeaderLen,
		 pkt.data() + kRtpHeaderLen + payload_len);
	return pkt;
}

} // namespace bdsm::bsp
