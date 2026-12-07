// BSP: maquina de estados da sessao, heartbeat/RTT, retorno binario (feedback), decisoes do dock.
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "bsp_feedback.hpp"
#include "bsp_link.hpp"
#include "bsp_session.hpp"
#include "minitest.hpp"

using namespace bdsm::bsp;
using T = SessionAction::Type;

namespace {
bool has(const SessionActions &a, T t)
{
	for (const auto &x : a)
		if (x.type == t)
			return true;
	return false;
}
int64_t arg_of(const SessionActions &a, T t)
{
	for (const auto &x : a)
		if (x.type == t)
			return x.arg;
	return -1;
}
// leva a maquina ate Ready
void to_ready(SessionMachine &m, int64_t &t)
{
	m.start(true, t);
	m.on_tcp_connected(t += 10);
	m.on_welcome(t += 10);
}
} // namespace

TEST(bsp_session_happy_path)
{
	SessionMachine m;
	CHECK(m.state() == SessionState::Idle);
	auto a = m.start(false, 0);
	CHECK(m.state() == SessionState::Discovering);
	CHECK(has(a, T::ResolveEndpoint));
	a = m.on_endpoint_resolved(100);
	CHECK(m.state() == SessionState::Connecting);
	CHECK(has(a, T::ConnectTcp));
	a = m.on_tcp_connected(120);
	CHECK(m.state() == SessionState::Authenticating);
	CHECK(has(a, T::SendHello));
	a = m.on_welcome(150);
	CHECK(m.state() == SessionState::Ready);
	CHECK(has(a, T::SendReady) && has(a, T::StartMedia));
	m.on_media(200);
	CHECK(m.state() == SessionState::Receiving);
	CHECK(m.last_error() == SessionError::None);
	// estados nomeados (chaves de log/locale)
	CHECK(std::string(state_name(SessionState::NoSignal)) == "no_signal");
	CHECK(std::string(state_name(SessionState::Receiving)) == "receiving");
	// start com endereco conhecido pula a descoberta
	SessionMachine k;
	auto b = k.start(true, 0);
	CHECK(k.state() == SessionState::Connecting);
	CHECK(has(b, T::ConnectTcp));
	// start duplicado e ignorado; eventos fora de ordem sao ignorados
	CHECK(k.start(true, 5).empty());
	CHECK(k.on_welcome(10).empty());
	CHECK(k.on_endpoint_resolved(10).empty());
}

TEST(bsp_session_no_signal_and_recovery)
{
	SessionMachine m;
	int64_t t = 0;
	to_ready(m, t);
	m.on_media(t += 50);
	CHECK(m.state() == SessionState::Receiving);
	// 2 s sem quadros: "sem sinal"
	m.tick(t + 1900);
	CHECK(m.state() == SessionState::Receiving);
	m.tick(t + 2100);
	CHECK(m.state() == SessionState::NoSignal);
	// a midia volta: recebendo
	m.on_media(t + 2500);
	CHECK(m.state() == SessionState::Receiving);
	// sem sinal prolongado (> 8 s) com a sessao viva: reconecta com recuo
	int64_t last = t + 2500;
	m.tick(last + 2100);
	CHECK(m.state() == SessionState::NoSignal);
	auto a = m.tick(last + 8100);
	CHECK(m.state() == SessionState::Reconnecting);
	CHECK(m.last_error() == SessionError::NoMedia);
	CHECK(has(a, T::CloseTcp) && has(a, T::StopMedia));
	CHECK_EQ(arg_of(a, T::ScheduleReconnect), (int64_t)1000);
}

TEST(bsp_session_pause_does_not_reconnect)
{
	SessionMachine m;
	int64_t t = 0;
	to_ready(m, t);
	m.on_media(t);
	m.on_pause(true); // a fonte mandou STOP
	m.tick(t + 2100);
	CHECK(m.state() == SessionState::NoSignal);
	auto a = m.tick(t + 60000);
	CHECK(a.empty());
	CHECK(m.state() == SessionState::NoSignal);
	m.on_pause(false);
	m.on_media(t + 61000);
	CHECK(m.state() == SessionState::Receiving);
}

