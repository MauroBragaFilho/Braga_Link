// Integracao do dock com a fonte "BDSM (BSP)" do OBS (libobs + obs-frontend-api): listar as fontes
// BSP existentes, criar ou reutilizar a fonte de um celular na cena atual (sem duplicar). Chamar SEMPRE
// da thread da UI. A decisao (criar/reutilizar) e pura: core/bsp_link. Nenhum ponteiro obs_* escapa e
// toda referencia obtida e liberada com obs_source_release.
#pragma once

#include <set>
#include <string>
#include <vector>

#include "bsp_link.hpp"

namespace bdsm_qt {

struct ObsBspScan {
	std::string target_scene;                           // cena atual (no Modo Estudio: a de preview)
	std::vector<bdsm::bsp::ObsBspSourceInfo> sources;   // fontes `bdsm_bsp_source` existentes
	std::set<std::string> taken_names;                  // nomes de todas as fontes e cenas
};

ObsBspScan scan_bsp();

struct BspAddOutcome {
	bool ok = false;
	bdsm::bsp::BspAddAction action = bdsm::bsp::BspAddAction::CreateNew;
	std::string source_name;
	std::string target_scene;
	std::string error_key; // chave de locale quando !ok: BdsmLink.Err.*
};

// Executa bdsm::bsp::plan_add_bsp_source na cena alvo. `device_name`: nome do aparelho no dock;
// `host`: IP do celular (gravado como `last_host` ao criar a fonte).
// `link_key`: chave do celular no Link ("host:porta"), gravada na fonte nova para achar o token mesmo
// depois de o IP mudar.
BspAddOutcome add_bsp_source_for(const std::string &device_name, const std::string &host, const std::string &link_key = {});

} // namespace bdsm_qt
