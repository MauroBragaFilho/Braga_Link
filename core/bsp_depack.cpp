#include "bsp_depack.hpp"

#include <algorithm>

namespace bdsm::bsp {

namespace {

uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

const uint8_t kStart4[4] = {0, 0, 0, 1};

class BitReader {
public:
	BitReader(const uint8_t *d, size_t n) : d_(d), n_(n) {}
	bool ok() const { return !err_; }
	uint32_t bits(int count)
	{
		uint32_t v = 0;
		for (int i = 0; i < count; ++i)
			v = (v << 1) | bit();
		return v;
	}
	uint32_t bit()
	{
		if (pos_ >= n_ * 8) {
			err_ = true;
			return 0;
		}
		uint32_t b = (d_[pos_ >> 3] >> (7 - (pos_ & 7))) & 1;
		++pos_;
		return b;
	}
	uint32_t ue()
	{
		int zeros = 0;
		while (!err_ && bit() == 0) {
			if (++zeros > 31) {
				err_ = true;
				return 0;
			}
		}
		if (err_)
			return 0;
		return (uint32_t)((1ULL << zeros) - 1 + bits(zeros));
	}
	int32_t se()
	{
		uint32_t k = ue();
		return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
	}

private:
	const uint8_t *d_;
	size_t n_;
	size_t pos_ = 0;
	bool err_ = false;
};

} // namespace

// ------------------------------------------------------------------------------ bitstream
std::vector<Bytes> split_annexb(const uint8_t *d, size_t n)
{
	std::vector<Bytes> out;
	std::vector<size_t> starts; // inicio de cada NAL (apos o start code)
	size_t i = 0;
	while (i + 3 <= n) {
		if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
			starts.push_back(i + 3);
			i += 3;
		} else {
			++i;
		}
	}
	for (size_t k = 0; k < starts.size(); ++k) {
		size_t begin = starts[k];
		size_t end = (k + 1 < starts.size()) ? starts[k + 1] - 3 : n;
		while (end > begin && d[end - 1] == 0) // zeros finais (parte do start code de 4 bytes)
			--end;
		if (end > begin)
			out.emplace_back(d + begin, d + end);
	}
	return out;
}

Bytes annexb_to_avcc(const uint8_t *d, size_t n)
{
	Bytes out;
	for (const Bytes &nal : split_annexb(d, n)) {
		uint32_t sz = (uint32_t)nal.size();
		out.push_back((uint8_t)(sz >> 24));
		out.push_back((uint8_t)(sz >> 16));
		out.push_back((uint8_t)(sz >> 8));
		out.push_back((uint8_t)sz);
		out.insert(out.end(), nal.begin(), nal.end());
	}
	return out;
}

Bytes avcc_to_annexb(const uint8_t *d, size_t n, int length_size)
{
	Bytes out;
	if (length_size < 1 || length_size > 4)
		return out;
	size_t off = 0;
	while (off < n) {
		if (off + (size_t)length_size > n)
			return {};
		size_t sz = 0;
		for (int i = 0; i < length_size; ++i)
			sz = (sz << 8) | d[off + i];
		off += (size_t)length_size;
		if (sz == 0 || off + sz > n)
			return {};
		append_annexb_nal(out, d + off, sz);
		off += sz;
	}
	return out;
}

void append_annexb_nal(Bytes &out, const uint8_t *nal, size_t len)
{
	out.insert(out.end(), kStart4, kStart4 + 4);
	out.insert(out.end(), nal, nal + len);
}

int nal_type(NalCodec c, uint8_t b) { return c == NalCodec::H264 ? (b & 0x1F) : ((b >> 1) & 0x3F); }
bool nal_is_key(NalCodec c, int t) { return c == NalCodec::H264 ? t == 5 : (t >= 16 && t <= 23); }
bool nal_is_param_set(NalCodec c, int t)
{
	return c == NalCodec::H264 ? (t == 7 || t == 8) : (t >= 32 && t <= 34);
}