// R-3: uma sessao que caiu pausada (STOP da fonte) nao pode passar a pausa para a proxima; senao a
// nova sessao fica "Pausado" e a reconexao por silencio nunca dispara.
TEST(bsp_session_reconnect_does_not_inherit_pause)
{
	SessionMachine m;
	int64_t t = 0;
	to_ready(m, t);
	m.on_media(t);
	m.on_pause(true); // a fonte mandou STOP
	CHECK(m.paused());
	m.on_tcp_closed(t += 100); // a conexao cai com a fonte pausada
	CHECK(m.state() == SessionState::Reconnecting);
	CHECK(!m.paused());

	// o mesmo pela BYE, e a reconexao agendada tambem comeca sem pausa
	m.on_reconnect_due(true, t += 1000);
	m.on_tcp_connected(t += 10);
	m.on_welcome(t += 10);
	CHECK(m.state() == SessionState::Ready);
	m.on_media(t);
	m.on_pause(true);
	m.on_bye(t += 10);
	CHECK(!m.paused());
	m.on_pause(true); // mesmo marcada durante a espera, a pausa nao passa para a conexao nova
	m.on_reconnect_due(true, t += 1000);
	CHECK(m.state() == SessionState::Connecting);
	CHECK(!m.paused());

	// sem a pausa herdada, o silencio volta a derrubar e reconectar a sessao nova
	m.on_tcp_connected(t += 10);
	m.on_welcome(t += 10);
	m.tick(t + 5100); // Ready sem midia -> NoSignal
	CHECK(m.state() == SessionState::NoSignal);
	m.tick(t + 5100 + 8100);
	CHECK(m.state() == SessionState::Reconnecting);
	CHECK(m.last_error() == SessionError::NoMedia);
}

TEST(bsp_session_ready_without_media_becomes_no_signal_then_reconnects)
{
	SessionMachine m;
	int64_t t = 0;
	to_ready(m, t); // Ready em t=20
	m.tick(t + 4900);
	CHECK(m.state() == SessionState::Ready);
	m.tick(t + 5100);
	CHECK(m.state() == SessionState::NoSignal);
	auto a = m.tick(t + 5100 + 8100);
	CHECK(m.state() == SessionState::Reconnecting);
	CHECK(m.last_error() == SessionError::NoMedia);
	CHECK(has(a, T::ScheduleReconnect));
}

TEST(bsp_session_backoff_1_to_15_seconds_and_reset)
{
	SessionMachine m;
	m.start(true, 0);
	int64_t t = 0;
	std::vector<int64_t> delays;
	for (int i = 0; i < 7; ++i) {
		auto a = m.on_tcp_closed(t += 10);
		delays.push_back(arg_of(a, T::ScheduleReconnect));
		CHECK(m.state() == SessionState::Reconnecting);
		m.on_reconnect_due(true, t += 10);
		CHECK(m.state() == SessionState::Connecting);
	}
	CHECK(delays == (std::vector<int64_t>{1000, 2000, 4000, 8000, 15000, 15000, 15000}));
	// uma sessao que funcionou zera o recuo
	m.on_tcp_connected(t += 10);
	m.on_welcome(t += 10);
	m.on_media(t += 10);
	auto a = m.fail(SessionError::HeartbeatLost, t += 10);
	CHECK_EQ(arg_of(a, T::ScheduleReconnect), (int64_t)1000);
	CHECK(m.last_error() == SessionError::HeartbeatLost);
	// reconnect_now (botao): vai direto, sem esperar
	auto b = m.reconnect_now(true, t += 10);
	CHECK(m.state() == SessionState::Connecting);
	CHECK(has(b, T::ConnectTcp) && has(b, T::CloseTcp));
	// ... e sem endereco, volta a descobrir
	auto c = m.reconnect_now(false, t += 10);
	CHECK(m.state() == SessionState::Discovering);
	CHECK(has(c, T::ResolveEndpoint));
}

