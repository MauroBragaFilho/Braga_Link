// Cliente de TESTE de integracao do core/ do BSP (sem Qt, sem OBS, sem FFmpeg): fala o protocolo REAL
// (TCP de controle + UDP de midia) com a fonte/simulador (scripts-python/bsp_source_sim.py) usando
// SOMENTE as classes de core/: prova HMAC, WELCOME, AEAD (CNG no Windows), reordenacao, desempacotadores,
// jitter buffer, SR, heartbeat/RTT, PLI e REPORT. Nao decodifica o video (confere o Annex-B).
//
// Compilar e rodar tudo:  tools/run-bsp-e2e.sh     (sobe o simulador, roda o cliente, confere)
// Uso direto:  bsp_core_client HOST PORTA TOKEN [segundos=6] [caps=nack,fec | nack | fec | none][,h264only]
//   caps: o que o cliente anuncia no HELLO (Fase 2); "none" reproduz o receptor da Fase 1 (linha de base).
//   "h264only" anuncia caps.video=["h264"] (receptor sem HEVC: a fonte HEVC tem de responder ERROR CODEC).
// Codigo de saida 0 = quadros e audio chegaram sem falha de autenticacao.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
// sem NOMINMAX, o windows.h (via winsock2.h) define min/max como macros e quebra std::min/std::max
// dos cabecalhos do core (bsp_jitter.hpp, util.hpp) no MSVC: erro C2589
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define INVALID_SOCKET (-1)
#define CLOSESOCK close
#endif

#include "bsp_pipeline.hpp"
#include "bsp_session.hpp"

using namespace bdsm::bsp;