bool h264_sps_dimensions(const uint8_t *sps, size_t len, int &width, int &height)
{
	if (len < 4 || (sps[0] & 0x1F) != 7)
		return false;
	// remove os bytes de prevencao de emulacao (00 00 03)
	Bytes rbsp;
	int zeros = 0;
	for (size_t i = 1; i < len; ++i) {
		if (zeros >= 2 && sps[i] == 3) {
			zeros = 0;
			continue;
		}
		zeros = sps[i] == 0 ? zeros + 1 : 0;
		rbsp.push_back(sps[i]);
	}
	BitReader br(rbsp.data(), rbsp.size());
	int profile = (int)br.bits(8);
	br.bits(8); // constraint flags + reserved
	br.bits(8); // level
	br.ue();    // sps id
	int chroma = 1;
	static const int hi[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135};
	if (std::find(std::begin(hi), std::end(hi), profile) != std::end(hi)) {
		chroma = (int)br.ue();
		if (chroma == 3)
			br.bit();
		br.ue(); // bit depth luma
		br.ue(); // bit depth chroma
		br.bit(); // qpprime
		if (br.bit()) { // seq_scaling_matrix_present
			int lists = chroma != 3 ? 8 : 12;
			for (int i = 0; i < lists && br.ok(); ++i) {
				if (br.bit()) { // lista presente
					int size = i < 6 ? 16 : 64, last = 8, next = 8;
					for (int j = 0; j < size && br.ok(); ++j) {
						if (next != 0) {
							next = (last + br.se() + 256) % 256;
						}
						last = next == 0 ? last : next;
					}
				}
			}
		}
	}
	br.ue(); // log2_max_frame_num_minus4
	uint32_t poc = br.ue();
	if (poc == 0) {
		br.ue();
	} else if (poc == 1) {
		br.bit();
		br.se();
		br.se();
		uint32_t n = br.ue();
		for (uint32_t i = 0; i < n && i < 256 && br.ok(); ++i)
			br.se();
	}
	br.ue(); // max_num_ref_frames
	br.bit(); // gaps
	uint32_t w_mbs = br.ue() + 1, h_map = br.ue() + 1;
	uint32_t frame_mbs_only = br.bit();
	if (!frame_mbs_only)
		br.bit();
	br.bit(); // direct_8x8
	uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
	if (br.bit()) {
		cl = br.ue();
		cr = br.ue();
		ct = br.ue();
		cb = br.ue();
	}
	if (!br.ok() || w_mbs > 1024 || h_map > 1024)
		return false;
	uint32_t sub_w = (chroma == 1 || chroma == 2) ? 2 : 1;
	uint32_t sub_h = chroma == 1 ? 2 : 1;
	uint32_t unit_x = chroma == 0 ? 1 : sub_w;
	uint32_t unit_y = (chroma == 0 ? 1 : sub_h) * (2 - frame_mbs_only);
	long w = (long)w_mbs * 16 - (long)unit_x * (long)(cl + cr);
	long h = (long)(2 - frame_mbs_only) * (long)h_map * 16 - (long)unit_y * (long)(ct + cb);
	if (w <= 0 || h <= 0)
		return false;
	width = (int)w;
	height = (int)h;
	return true;
}

// ------------------------------------------------------------------------------ video
void VideoDepacketizer::set_param_sets(const Bytes &vps, const Bytes &sps, const Bytes &pps)
{
	vps_ = vps;
	sps_ = sps;
	pps_ = pps;
}

void VideoDepacketizer::reset()
{
	have_seq_ = false;
	have_au_ = false;
	au_.clear();
	au_corrupt_ = au_key_ = au_has_sps_ = au_has_pps_ = au_has_vps_ = au_gap_before_ = false;
	in_fu_ = false;
	waiting_key_ = true;
	frame_lost_ = false;
}

bool VideoDepacketizer::take_frame_lost()
{
	bool v = frame_lost_;
	frame_lost_ = false;
	return v;
}