TEST(bsp_session_timeouts_and_errors)
{
	SessionMachine m;
	m.start(true, 0);
	m.tick(4900);
	CHECK(m.state() == SessionState::Connecting);
	auto a = m.tick(5100); // TCP nao abriu
	CHECK(m.state() == SessionState::Reconnecting);
	CHECK(m.last_error() == SessionError::Timeout);
	m.on_reconnect_due(true, 6100);
	m.on_tcp_connected(6200);
	CHECK(m.state() == SessionState::Authenticating);
	m.tick(6200 + 3900);
	CHECK(m.state() == SessionState::Authenticating);
	a = m.tick(6200 + 4100); // sem WELCOME em 4 s
	CHECK(m.state() == SessionState::Reconnecting);
	CHECK(m.last_error() == SessionError::Timeout);
	// AUTH: recuo longo (a credencial nao muda sozinha)
	SessionMachine n;
	n.start(true, 0);
	n.on_tcp_connected(1);
	a = n.fail(error_from_code("AUTH"), 2);
	CHECK(n.last_error() == SessionError::Auth);
	CHECK_EQ(arg_of(a, T::ScheduleReconnect), (int64_t)15000);
	CHECK(error_from_code("BUSY") == SessionError::Busy);
	CHECK(error_from_code("VERSION") == SessionError::Version);
	CHECK(error_from_code("CODEC") == SessionError::Codec);
	CHECK(error_from_code("RATE") == SessionError::Rate);
	CHECK(error_from_code("???") == SessionError::Protocol);
	CHECK(std::string(error_name(SessionError::Auth)) == "auth");
	// stop desliga tudo e e idempotente
	auto s = n.stop();
	CHECK(n.state() == SessionState::Idle);
	CHECK(has(s, T::CloseTcp));
	CHECK(n.stop().empty());
	CHECK(n.fail(SessionError::Network, 5).empty()); // desligada: nada acontece
}

TEST(bsp_session_tcp_loss_and_bye_reconnect)
{
	SessionMachine m;
	int64_t t = 0;
	to_ready(m, t);
	m.on_media(t += 5);
	auto a = m.on_bye(t += 5);
	CHECK(m.state() == SessionState::Reconnecting);
	CHECK(m.last_error() == SessionError::SourceClosed);
	CHECK(has(a, T::ScheduleReconnect));
	// o fechamento do socket depois disso nao gera outro agendamento
	CHECK(m.on_tcp_closed(t += 5).empty());
	m.on_reconnect_due(true, t += 1000);
	to_ready(m, t); // start e ignorado (nao esta Idle), mas os eventos seguintes funcionam
	CHECK(m.state() == SessionState::Ready);
}

TEST(bsp_heartbeat_rtt_and_death)
{
	HeartbeatTracker h;
	int64_t id, ts;
	CHECK(!h.due(0, id, ts)); // nao iniciado
	h.start(1000);
	CHECK(h.due(1000, id, ts));
	CHECK_EQ(id, (int64_t)1);
	CHECK_EQ(ts, (int64_t)1000);
	CHECK(!h.due(1500, id, ts)); // 1 por segundo
	CHECK(h.due(2000, id, ts));
	CHECK_EQ(id, (int64_t)2);
	CHECK(h.on_ack(1, 1040));
	CHECK(std::abs(h.rtt_ms() - 40.0) < 1e-9);
	CHECK(h.has_rtt());
	CHECK(!h.on_ack(1, 1050)); // ack repetido
	CHECK(!h.on_ack(99, 1050));
	CHECK(h.on_ack(2, 2100));
	CHECK(std::abs(h.rtt_ms() - 100.0) < 1e-9);
	CHECK(std::abs(h.srtt_ms() - (40.0 + 60.0 / 8.0)) < 1e-9);
	// morte: 5 s sem ack
	CHECK(!h.dead(2100 + 5000));
	CHECK(h.dead(2100 + 5001));
	h.start(10000);
	CHECK(!h.dead(14000));
	CHECK(h.dead(15001));
}

