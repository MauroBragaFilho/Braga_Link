// Utilitarios SO DE TESTE: empacotadores do lado da FONTE (como o celular faz) para gerar pacotes
// RTP e conferir os desempacotadores do receptor. Nao fazem parte do plugin.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "bsp_crypto.hpp"
#include "bsp_depack.hpp"

namespace bsptest {

using bdsm::bsp::Bytes;

struct Pkt {
	Bytes payload;
	bool marker = false;
};

inline Bytes hex(const std::string &h)
{
	Bytes b;
	bdsm::bsp::hex_decode(h, b);
	return b;
}

// Annex-B construido de NALs cruas.
inline Bytes annexb(const std::vector<Bytes> &nals)
{
	Bytes out;
	for (const auto &n : nals)
		bdsm::bsp::append_annexb_nal(out, n.data(), n.size());
	return out;
}

// NAL H.264 sintetica: cabecalho + `size-1` bytes previsiveis (sem 00 00 0x para nao parecer start code).
inline Bytes fake_nal(uint8_t header, size_t size, uint8_t seed = 1)
{
	Bytes n;
	n.push_back(header);
	for (size_t i = 1; i < size; ++i)
		n.push_back((uint8_t)(0x10 + ((i * 7 + seed) % 200)));
	return n;
}

// H.264 RFC 6184 (modo 1): SPS+PPS (se houver) num STAP-A, NAL <= mtu como NAL unica, maiores em FU-A.
inline std::vector<Pkt> packetize_h264(const Bytes &annexb_au, size_t mtu = 1200, bool use_stap = true)
{
	std::vector<Bytes> nals = bdsm::bsp::split_annexb(annexb_au.data(), annexb_au.size());
	std::vector<Pkt> out;
	size_t i = 0;
	while (i < nals.size()) {
		int t = nals[i][0] & 0x1F;
		if (use_stap && t == 7 && i + 1 < nals.size() && (nals[i + 1][0] & 0x1F) == 8) {
			Pkt p;
			p.payload.push_back((uint8_t)(24 | (nals[i][0] & 0x60)));
			for (size_t k = i; k < i + 2; ++k) {
				p.payload.push_back((uint8_t)(nals[k].size() >> 8));
				p.payload.push_back((uint8_t)nals[k].size());
				p.payload.insert(p.payload.end(), nals[k].begin(), nals[k].end());
			}
			out.push_back(std::move(p));
			i += 2;
			continue;
		}
		const Bytes &n = nals[i];
		if (n.size() <= mtu) {
			Pkt p;
			p.payload = n;
			out.push_back(std::move(p));
		} else {
			uint8_t ind = (uint8_t)((n[0] & 0xE0) | 28);
			size_t off = 1;
			bool first = true;
			while (off < n.size()) {
				size_t chunk = std::min(mtu - 2, n.size() - off);
				bool last = off + chunk >= n.size();
				Pkt p;
				p.payload.push_back(ind);
				p.payload.push_back((uint8_t)((first ? 0x80 : 0) | (last ? 0x40 : 0) | (n[0] & 0x1F)));
				p.payload.insert(p.payload.end(), n.begin() + (long)off, n.begin() + (long)(off + chunk));
				out.push_back(std::move(p));
				off += chunk;
				first = false;
			}
		}
		++i;
	}
	if (!out.empty())
		out.back().marker = true;
	return out;
}

// HEVC RFC 7798: NAL <= mtu unica; maiores em FU (tipo 49). Sem AP.
inline std::vector<Pkt> packetize_hevc(const Bytes &annexb_au, size_t mtu = 1200, bool use_ap = true)
{
	std::vector<Bytes> nals = bdsm::bsp::split_annexb(annexb_au.data(), annexb_au.size());
	std::vector<Pkt> out;
	size_t i = 0;
	while (i < nals.size()) {
		int t = (nals[i][0] >> 1) & 0x3F;
		if (use_ap && t == 32 && i + 2 < nals.size()) { // VPS+SPS+PPS num AP
			Pkt p;
			p.payload.push_back((uint8_t)((nals[i][0] & 0x81) | (48 << 1)));
			p.payload.push_back(nals[i][1]);
			for (size_t k = i; k < i + 3; ++k) {
				p.payload.push_back((uint8_t)(nals[k].size() >> 8));
				p.payload.push_back((uint8_t)nals[k].size());
				p.payload.insert(p.payload.end(), nals[k].begin(), nals[k].end());
			}
			out.push_back(std::move(p));
			i += 3;
			continue;
		}
		const Bytes &n = nals[i];
		if (n.size() <= mtu) {
			Pkt p;
			p.payload = n;
			out.push_back(std::move(p));
		} else {
			size_t off = 2;
			bool first = true;
			while (off < n.size()) {
				size_t chunk = std::min(mtu - 3, n.size() - off);
				bool last = off + chunk >= n.size();
				Pkt p;
				p.payload.push_back((uint8_t)((n[0] & 0x81) | (49 << 1)));
				p.payload.push_back(n[1]);
				p.payload.push_back((uint8_t)((first ? 0x80 : 0) | (last ? 0x40 : 0) | t));
				p.payload.insert(p.payload.end(), n.begin() + (long)off, n.begin() + (long)(off + chunk));
				out.push_back(std::move(p));
				off += chunk;
				first = false;
			}
		}
		++i;
	}
	if (!out.empty())
		out.back().marker = true;
	return out;
}

// AAC-hbr RFC 3640: um ou mais AUs por pacote.
inline Bytes packetize_aac(const std::vector<Bytes> &aus)
{
	Bytes p;
	uint16_t bits = (uint16_t)(aus.size() * 16);
	p.push_back((uint8_t)(bits >> 8));
	p.push_back((uint8_t)bits);
	for (const auto &a : aus) {
		uint16_t h = (uint16_t)((a.size() << 3) & 0xFFF8);
		p.push_back((uint8_t)(h >> 8));
		p.push_back((uint8_t)h);
	}
	for (const auto &a : aus)
		p.insert(p.end(), a.begin(), a.end());
	return p;
}

} // namespace bsptest