void VideoDepacketizer::add_nal(const uint8_t *nal, size_t len)
{
	if (len == 0)
		return;
	int t = nal_type(codec_, nal[0]);
	if (nal_is_key(codec_, t))
		au_key_ = true;
	if (codec_ == NalCodec::H264) {
		au_has_sps_ = au_has_sps_ || t == 7;
		au_has_pps_ = au_has_pps_ || t == 8;
	} else {
		au_has_vps_ = au_has_vps_ || t == 32;
		au_has_sps_ = au_has_sps_ || t == 33;
		au_has_pps_ = au_has_pps_ || t == 34;
	}
	append_annexb_nal(au_, nal, len);
}

void VideoDepacketizer::abort_fragment()
{
	if (in_fu_) {
		in_fu_ = false;
		au_corrupt_ = true;
	}
}

void VideoDepacketizer::finish_au(std::vector<VideoAu> &out)
{
	if (!have_au_)
		return;
	have_au_ = false;
	if (in_fu_) {
		in_fu_ = false;
		au_corrupt_ = true;
	}
	if (au_gap_before_ && !au_key_)
		au_corrupt_ = true; // perda antes de um quadro P/B: a cadeia de referencias esta quebrada
	if (au_corrupt_) {
		++stats_.aus_corrupt;
		frame_lost_ = true;
		waiting_key_ = true;
		au_.clear();
		return;
	}
	if (au_.empty())
		return;
	if (au_key_) {
		waiting_key_ = false;
		// injeta os conjuntos de parametros do WELCOME que NAO vieram em banda (ou se perderam)
		Bytes pre;
		if (codec_ == NalCodec::Hevc && !au_has_vps_ && !vps_.empty())
			append_annexb_nal(pre, vps_.data(), vps_.size());
		if (!au_has_sps_ && !sps_.empty())
			append_annexb_nal(pre, sps_.data(), sps_.size());
		if (!au_has_pps_ && !pps_.empty())
			append_annexb_nal(pre, pps_.data(), pps_.size());
		au_.insert(au_.begin(), pre.begin(), pre.end());
	} else if (waiting_key_) {
		++stats_.aus_skipped_waiting_key;
		au_.clear();
		return;
	}
	VideoAu a;
	a.rtp_ts = au_ts_;
	a.key = au_key_;
	a.data = std::move(au_);
	a.first_arrival_ns = au_first_ns_;
	a.last_arrival_ns = au_last_ns_;
	a.packets = au_packets_;
	au_.clear();
	++stats_.aus_ok;
	out.push_back(std::move(a));
}

void VideoDepacketizer::flush(std::vector<VideoAu> &out)
{
	if (have_au_)
		au_corrupt_ = true; // sem marcador: nao ha como saber se esta completo
	finish_au(out);
}

