// Motor de tally independente do OBS (porta de bdsm_link/tally.py).
//
// Regra: PROGRAM > PREVIEW > OFF. Transicao em andamento (Fade etc.): ver compute_tally(). Um celular esta "na cena" quando alguma fonte
// VISIVEL da cena (incluindo cenas aninhadas e grupos) e a fonte dele (BSP ou NDI):
//  - mapeamento manual (precedencia total): nome da fonte do OBS == `mapping` do dispositivo. Com
//    mapeamento, o casamento automatico (NDI e BSP) nao e usado para aquele celular;
//  - automatico NDI: `ndi_source_name` de uma fonte `ndi_source` casa com "BDSM (<ndiStreamName>)"
//    (sem diferenciar maiusculas, tolerante a espacos, tolerante ao prefixo da maquina);
//  - automatico BSP: fonte `bdsm_bsp_source` (settings `device`, `link_key`, `link_device`; ver core/bsp_link.hpp):
//    a) pela CHAVE: `link_key` nao vazia, `link_device == device` (a chave so vale enquanto `device` nao
//       foi trocado) e `link_key` e a chave ("host:porta") de um celular da lista: e a mesma chave que o
//       dock grava ao criar a fonte. Uma fonte com chave valida casa SO com aquele celular, nunca por nome.
//       Nao depende do bspStreamName (funciona com o BSP pausado e com apps antigos);
//    b) pelo NOME, so quando a fonte nao tem chave valida (criada pelo painel do OBS, `device` trocado
//       depois, ou chave de um celular que saiu da lista): normalize_device_name(device) ==
//       normalize_device_name(bspStreamName), com o bspStreamName presente no LinkState. Nao ha outro
//       fallback (nome generico do aparelho, IP): na duvida o tally fica apagado, para nao acender o
//       celular errado.
//
// Dois celulares com o mesmo nome BSP (decisao): o mDNS renomeia um deles para "BDSM (X) (2)", mas
// normalize_device_name tira esse sufixo, entao o nome nao diz qual e qual. Por isso o casamento por NOME
// so vale quando exatamente UM celular da lista anuncia aquele bspStreamName (contando todos os da lista,
// inclusive os com mapeamento manual e os desconectados, cujo ultimo LinkState continua valendo). Com dois
// ou mais, nenhum acende por nome (ambiguo). Fontes criadas pelo dock nao tem esse problema (casam pela
// chave); para as outras, o usuario resolve com o mapeamento manual ("Fonte do OBS para o tally") ou, se
// for o MESMO celular listado duas vezes (IP antigo e novo), removendo a entrada velha. O NDI segue como
// antes (os dois acendem).
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bdsm {

// Settings de uma fonte BSP (`bdsm_bsp_source`) que o tally usa (chaves em core/bsp_link.hpp).
struct BspTallySettings {
	std::string device;      // `device`: "BDSM (<nome>)" escolhido na lista mDNS ou gravado pelo dock
	std::string link_key;    // `link_key`: chave do celular no Link ("host:porta"), gravada pelo dock
	std::string link_device; // `link_device`: o `device` para o qual `link_key` foi gravada
};

// Abstracao minima do grafo de cenas. Cenas e fontes sao identificadas por NOME:
// assim nenhum ponteiro obs_* vive fora da implementacao real.
class SceneGraph {
public:
	virtual ~SceneGraph() = default;
	virtual std::optional<std::string> program_scene() = 0;
	// Cena em preview; nullopt se fora do Modo Estudio.
	virtual std::optional<std::string> preview_scene() = 0;
	// Fontes VISIVEIS diretamente na cena (grupos ja expandidos), incluindo cenas aninhadas.
	virtual std::vector<std::string> scene_sources(const std::string &scene) = 0;
	virtual bool is_scene(const std::string &source) = 0;
	// `ndi_source_name` se a fonte for do tipo `ndi_source`; senao nullopt.
	virtual std::optional<std::string> ndi_name_of(const std::string &source) = 0;
	// Settings `device`/`link_key`/`link_device` se a fonte for do tipo `bdsm_bsp_source`; senao nullopt.
	// Padrao: nullopt (grafo sem fontes BSP).
	virtual std::optional<BspTallySettings> bsp_settings_of(const std::string & /*source*/) { return std::nullopt; }
	// Ha uma transicao de cena em andamento (canal de saida 0 do OBS)? Padrao: nao.
	virtual bool transition_active() { return false; }
	// Cena de ORIGEM (a que esta saindo) da transicao em andamento; nullopt se desconhecida.
	virtual std::optional<std::string> transition_from_scene() { return std::nullopt; }
};

// Espacos colapsados, aparado, sem diferenca de caixa (ASCII + Latin-1/Latin Ext-A basico).
std::string norm(const std::string &s);

// "BDSM (<ndiStreamName>)" ou nullopt se vazio.
std::optional<std::string> expected_ndi_name(const std::optional<std::string> &ndi_stream_name);

struct TallyTarget {
	std::string key;                            // chave do celular no Link ("host:porta")
	std::optional<std::string> ndi_stream_name; // LinkState.ndiStreamName (nullopt = NDI desligado)
	std::string mapping;                        // "" = automatico
	std::optional<std::string> bsp_stream_name; // LinkState.bspStreamName (nullopt = BSP desligado ou app antigo)
};

// O nome NDI de uma fonte do OBS (`ndi_source_name`, ex.: "OUTRO-PC (Galaxy A51)") corresponde ao
// aparelho cujo `ndiStreamName` e "Galaxy A51"? Exato "BDSM (nome)" ou so o "(nome)" final
// (prefixo da maquina livre; sem diferenciar maiusculas, tolerante a espacos).
bool ndi_name_matches_stream(const std::string &obs_ndi_name, const std::string &ndi_stream_name);

// Resultado por celular: "PROGRAM" | "PREVIEW" | "OFF".
//
// Transicao em andamento (decisao documentada): quem esta na cena de ORIGEM continua PROGRAM
// (ainda esta no ar ate a transicao terminar); quem so esta na cena de DESTINO fica PREVIEW e vira
// PROGRAM quando a transicao termina (o OBS ja reporta o destino como "cena do programa" no
// inicio da transicao). Sem informacao confiavel da origem (nao resolvivel por nome, p. ex. copia
// privada do Modo Estudio com duplicacao de cenas), usa a regra normal.
std::map<std::string, std::string> compute_tally(SceneGraph &graph, const std::vector<TallyTarget> &targets);

// Alerta de bateria baixa: dispara UMA vez ao cair abaixo de `low` e so rearma
// depois de subir a `rearm` (histerese; evita repeticao com 19/20/19).
class BatteryAlert {
public:
	explicit BatteryAlert(int low = 20, int rearm = 25) : low_(low), rearm_(rearm) {}
	bool update(int level);
	bool alerted() const { return alerted_; }

private:
	int low_, rearm_;
	bool alerted_ = false;
};

} // namespace bdsm
