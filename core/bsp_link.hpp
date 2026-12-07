// Decisoes PURAS da integracao do BSP com o OBS e com o dock (sem OBS, sem Qt):
//  - interpretar o anuncio mDNS `_bsp._tcp` e o endereco manual;
//  - o que fazer ao clicar "Adicionar fonte BSP a cena atual" (reutiliza se ja existir, nao duplica,
//    nome amigavel "BSP - <aparelho>"), no mesmo estilo de core/ndi_link;
//  - o indicador de estado do BSP por celular (Desligado / Aguardando / Recebendo).
// A parte que fala com o OBS fica em src/obs_bsp_integration.*.
#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "bsp_session.hpp"
#include "mdns.hpp"
#include "util.hpp"

namespace bdsm::bsp {

constexpr const char *kBspSourceId = "bdsm_bsp_source";
constexpr const char *kBspServiceName = "_bsp._tcp.local";

// Chaves de configuracao da fonte do OBS
constexpr const char *kSettingDevice = "device";       // nome do celular escolhido na lista
constexpr const char *kSettingManual = "manual";       // "IP[:porta]" digitado
constexpr const char *kSettingLastHost = "last_host";  // ultimo IP conhecido (gravado pelo dock)
constexpr const char *kSettingLatency = "latency";     // 0 baixa / 1 equilibrado / 2 estavel
// Chave do celular no Link ("host:porta" em que foi pareado) e o `device` para o qual ela foi gravada.
// O dock grava as duas ao criar a fonte; a chave so vale enquanto `device` nao for trocado. Serve para
// achar o token mesmo depois de o IP do celular mudar (o Link guarda o token por essa chave).
constexpr const char *kSettingLinkKey = "link_key";
constexpr const char *kSettingLinkDevice = "link_device";

// Um celular anunciado por mDNS.
struct BspEndpoint {
	std::string name;      // "BDSM (Scorpio)"
	std::string host;      // IPv4
	int port = 7070;
	std::string id;        // TXT id
	int link_port = 0;     // TXT link (porta do BDSM Link; 0 = desconhecida)
	std::string state;     // TXT st: idle|live
	std::string res;       // TXT res
	bool auth_link = false;
	int version = 0;       // TXT v
};

// Interpreta uma instancia mDNS; false se faltar endereco ou porta.
bool bsp_endpoint_from_instance(const ServiceInstance &si, BspEndpoint &out);
// Todos os celulares BSP encontrados numa resposta mDNS (instancias do servico `_bsp._tcp`).
std::vector<BspEndpoint> bsp_endpoints_from(const std::vector<ServiceInstance> &instances);

// "192.168.0.20", "192.168.0.20:7070", "http://host:7071/": porta padrao 7070. false se invalido.
bool parse_bsp_endpoint(const std::string &text, Endpoint &out);

// Nome do celular sem o envoltorio "BDSM (...)", sem maiusculas e com espacos normalizados. O sufixo
// de conflito do mDNS depois do envoltorio tambem sai: o Android renomeia "BDSM (X)" para
// "BDSM (X) (2)" quando outro servico ja usa o nome, e os dois continuam sendo o celular "x".
std::string normalize_device_name(const std::string &name);

// De que lado pode estar o fabricante a mais no nivel 2 de match_device_name: o dock usa
// "fabricante modelo" quando o Android nao tem nome definido, e o anuncio BSP usa so o modelo.
enum class MakerPrefix {
	InWant,      // `want` e o nome do dock e `names` sao anuncios mDNS (BspBrowser::findByName)
	InCandidate, // `want` e o nome da fonte e `names` sao nomes do Link (DeviceManager::bspCredentials)
};

// Indice, em `names`, do nome do mesmo celular que `want` (o gravado na fonte ou no dock), ou -1.
// 1) igual depois de normalizar. Varios iguais (dois celulares com o mesmo nome, um deles renomeado
//    pelo mDNS para "(2)"): fica com o de `hosts[i] == preferred_host`; senao, com o de nome bruto
//    identico a `want` (o usuario escolheu aquele item); senao -1, nunca "o primeiro".
// 2) o mesmo nome com um FABRICANTE conhecido a mais na frente, so do lado dado por `maker`
//    ("samsung sm-s921b" x "sm-s921b"). So aceita candidato UNICO (ambiguo = -1).
int match_device_name(const std::string &want, const std::vector<std::string> &names, MakerPrefix maker,
		      const std::vector<std::string> &hosts = {}, const std::string &preferred_host = {});

// ---- botao "Adicionar fonte BSP a cena atual" -------------------------------------------------
struct ObsBspSourceInfo {
	std::string name;                // nome da fonte no OBS
	std::string device_name;         // configuracao `device`
	std::string host;                // `last_host` ou o host de `manual`
	std::vector<std::string> scenes; // cenas que a contem (qualquer nivel de grupo)
};

enum class BspAddAction {
	AlreadyInScene, // ja existe e ja esta na cena alvo: nada a fazer
	AddExisting,    // existe em outra(s) cena(s) (ou em nenhuma): reutiliza na cena alvo
	CreateNew,      // cria a fonte e adiciona
};

struct BspAddPlan {
	BspAddAction action = BspAddAction::CreateNew;
	std::string source_name;            // existente a reutilizar OU nome da nova
	std::vector<std::string> in_scenes; // onde ja esta (existente)
};

// "BSP - <aparelho>" (aparado, sem controles, <= 64 bytes; "BSP - Celular" se vazio).
std::string friendly_bsp_source_name(const std::string &device_name);

// Preferencia entre varias fontes que casam: ja na cena alvo > ja em alguma cena > ordem alfabetica.
// Casa por nome normalizado do aparelho, ou, se o nome estiver vazio na fonte, pelo host.
BspAddPlan plan_add_bsp_source(const std::string &device_name, const std::string &host, const std::string &target_scene,
			       const std::vector<ObsBspSourceInfo> &sources, const std::set<std::string> &taken_names);

// ---- indicador por celular --------------------------------------------------------------------
enum class BspIndicator { Off, Waiting, Receiving };

// `has_instance`: existe uma fonte BSP do OBS para este celular. Sem ela: Desligado. Com ela: Recebendo
// so em Receiving; qualquer outro estado (procurando, conectando, sem sinal...): Aguardando.
BspIndicator bsp_indicator(bool has_instance, SessionState state);

} // namespace bdsm::bsp