TEST(bsp_feedback_roundtrip)
{
	FbReport r;
	r.ts_ms = 0xA1B2C3D4u;
	r.highest_seq_v = 65535;
	r.loss_frac_v = 77;
	r.jitter_ms = 12;
	r.delay_grad_us = -1234;
	r.buffer_ms = 90;
	r.recv_kbps = 9876;
	r.loss_frac_a = 3;
	Bytes w = build_feedback_report(r);
	CHECK_EQ(w.size(), (size_t)(6 + 16));
	CHECK_EQ((int)w[0], (int)'B');
	CHECK_EQ((int)w[1], (int)'F');
	CHECK_EQ((int)w[2], 2);
	CHECK_EQ((int)w[3], 1);
	CHECK_EQ((int)w[4], 16); // len little-endian
	CHECK_EQ((int)w[5], 0);
	CHECK_EQ((int)w[6], 0xD4); // ts_ms little-endian
	FbMessage m;
	CHECK(parse_feedback(w.data(), w.size(), m));
	CHECK(m.type == FeedbackType::Report);
	CHECK_EQ(m.report.ts_ms, r.ts_ms);
	CHECK_EQ(m.report.highest_seq_v, r.highest_seq_v);
	CHECK_EQ((int)m.report.loss_frac_v, 77);
	CHECK_EQ(m.report.jitter_ms, (uint16_t)12);
	CHECK_EQ((int)m.report.delay_grad_us, -1234);
	CHECK_EQ(m.report.buffer_ms, (uint16_t)90);
	CHECK_EQ(m.report.recv_kbps, (uint16_t)9876);
	CHECK_EQ((int)m.report.loss_frac_a, 3);

	Bytes p = build_feedback_pli(0xAABBCCDDu);
	CHECK_EQ(p.size(), (size_t)10);
	CHECK(parse_feedback(p.data(), p.size(), m));
	CHECK(m.type == FeedbackType::Pli);
	CHECK_EQ(m.pli_ssrc, 0xAABBCCDDu);

	Bytes n = build_feedback_nack({0x01020304u, 500, 0x8001});
	CHECK(parse_feedback(n.data(), n.size(), m));
	CHECK(m.type == FeedbackType::Nack);
	CHECK_EQ(m.nack.ssrc, 0x01020304u);
	CHECK_EQ(m.nack.base_seq, (uint16_t)500);
	CHECK_EQ(m.nack.bitmask, (uint16_t)0x8001);

	Bytes e = build_feedback_sr_echo({1, 2, 3});
	CHECK(parse_feedback(e.data(), e.size(), m));
	CHECK(m.type == FeedbackType::SrEcho);
	CHECK_EQ(m.echo.size(), (size_t)3);
}

TEST(bsp_feedback_parser_rejects_garbage)
{
	FbMessage m;
	Bytes good = build_feedback_pli(1);
	CHECK(parse_feedback(good.data(), good.size(), m));
	Bytes b = good;
	b[0] = 'X';
	CHECK(!parse_feedback(b.data(), b.size(), m));
	b = good;
	b[2] = 1; // versao
	CHECK(!parse_feedback(b.data(), b.size(), m));
	b = good;
	b[3] = 9; // tipo desconhecido
	CHECK(!parse_feedback(b.data(), b.size(), m));
	b = good;
	b[4] = 5; // len diferente do real
	CHECK(!parse_feedback(b.data(), b.size(), m));
	b = good;
	b.pop_back(); // truncado
	CHECK(!parse_feedback(b.data(), b.size(), m));
	b = good;
	b.push_back(0); // sobra
	CHECK(!parse_feedback(b.data(), b.size(), m));
	CHECK(!parse_feedback(nullptr, 0, m));
	Bytes huge = {'B', 'F', 2, 4, 0xFF, 0xFF};
	huge.resize(6 + 65535);
	CHECK(!parse_feedback(huge.data(), huge.size(), m)); // acima do limite
	Bytes rep = build_feedback_report(FbReport());
	rep[4] = 15;
	rep.pop_back(); // REPORT com corpo de tamanho errado
	CHECK(!parse_feedback(rep.data(), rep.size(), m));
	// fuzz simples: nenhuma entrada derruba o parser
	uint32_t x = 12345;
	for (int i = 0; i < 3000; ++i) {
		Bytes f(1 + (x % 40));
		for (auto &c : f) {
			x = x * 1664525u + 1013904223u;
			c = (uint8_t)(x >> 24);
		}
		if (i % 3 == 0 && f.size() > 3) {
			f[0] = 'B';
			f[1] = 'F';
			f[2] = 2;
		}
		parse_feedback(f.data(), f.size(), m);
	}
}

