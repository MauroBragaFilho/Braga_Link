#!/usr/bin/env bash
# syntax-check.sh - verificacao de SINTAXE (g++ -fsyntax-only; nada e linkado) da camada
# OBS/Qt/FFmpeg do plugin, para PCs sem MSVC/Qt/OBS instalados.
#
# Uso:   tools/syntax-check.sh src/obs_scene_graph.cpp [outro.cpp ...]
#        (aceita .cpp e .hpp; .hpp e compilado como C++ via "-x c++"; caminhos relativos ao
#         repo ou absolutos; roda de qualquer pasta)
# Saida: avisos/erros do g++ (arquivo:linha: mensagem). Codigo de saida 0 = todos OK.
#
# Cache de headers (fora do repo), variavel BDSM_HDR_CACHE; deve conter:
#   obs/libobs/**, obs/frontend/api/obs-frontend-api.h   (OBS 32.2.2, github.com/obsproject/obs-studio)
#   fake/obsconfig.h                                      (obsconfig.h de mentira)
#   deps/include/libavcodec|libavutil|libswscale|libswresample|libavformat   (FFmpeg n8.1.2, obs-deps 2026-07-15)
#   qt/include/QtCore|QtGui|QtWidgets|QtNetwork|QtConcurrent                 (Qt 6.11.1, obs-deps-qt6 2026-07-15)
#
# Notas:
#  - Q_OBJECT/moc nao e necessario para -fsyntax-only (nada e linkado). Os headers gerados pelo
#    moc/uic nao existem; se algum .cpp incluir "moc_*.h"/"ui_*.h" isso falhara (nao e o caso).
#  - Os headers do Qt sao os do build MSVC do obs-deps; o g++/MinGW os aceita (Q_CC_GNU/Q_OS_WIN),
#    sem -fpermissive. -DUNICODE -D_UNICODE e -DWIN32_LEAN_AND_MEAN espelham o que o OBS/Qt usam no Windows.
#  - Os headers externos entram como -isystem (avisos deles sao suprimidos); os do repo, nao.
#  - Para reconstruir o cache em outra maquina: python tools/fetch-syntax-headers.py [pasta_destino]
#  - Variaveis opcionais: CXX (padrao g++), BDSM_EXTRA_FLAGS (flags extras, ex.: -Wpedantic).
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CACHE="${BDSM_HDR_CACHE:-$HOME/.cache/bdsm-link-headers}"
CXX="${CXX:-g++}"

if [ "$#" -eq 0 ]; then
  echo "uso: $0 arquivo.cpp|arquivo.hpp [...]" >&2
  exit 2
fi
if [ ! -d "$CACHE/obs/libobs" ]; then
  echo "BDSM_HDR_CACHE invalido ou incompleto: $CACHE" >&2
  exit 2
fi

SYS=(
  -isystem "$CACHE/fake"
  -isystem "$CACHE/obs/libobs"
  -isystem "$CACHE/obs/frontend/api"
  -isystem "$CACHE/deps/include"
  -isystem "$CACHE/qt/include"
  -isystem "$CACHE/qt/include/QtCore"
  -isystem "$CACHE/qt/include/QtGui"
  -isystem "$CACHE/qt/include/QtWidgets"
  -isystem "$CACHE/qt/include/QtNetwork"
  -isystem "$CACHE/qt/include/QtConcurrent"
)
INC=(-I"$ROOT/core" -I"$ROOT/src")
DEFS=(-DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS
      -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB -DQT_NETWORK_LIB)

rc=0
for f in "$@"; do
  case "$f" in /*|[A-Za-z]:*) p="$f" ;; *) p="$ROOT/$f" ;; esac
  [ -f "$p" ] || { echo "nao encontrado: $f" >&2; rc=1; continue; }
  lang=()
  case "$p" in *.hpp|*.h) lang=(-x c++ -Wno-pragma-once-outside-header) ;; esac
  echo "== $f"
  "$CXX" -std=c++17 -fsyntax-only -Wall -Wextra "${DEFS[@]}" "${INC[@]}" "${SYS[@]}" \
    ${BDSM_EXTRA_FLAGS:-} "${lang[@]}" "$p" || rc=1
done
exit $rc
