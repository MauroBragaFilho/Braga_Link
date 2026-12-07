// Nomes de fonte do OBS criados pelo dock, neutros quanto ao transporte (BSP ou NDI): logica PURA
// (sem OBS, sem Qt). Usados por core/bsp_link ("BSP - <aparelho>") e por core/ndi_link
// ("BDSM - <aparelho>"); por isso nao ficam em nenhum dos dois.
#pragma once

#include <set>
#include <string>

namespace bdsm {

// "BDSM - <aparelho>" (aparado, sem caracteres de controle, <= 64 caracteres); "BDSM - Celular" se vazio.
std::string friendly_source_name(const std::string &device_name);

// `base` se livre; senao "base (2)", "base (3)"... (comparacao exata, como o OBS).
std::string unique_source_name(const std::string &base, const std::set<std::string> &taken);

} // namespace bdsm
