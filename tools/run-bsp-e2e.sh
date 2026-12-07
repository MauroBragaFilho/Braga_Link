#!/usr/bin/env bash
# Teste de integracao LOCAL do BSP (sem OBS, sem Qt, sem FFmpeg do plugin): compila
# tools/bsp_core_client.cpp (so core/) e roda contra o simulador scripts-python/bsp_source_sim.py em
# loopback, em varios cenarios (com/sem AEAD, com perda, reordenacao, jitter). Precisa de g++, python e
# ffmpeg (o simulador o usa para gerar o video/audio de teste).
# Uso: tools/run-bsp-e2e.sh [segundos_por_cenario=6]
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CXX="${CXX:-g++}"
export PATH="$(dirname "$(command -v "$CXX")"):$PATH"
SECS="${1:-6}"
OUT="$ROOT/build_core_tests"
mkdir -p "$OUT"
LIBS=""
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) LIBS="-lws2_32 -lbcrypt -lcrypt32" ;; esac
"$CXX" -std=c++17 -Wall -Wextra -O1 -I"$ROOT/core" "$ROOT/tools/bsp_core_client.cpp" \
  "$ROOT"/core/*.cpp \
  -o "$OUT/bsp_core_client" $LIBS || exit 1

PY="${PYTHON:-python}"
TOKEN="e2e-token-0123456789abcdef"
PORT=17070
FB=17071
fail=0
run() { # nome, argumentos extras do simulador
  local name="$1"; shift
  "$PY" "$ROOT/scripts-python/bsp_source_sim.py" --token "$TOKEN" --port "$PORT" --feedback-port "$FB" \
    --width 640 --height 360 --fps 30 --bitrate-kbps 1500 --audio-bitrate-kbps 64 "$@" >"$OUT/sim_$name.log" 2>&1 &
  local pid=$!
  # espera o servidor de controle subir (o simulador gera a midia com o ffmpeg antes)
  for _ in $(seq 1 60); do
    "$PY" - <<PYEOF 2>/dev/null && break
import socket,sys
s=socket.socket(); s.settimeout(0.3)
try:
    s.connect(("127.0.0.1", $PORT)); s.close()
except Exception:
    sys.exit(1)
PYEOF
    sleep 0.5
  done
  echo "=== cenario: $name ($*)"
  "$OUT/bsp_core_client" 127.0.0.1 "$PORT" "$TOKEN" "$SECS" | tee "$OUT/client_$name.log"
  [ "${PIPESTATUS[0]}" = 0 ] || fail=1
  kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null
  sleep 1
}
run aead_limpo
# O cliente usa o preset "Baixa latencia" (piso 40 ms) e o simulador anuncia latencyMs=40, como o app:
# sem perda, o atraso tem de ficar abaixo de 80 ms (com latencyMs=80 o preset ficava travado em 80).
atraso=$(grep -o "atraso=[0-9]*ms" "$OUT/client_aead_limpo.log" | tail -n 1 | tr -dc "0-9")
if [ -n "$atraso" ] && [ "$atraso" -lt 80 ]; then
  echo "preset Low: atraso alvo ${atraso} ms (WELCOME latencyMs=40) OK"
else
  echo "FALHA: preset Low deveria ficar abaixo de 80 ms, ficou em '${atraso:-?}' ms"; fail=1
fi
run sem_aead --no-aead
run perda_e_reordenacao --loss 3 --reorder 5 --jitter 15 --seed 7 --bitrate-kbps 800
run duplicados --duplicate 5 --jitter 10 --seed 3 --rtcp-sr
if [ "$fail" = 0 ]; then echo "TODOS OS CENARIOS OK"; else echo "HOUVE FALHAS (veja $OUT/sim_*.log)"; fi
exit $fail