// ----------------------------------------------------------------------- bsp_link
namespace {
bdsm::ServiceInstance inst(const std::string &name, const std::string &addr, int port,
			   std::map<std::string, std::string> txt = {})
{
	bdsm::ServiceInstance si;
	si.name = name;
	si.host = "phone.local";
	si.port = port;
	if (!addr.empty())
		si.addresses.push_back(addr);
	si.txt = txt;
	return si;
}
} // namespace

TEST(bsp_link_endpoint_from_mdns)
{
	auto si = inst("BDSM (Scorpio)._bsp._tcp.local", "192.168.0.20", 7070,
		       {{"v", "2"}, {"id", "abc-123"}, {"link", "8080"}, {"st", "live"}, {"auth", "link"}, {"res", "1920x1080@30"}});
	BspEndpoint e;
	CHECK(bsp_endpoint_from_instance(si, e));
	CHECK_EQ(e.name, "BDSM (Scorpio)");
	CHECK_EQ(e.host, "192.168.0.20");
	CHECK_EQ(e.port, 7070);
	CHECK_EQ(e.id, "abc-123");
	CHECK_EQ(e.link_port, 8080);
	CHECK_EQ(e.state, "live");
	CHECK(e.auth_link);
	CHECK_EQ(e.version, 2);
	// sem TXT tambem funciona
	CHECK(bsp_endpoint_from_instance(inst("BDSM (X)._bsp._tcp.local", "10.0.0.5", 9000), e));
	CHECK_EQ(e.link_port, 0);
	// sem endereco IPv4 / porta invalida / TXT hostil
	CHECK(!bsp_endpoint_from_instance(inst("A._bsp._tcp.local", "", 7070), e));
	CHECK(!bsp_endpoint_from_instance(inst("A._bsp._tcp.local", "fe80::1", 7070), e));
	CHECK(!bsp_endpoint_from_instance(inst("A._bsp._tcp.local", "10.0.0.5", 0), e));
	CHECK(bsp_endpoint_from_instance(inst("A._bsp._tcp.local", "10.0.0.5", 7070, {{"link", "abc"}, {"v", "x"}}), e));
	CHECK_EQ(e.link_port, 0);
	// lista: so o servico _bsp (ignora _bdsm) e ordena por nome
	std::vector<bdsm::ServiceInstance> all = {
		inst("Zeta._bsp._tcp.local", "10.0.0.2", 7070), inst("BDSM Link._bdsm._tcp.local", "10.0.0.3", 8080),
		inst("Alfa._bsp._tcp.local", "10.0.0.4", 7070)};
	auto eps = bsp_endpoints_from(all);
	CHECK_EQ(eps.size(), (size_t)2);
	CHECK_EQ(eps[0].name, "Alfa");
	CHECK_EQ(eps[1].name, "Zeta");
}

TEST(bsp_link_manual_endpoint)
{
	bdsm::Endpoint e;
	CHECK(parse_bsp_endpoint("192.168.0.20", e));
	CHECK_EQ(e.host, "192.168.0.20");
	CHECK_EQ(e.port, 7070);
	CHECK(parse_bsp_endpoint("192.168.0.20:7100", e));
	CHECK_EQ(e.port, 7100);
	CHECK(parse_bsp_endpoint("  http://host.lan:7071/x ", e));
	CHECK_EQ(e.host, "host.lan");
	CHECK_EQ(e.port, 7071);
	CHECK(parse_bsp_endpoint("phone.local", e));
	CHECK_EQ(e.port, 7070);
	CHECK(!parse_bsp_endpoint("", e));
	CHECK(!parse_bsp_endpoint("   ", e));
	CHECK(!parse_bsp_endpoint("1.2.3.4:0", e));
	CHECK(!parse_bsp_endpoint("1.2.3.4:99999", e));
	CHECK(!parse_bsp_endpoint("1.2.3.4:abc", e));
}