void VideoDepacketizer::push(uint16_t seq, uint32_t ts, bool marker, const uint8_t *p, size_t len, int64_t arrival_ns,
			     std::vector<VideoAu> &out)
{
	++stats_.packets;
	bool gap = false;
	if (have_seq_) {
		uint16_t expect = (uint16_t)(last_seq_ + 1);
		if (seq != expect) {
			uint16_t diff = (uint16_t)(seq - expect);
			if (diff >= 32768)
				return; // duplicado/atrasado que escapou da reordenacao: ignora
			stats_.packets_lost += diff;
			gap = true;
		}
	}
	have_seq_ = true;
	last_seq_ = seq;

	if (have_au_ && ts != au_ts_) { // fronteira de quadro sem marcador
		if (gap)
			au_corrupt_ = true; // faltou o final do quadro anterior
		finish_au(out);
	}
	if (!have_au_) {
		have_au_ = true;
		au_ts_ = ts;
		au_.clear();
		au_corrupt_ = false;
		au_gap_before_ = gap; // perda antes do 1o pacote visto: so um IDR (que se basta) pode ser aproveitado
		au_key_ = au_has_sps_ = au_has_pps_ = au_has_vps_ = false;
		au_packets_ = 0;
		au_first_ns_ = arrival_ns;
		in_fu_ = false;
	} else if (gap) {
		au_corrupt_ = true;
		abort_fragment();
	}
	au_last_ns_ = arrival_ns;
	++au_packets_;

	if (len < 1) {
		++stats_.malformed;
		au_corrupt_ = true;
	} else if (codec_ == NalCodec::H264) {
		int t = p[0] & 0x1F;
		if (t >= 1 && t <= 23) {
			abort_fragment();
			add_nal(p, len);
		} else if (t == 24) { // STAP-A
			abort_fragment();
			size_t off = 1;
			while (off + 2 <= len) {
				size_t sz = rd16(p + off);
				off += 2;
				if (sz == 0 || off + sz > len) {
					++stats_.malformed;
					au_corrupt_ = true;
					break;
				}
				add_nal(p + off, sz);
				off += sz;
			}
		} else if (t == 28) { // FU-A
			if (len < 3) {
				++stats_.malformed;
				au_corrupt_ = true;
			} else {
				uint8_t ind = p[0], hdr = p[1];
				bool s = hdr & 0x80, e = hdr & 0x40;
				if (s) {
					abort_fragment();
					uint8_t nh = (uint8_t)((ind & 0xE0) | (hdr & 0x1F));
					if (nal_is_key(codec_, hdr & 0x1F))
						au_key_ = true;
					au_.insert(au_.end(), kStart4, kStart4 + 4);
					au_.push_back(nh);
					in_fu_ = true;
				} else if (!in_fu_) {
					++stats_.malformed; // fragmento do meio sem o inicio (perda)
					au_corrupt_ = true;
				}
				if (in_fu_) {
					au_.insert(au_.end(), p + 2, p + len);
					if (e)
						in_fu_ = false;
				}
			}
		} else {
			++stats_.nal_unsupported; // STAP-B, MTAP, FU-B...
		}
	} else { // HEVC
		if (len < 2) {
			++stats_.malformed;
			au_corrupt_ = true;
		} else {
			int t = (p[0] >> 1) & 0x3F;
			if (t < 48) {
				abort_fragment();
				add_nal(p, len);
			} else if (t == 48) { // AP
				abort_fragment();
				size_t off = 2;
				while (off + 2 <= len) {
					size_t sz = rd16(p + off);
					off += 2;
					if (sz < 2 || off + sz > len) {
						++stats_.malformed;
						au_corrupt_ = true;
						break;
					}
					add_nal(p + off, sz);
					off += sz;
				}
			} else if (t == 49) { // FU
				if (len < 4) {
					++stats_.malformed;
					au_corrupt_ = true;
				} else {
					uint8_t fu = p[2];
					bool s = fu & 0x80, e = fu & 0x40;
					int ft = fu & 0x3F;
					if (s) {
						abort_fragment();
						if (nal_is_key(codec_, ft))
							au_key_ = true;
						au_.insert(au_.end(), kStart4, kStart4 + 4);
						au_.push_back((uint8_t)((p[0] & 0x81) | (ft << 1)));
						au_.push_back(p[1]);
						in_fu_ = true;
					} else if (!in_fu_) {
						++stats_.malformed;
						au_corrupt_ = true;
					}
					if (in_fu_) {
						au_.insert(au_.end(), p + 3, p + len);
						if (e)
							in_fu_ = false;
					}
				}
			} else {
				++stats_.nal_unsupported; // PACI
			}
		}
	}
	if (marker)
		finish_au(out);
}

// ------------------------------------------------------------------------------ audio
namespace {
const int kAacRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
}

AscInfo parse_audio_specific_config(const uint8_t *d, size_t len)
{
	AscInfo a;
	if (len < 2)
		return a;
	BitReader br(d, len);
	int ot = (int)br.bits(5);
	if (ot == 31)
		ot = 32 + (int)br.bits(6);
	int idx = (int)br.bits(4);
	int rate;
	if (idx == 15)
		rate = (int)br.bits(24);
	else if (idx < 13)
		rate = kAacRates[idx];
	else
		return a;
	int ch = (int)br.bits(4);
	if (!br.ok() || rate <= 0)
		return a;
	if (ot == 5 || ot == 29) { // SBR/PS explicito: a taxa de saida e a estendida; mantemos a base
		// o decodificador do FFmpeg interpreta o restante; aqui so reportamos o basico
	}
	if (ot == 1 || ot == 2 || ot == 3 || ot == 4 || ot == 6 || ot == 7)
		a.frame_length = br.bit() ? 960 : 1024;
	a.ok = br.ok();
	a.object_type = ot;
	a.sample_rate = rate;
	a.channels = ch;
	return a;
}

