// Fonte do OBS "BDSM (BSP)" (id `bdsm_bsp_source`): recebe video H.264/HEVC + audio AAC/Opus do
// celular pelo protocolo BSP v2 e entrega ao OBS como fonte ASSINCRONA de video e audio.
//
// Registro: register_bsp_source() em obs_module_load. Cada instancia da fonte tem uma BspSession
// (src/bsp_stream_session.*) criada na thread da UI e uma thread de midia propria.
#pragma once

namespace bdsm_qt {

// Chamar em obs_module_load (thread principal do OBS).
void register_bsp_source();

} // namespace bdsm_qt