static int64_t steady_ns()
{
	return (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static bool wait_readable(sock_t a, sock_t b, int ms, bool &ra, bool &rb)
{
	fd_set fds;
	FD_ZERO(&fds);
	FD_SET(a, &fds);
	if (b != INVALID_SOCKET)
		FD_SET(b, &fds);
	timeval tv;
	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	sock_t mx = (b != INVALID_SOCKET && b > a) ? b : a;
	int r = select((int)mx + 1, &fds, nullptr, nullptr, &tv);
	ra = r > 0 && FD_ISSET(a, &fds);
	rb = r > 0 && b != INVALID_SOCKET && FD_ISSET(b, &fds);
	return r >= 0;
}

int main(int argc, char **argv)
{
	if (argc < 4) {
		std::fprintf(stderr, "uso: %s HOST PORTA TOKEN [segundos]\n", argv[0]);
		return 2;
	}
	const std::string host = argv[1];
	const int port = std::atoi(argv[2]);
	const std::string token = argv[3];
	const int seconds = argc > 4 ? std::atoi(argv[4]) : 6;
	const std::string caps = argc > 5 ? argv[5] : "nack,fec";
	const bool want_nack = caps.find("nack") != std::string::npos;
	const bool want_fec = caps.find("fec") != std::string::npos;
	const bool h264_only = caps.find("h264only") != std::string::npos;
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
	auto crypto = make_default_crypto();
	std::printf("crypto: %s\n", crypto->name());

	// ---- UDP de midia
	sock_t udp = socket(AF_INET, SOCK_DGRAM, 0);
	sockaddr_in la = {};
	la.sin_family = AF_INET;
	la.sin_addr.s_addr = htonl(INADDR_ANY);
	la.sin_port = 0;
	if (bind(udp, (sockaddr *)&la, sizeof la) != 0) {
		std::fprintf(stderr, "bind UDP falhou\n");
		return 1;
	}
	socklen_t ll = sizeof la;
	getsockname(udp, (sockaddr *)&la, &ll);
	const int udp_port = ntohs(la.sin_port);
	int rcvbuf = 4 * 1024 * 1024;
	setsockopt(udp, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvbuf, sizeof rcvbuf);

	// ---- TCP de controle
	sock_t tcp = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in sa = {};
	sa.sin_family = AF_INET;
	sa.sin_port = htons((unsigned short)port);
	inet_pton(AF_INET, host.c_str(), &sa.sin_addr);
	if (connect(tcp, (sockaddr *)&sa, sizeof sa) != 0) {
		std::fprintf(stderr, "connect TCP falhou\n");
		return 1;
	}
	int one = 1;
	setsockopt(tcp, IPPROTO_TCP, 1 /*TCP_NODELAY*/, (const char *)&one, sizeof one);

	Bytes kt = derive_kt(*crypto, token);
	HelloMsg h;
	h.client_id = "obs-e2e-test";
	h.client_name = "bsp_core_client";
	h.nonce.assign(kNonceLen, 0);
	crypto->random_bytes(h.nonce.data(), h.nonce.size());
	h.udp_port = udp_port;
	h.caps.nack = want_nack;
	h.caps.fec = want_fec;
	if (h264_only)
		h.caps.video = {"h264"};
	h.proof = hello_proof(*crypto, kt, h.nonce);
	std::string hello = build_hello(h);
	send(tcp, hello.data(), (int)hello.size(), 0);

	LineFramer framer;
	std::vector<std::string> lines;
	Welcome welcome;
	bool got_welcome = false;
	int64_t t0 = steady_ns();
	while (!got_welcome && steady_ns() - t0 < 5 * kNsPerSec) {
		bool rt, ru;
		wait_readable(tcp, INVALID_SOCKET, 100, rt, ru);
		if (!rt)
			continue;
		char buf[4096];
		int n = recv(tcp, buf, sizeof buf, 0);
		if (n <= 0) {
			std::fprintf(stderr, "controle fechado antes do WELCOME\n");
			return 1;
		}
		framer.feed(buf, (size_t)n, lines);
		for (const auto &l : lines) {
			ControlMessage m;
			ParseResult pr = parse_control_line(l, m);
			if (pr.status == ParseStatus::Ok && m.type == MsgType::Error) {
				std::fprintf(stderr, "ERROR da fonte: %s\n", m.error.code.c_str());
				return 1;
			}
			if (pr.status == ParseStatus::Ok && m.type == MsgType::Welcome) {
				welcome = m.welcome;
				got_welcome = true;
			}
		}
		lines.clear();
	}
	if (!got_welcome) {
		std::fprintf(stderr, "sem WELCOME\n");
		return 1;
	}
	std::printf("WELCOME: %dx%d %s aead=%d feedbackPort=%d latencyMs=%d nack=%d fecK=%d\n", welcome.video.width,
		    welcome.video.height, welcome.video.codec.c_str(), welcome.net.aead ? 1 : 0, welcome.net.feedback_port,
		    welcome.net.latency_ms, welcome.net.nack ? 1 : 0, welcome.net.fec_k);
	const bool hevc = video_codec_from(welcome.video.codec) == VideoCodec::Hevc;
	if (hevc && welcome.video.vps.empty())
		std::printf("WELCOME HEVC sem vps (o receptor espera os parametros no fluxo)\n");

	if (!welcome.source_proof.empty()) { // prova mutua da fonte (auth.proof)
		bool good = constant_time_equal(welcome_proof(*crypto, kt, h.nonce, welcome.nonce), welcome.source_proof);
		std::printf("prova da fonte: %s\n", good ? "ok" : "INVALIDA");
		if (!good)
			return 1;
	} else {
		std::printf("prova da fonte: ausente\n");
	}

	PipelineConfig cfg;
	cfg.welcome = welcome;
	cfg.nonce_r = h.nonce;
	cfg.kt = welcome.net.aead ? kt : Bytes();
	cfg.preset = LatencyPreset::Low;
	ReceiverPipeline pl(*crypto, cfg);
	if (!pl.ok()) {
		std::fprintf(stderr, "pipeline: %s\n", pl.error().c_str());
		return 1;
	}
	std::string ready = build_ready(udp_port);
	send(tcp, ready.data(), (int)ready.size(), 0);

	sockaddr_in fb = sa;
	fb.sin_port = htons((unsigned short)welcome.net.feedback_port);

	HeartbeatTracker hb;
	hb.start(0);
	std::vector<TimedVideo> v;
	std::vector<TimedAudio> a;
	uint64_t frames = 0, keys = 0, audio = 0, bad_au = 0, plis = 0, reports = 0, srs = 0, hbs_rx = 0, nack_msgs = 0;
	std::vector<FbNack> nacks;
	int64_t last_video_pts_ns = 0, max_gap_ms = 0, first_ns = steady_ns();
	char ubuf[2048];
	const int64_t end_ns = first_ns + (int64_t)seconds * kNsPerSec;
	while (steady_ns() < end_ns) {
		bool rt, ru;
		wait_readable(tcp, udp, 2, rt, ru);
		int64_t now = steady_ns();
		if (ru) {
			for (int i = 0; i < 256; ++i) {
				fd_set fds;
				FD_ZERO(&fds);
				FD_SET(udp, &fds);
				timeval tv = {0, 0};
				if (select((int)udp + 1, &fds, nullptr, nullptr, &tv) <= 0)
					break;
				int n = recv(udp, ubuf, sizeof ubuf, 0);
				if (n <= 0)
					break;
				pl.on_datagram((const uint8_t *)ubuf, (size_t)n, steady_ns());
			}
		}
		if (rt) {
			char buf[4096];
			int n = recv(tcp, buf, sizeof buf, 0);
			if (n <= 0) {
				std::printf("controle fechado pela fonte\n");
				break;
			}
			framer.feed(buf, (size_t)n, lines);
			for (const auto &l : lines) {
				ControlMessage m;
				if (parse_control_line(l, m).status != ParseStatus::Ok)
					continue;
				int64_t ms = (now - first_ns) / kNsPerMs;
				if (m.type == MsgType::Heartbeat) {
					std::string ack = build_heartbeat_ack(m.heartbeat.id, m.heartbeat.ts);
					send(tcp, ack.data(), (int)ack.size(), 0);
					++hbs_rx;
				} else if (m.type == MsgType::HeartbeatAck) {
					hb.on_ack(m.heartbeat.id, ms);
				} else if (m.type == MsgType::Sr) {
					pl.on_sr(m.sr);
					++srs;
				}
			}
			lines.clear();
		}
		now = steady_ns();
		v.clear();
		a.clear();
		pl.poll(now, v, a);
		for (const auto &tv : v) {
			auto nals = split_annexb(tv.au.data.data(), tv.au.data.size());
			bool vcl = false;
			for (const auto &n : nals) {
				// H.264: fatia (1) ou IDR (5); HEVC: tipos VCL 0..31 (cabecalho de 2 bytes)
				if (hevc)
					vcl = vcl || (n.size() >= 2 && nal_type(NalCodec::Hevc, n[0]) <= 31);
				else
					vcl = vcl || nal_type(NalCodec::H264, n[0]) == 1 || nal_type(NalCodec::H264, n[0]) == 5;
			}
			if (!vcl)
				++bad_au;
			++frames;
			keys += tv.au.key ? 1 : 0;
			if (last_video_pts_ns) {
				int64_t gap = (now - last_video_pts_ns) / kNsPerMs;
				if (gap > max_gap_ms)
					max_gap_ms = gap;
			}
			last_video_pts_ns = now;
		}
		audio += a.size();
		int64_t ms = (now - first_ns) / kNsPerMs;
		int64_t id, ts;
		if (hb.due(ms, id, ts)) {
			std::string m = build_heartbeat(id, ts);
			send(tcp, m.data(), (int)m.size(), 0);
		}
		pl.set_rtt_ms(hb.srtt_ms());
		if (welcome.net.feedback_port > 0) {
			nacks.clear();
			pl.take_nacks(now, nacks);
			for (const auto &nk : nacks) {
				Bytes p = build_feedback_nack(nk);
				sendto(udp, (const char *)p.data(), (int)p.size(), 0, (sockaddr *)&fb, sizeof fb);
				++nack_msgs;
			}
			if (pl.take_pli_request(now)) {
				Bytes p = build_feedback_pli(pl.video_ssrc());
				sendto(udp, (const char *)p.data(), (int)p.size(), 0, (sockaddr *)&fb, sizeof fb);
				++plis;
			}
			FbReport r;
			if (pl.take_report(now, r)) {
				Bytes p = build_feedback_report(r);
				sendto(udp, (const char *)p.data(), (int)p.size(), 0, (sockaddr *)&fb, sizeof fb);
				++reports;
			}
		}
	}
	std::string bye = build_bye();
	send(tcp, bye.data(), (int)bye.size(), 0);
	PipelineStats st = pl.stats(steady_ns());
	std::printf("RESULTADO: quadros=%llu (chaves=%llu, invalidos=%llu) audio=%llu video_perdidos=%llu corrompidos=%llu "
		    "auth_falhas=%llu replays=%llu jitter=%.1fms atraso=%.0fms kbps=%u fps=%u plis=%llu reports=%llu srs=%llu "
		    "hb_rx=%llu rtt=%.1fms maior_intervalo=%lldms relogio_comum=%d\n",
		    (unsigned long long)frames, (unsigned long long)keys, (unsigned long long)bad_au, (unsigned long long)audio,
		    (unsigned long long)st.video_lost, (unsigned long long)st.frames_corrupt, (unsigned long long)st.auth_failures,
		    (unsigned long long)st.replays, st.jitter_ms, st.delay_ms, st.kbps, st.fps, (unsigned long long)plis,
		    (unsigned long long)reports, (unsigned long long)srs, (unsigned long long)hbs_rx, hb.srtt_ms(),
		    (long long)max_gap_ms, st.shared_clock ? 1 : 0);
	std::printf("RECUPERACAO: nack=%d fec=%d nack_pacotes=%llu nack_msgs=%llu nack_recuperados=%llu fec_pacotes=%llu "
		    "fec_recuperados=%llu fec_irrecuperaveis=%llu\n",
		    st.nack ? 1 : 0, st.fec ? 1 : 0, (unsigned long long)st.nack_packets, (unsigned long long)nack_msgs,
		    (unsigned long long)st.nack_recovered, (unsigned long long)st.fec_packets,
		    (unsigned long long)st.fec_recovered, (unsigned long long)st.fec_unrecoverable);
	CLOSESOCK(tcp);
	CLOSESOCK(udp);
	bool ok = frames >= 10 && audio >= 10 && st.auth_failures == 0 && bad_au == 0;
	std::printf(ok ? "OK\n" : "FALHA\n");
	return ok ? 0 : 1;
}