// R-5: nome gravado pelo dock x nome anunciado no mDNS `_bsp._tcp`.
TEST(bsp_link_name_matching_between_dock_and_mdns)
{
	// sufixo de conflito do mDNS (o Android renomeia "BDSM (X)" para "BDSM (X) (2)")
	CHECK_EQ(normalize_device_name("BDSM (Galaxy S20 FE) (2)"), "galaxy s20 fe");
	CHECK_EQ(normalize_device_name("BDSM (Scorpio) (12)"), "scorpio");
	CHECK_EQ(normalize_device_name(" BDSM (Scorpio) "), "scorpio");
	// parenteses que sao do proprio nome nao saem
	CHECK_EQ(normalize_device_name("BDSM (Cam (2))"), "cam (2)");
	CHECK_EQ(normalize_device_name("BDSM (2)"), "2");
	CHECK_EQ(normalize_device_name("Celular (2)"), "celular (2)");

	const auto W = MakerPrefix::InWant;
	const std::vector<std::string> mdns = {"BDSM (Scorpio)", "BDSM (Galaxy S20 FE) (2)", "BDSM (SM-S921B)"};
	CHECK_EQ(match_device_name("BDSM (Scorpio)", mdns, W), 0);
	CHECK_EQ(match_device_name("scorpio", mdns, W), 0);
	CHECK_EQ(match_device_name("BDSM (Galaxy S20 FE)", mdns, W), 1); // dock sem o sufixo
	// Android sem nome definido: o dock usa "fabricante modelo" e o anuncio BSP so o modelo
	CHECK_EQ(match_device_name("BDSM (samsung SM-S921B)", mdns, W), 2);
	CHECK_EQ(match_device_name("BDSM (Motorola)", mdns, W), -1);
	CHECK_EQ(match_device_name("", mdns, W), -1);
	// o fabricante a mais so vale do lado pedido
	CHECK_EQ(match_device_name("BDSM (SM-S921B)", {"samsung SM-S921B"}, W), -1);
	CHECK_EQ(match_device_name("BDSM (SM-S921B)", {"samsung SM-S921B"}, MakerPrefix::InCandidate), 0);
	// ... e so com fabricante conhecido, nunca "qualquer palavra" (seria a camera de outro celular)
	CHECK_EQ(match_device_name("BDSM (Mauro Galaxy S23)", {"BDSM (Galaxy S23)"}, W), -1);
	CHECK_EQ(match_device_name("BDSM (Galaxy S20 FE do Mauro)", {"BDSM (Mauro)"}, W), -1);
	CHECK_EQ(match_device_name("BDSM (samsung SM-A1)", {"BDSM (SM-A1)", "BDSM (SM-A1) (2)"}, W), -1); // dois iguais
	CHECK_EQ(match_device_name("BDSM (samsung SM-A1)", {"BDSM (Xiaomi SM-A1)"}, W), -1); // outro fabricante
	// dois celulares com o mesmo nome (o mDNS renomeou um para "(2)"): nunca "o primeiro"
	const std::vector<std::string> twins = {"BDSM (Cam)", "BDSM (Cam) (2)"};
	const std::vector<std::string> ips = {"10.0.0.5", "10.0.0.9"};
	CHECK_EQ(match_device_name("BDSM (Cam)", twins, W, ips, "10.0.0.9"), 1);   // o do ultimo IP conhecido
	CHECK_EQ(match_device_name("BDSM (Cam) (2)", twins, W, ips, "10.0.0.5"), 0); // idem
	CHECK_EQ(match_device_name("BDSM (Cam) (2)", twins, W), 1);                  // o item escolhido na lista
	CHECK_EQ(match_device_name("BDSM (Cam)", twins, W, ips, "10.0.0.7"), 0);
	CHECK_EQ(match_device_name("cam", twins, W), -1);                             // ambiguo
}