Bytes make_audio_specific_config(int ot, int rate, int ch)
{
	int idx = 15;
	for (int i = 0; i < 13; ++i)
		if (kAacRates[i] == rate)
			idx = i;
	if (idx == 15 || ot < 1 || ot > 30 || ch < 0 || ch > 15)
		return {};
	uint16_t v = (uint16_t)((ot << 11) | (idx << 7) | (ch << 3));
	return Bytes{(uint8_t)(v >> 8), (uint8_t)v};
}

void AacDepacketizer::push(uint16_t seq, uint32_t ts, const uint8_t *p, size_t len, int64_t arrival_ns,
			   std::vector<AudioAu> &out)
{
	++stats_.packets;
	if (have_seq_) {
		uint16_t expect = (uint16_t)(last_seq_ + 1);
		if (seq != expect) {
			uint16_t diff = (uint16_t)(seq - expect);
			if (diff >= 32768)
				return;
			stats_.packets_lost += diff;
			lost_pending_ += diff;
		}
	}
	have_seq_ = true;
	last_seq_ = seq;
	if (len < 4) {
		++stats_.malformed;
		return;
	}
	size_t hdr_bits = rd16(p);
	if (hdr_bits == 0 || hdr_bits % 16 != 0) {
		++stats_.malformed;
		return;
	}
	size_t n = hdr_bits / 16;
	size_t data_off = 2 + n * 2;
	if (data_off > len) {
		++stats_.malformed;
		return;
	}
	std::vector<AudioAu> aus;
	size_t pos = data_off;
	for (size_t i = 0; i < n; ++i) {
		uint16_t h = rd16(p + 2 + i * 2);
		size_t sz = h >> 3; // 13 bits de tamanho
		if (sz == 0 || pos + sz > len) {
			++stats_.malformed; // AU fragmentado ou tamanho invalido
			return;
		}
		AudioAu a;
		a.rtp_ts = ts + (uint32_t)(i * (size_t)frame_length_);
		a.data.assign(p + pos, p + pos + sz);
		a.arrival_ns = arrival_ns;
		aus.push_back(std::move(a));
		pos += sz;
	}
	for (auto &a : aus) {
		++stats_.aus;
		out.push_back(std::move(a));
	}
}

int opus_packet_samples(const uint8_t *d, size_t len)
{
	if (len < 1)
		return 0;
	int config = d[0] >> 3, code = d[0] & 3;
	int frame;
	if (config < 12) {
		static const int s[4] = {480, 960, 1920, 2880};
		frame = s[config % 4];
	} else if (config < 16) {
		frame = (config % 2) ? 960 : 480;
	} else {
		static const int s[4] = {120, 240, 480, 960};
		frame = s[config % 4];
	}
	int count;
	if (code == 0)
		count = 1;
	else if (code == 1 || code == 2)
		count = 2;
	else {
		if (len < 2)
			return 0;
		count = d[1] & 0x3F;
		if (count < 1 || count > 48)
			return 0;
	}
	int total = frame * count;
	return total > 5760 ? 0 : total; // maximo de 120 ms
}

void OpusDepacketizer::push(uint16_t seq, uint32_t ts, const uint8_t *p, size_t len, int64_t arrival_ns,
			    std::vector<AudioAu> &out)
{
	++stats_.packets;
	if (have_seq_) {
		uint16_t expect = (uint16_t)(last_seq_ + 1);
		if (seq != expect) {
			uint16_t diff = (uint16_t)(seq - expect);
			if (diff >= 32768)
				return;
			stats_.packets_lost += diff;
		}
	}
	have_seq_ = true;
	last_seq_ = seq;
	if (len < 1 || len > 1275 || opus_packet_samples(p, len) == 0) {
		++stats_.malformed;
		return;
	}
	AudioAu a;
	a.rtp_ts = ts;
	a.data.assign(p, p + len);
	a.arrival_ns = arrival_ns;
	++stats_.aus;
	out.push_back(std::move(a));
}

} // namespace bdsm::bsp