TEST(bsp_link_names_and_plan)
{
	CHECK_EQ(normalize_device_name("BDSM (Galaxy  S20 FE)"), "galaxy s20 fe");
	CHECK_EQ(normalize_device_name("  Galaxy S20 FE "), "galaxy s20 fe");
	CHECK_EQ(normalize_device_name("bdsm (Scorpio)"), "scorpio");
	CHECK_EQ(normalize_device_name(""), "");
	CHECK_EQ(friendly_bsp_source_name("Scorpio"), "BSP - Scorpio");
	CHECK_EQ(friendly_bsp_source_name("  "), "BSP - Celular");
	CHECK_EQ(friendly_bsp_source_name(std::string(100, 'x')).size(), (size_t)(6 + 64));

	std::set<std::string> taken = {"Cena 1", "Cena 2"};
	// nao existe: cria
	auto p = plan_add_bsp_source("Scorpio", "10.0.0.5", "Cena 1", {}, taken);
	CHECK(p.action == BspAddAction::CreateNew);
	CHECK_EQ(p.source_name, "BSP - Scorpio");
	// nome em uso: sufixo
	taken.insert("BSP - Scorpio");
	p = plan_add_bsp_source("Scorpio", "10.0.0.5", "Cena 1", {}, taken);
	CHECK_EQ(p.source_name, "BSP - Scorpio (2)");
	// ja existe em outra cena: reutiliza
	std::vector<ObsBspSourceInfo> src = {{"BSP - Scorpio", "BDSM (Scorpio)", "", {"Cena 2"}}};
	p = plan_add_bsp_source("Scorpio", "10.0.0.5", "Cena 1", src, taken);
	CHECK(p.action == BspAddAction::AddExisting);
	CHECK_EQ(p.source_name, "BSP - Scorpio");
	CHECK_EQ(p.in_scenes.size(), (size_t)1);
	// ja esta na cena alvo: nada a fazer
	src[0].scenes = {"Cena 2", "Cena 1"};
	p = plan_add_bsp_source("scorpio", "", "Cena 1", src, taken);
	CHECK(p.action == BspAddAction::AlreadyInScene);
	// existe mas em nenhuma cena: reutiliza
	src[0].scenes.clear();
	p = plan_add_bsp_source("Scorpio", "", "Cena 1", src, taken);
	CHECK(p.action == BspAddAction::AddExisting);
	// outro aparelho nao casa
	p = plan_add_bsp_source("Galaxy", "", "Cena 1", src, taken);
	CHECK(p.action == BspAddAction::CreateNew);
	// duas fontes do mesmo aparelho: prefere a que ja esta na cena alvo
	std::vector<ObsBspSourceInfo> two = {{"BSP - A", "Scorpio", "", {"Cena 2"}}, {"BSP - B", "Scorpio", "", {"Cena 1"}}};
	p = plan_add_bsp_source("Scorpio", "", "Cena 1", two, taken);
	CHECK(p.action == BspAddAction::AlreadyInScene);
	CHECK_EQ(p.source_name, "BSP - B");
	// fonte sem nome de aparelho (so IP manual) casa pelo host
	std::vector<ObsBspSourceInfo> byhost = {{"BSP - IP", "", "10.0.0.5", {}}};
	p = plan_add_bsp_source("Scorpio", "10.0.0.5", "Cena 1", byhost, taken);
	CHECK(p.action == BspAddAction::AddExisting);
	CHECK_EQ(p.source_name, "BSP - IP");
	p = plan_add_bsp_source("Scorpio", "10.0.0.9", "Cena 1", byhost, taken);
	CHECK(p.action == BspAddAction::CreateNew);
}

TEST(bsp_link_indicator)
{
	CHECK(bsp_indicator(false, SessionState::Receiving) == BspIndicator::Off);
	CHECK(bsp_indicator(true, SessionState::Idle) == BspIndicator::Off);
	for (auto s : {SessionState::Discovering, SessionState::Connecting, SessionState::Authenticating,
		       SessionState::Ready, SessionState::NoSignal, SessionState::Reconnecting})
		CHECK(bsp_indicator(true, s) == BspIndicator::Waiting);
	CHECK(bsp_indicator(true, SessionState::Receiving) == BspIndicator::Receiving);
}
