#!/usr/bin/env bash
# Teste de integracao LOCAL do BSP (sem OBS, sem Qt, sem FFmpeg do plugin): compila
# tools/bsp_core_client.cpp (so core/) e roda contra o simulador scripts-python/bsp_source_sim.py em
# loopback, em varios cenarios (com/sem AEAD, com perda, reordenacao, jitter). Precisa de g++, python e
# ffmpeg (o simulador o usa para gerar o video/audio de teste).
# Fase 2: compara o cenario de 3% de perda sem recuperacao (receptor da Fase 1), so com NACK, so com FEC e
# com NACK + FEC (quadros entregues de ~30*segundos esperados, maior buraco, PLIs).
# HEVC: o simulador com --codec hevc (libx265 no ffmpeg) empacota como o app; cenarios limpo, com perda e
# receptor sem HEVC (ERROR CODEC).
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
run() { # [--caps nack,fec|nack|fec|none] nome, argumentos extras do simulador
  local caps="nack,fec"
  if [ "$1" = "--caps" ]; then caps="$2"; shift 2; fi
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
  echo "=== cenario: $name ($*) caps=$caps"
  "$OUT/bsp_core_client" 127.0.0.1 "$PORT" "$TOKEN" "$SECS" "$caps" | tee "$OUT/client_$name.log"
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
# ---- 3% de perda (com reordenacao e jitter): mesma semente, receptor com e sem recuperacao (Fase 2)
PERDA="--loss 3 --reorder 5 --jitter 15 --seed 7 --bitrate-kbps 800"
run --caps none perda3_sem_recuperacao $PERDA
run --caps nack perda3_so_nack $PERDA
run --caps fec perda3_so_fec $PERDA
run perda_e_reordenacao $PERDA
run duplicados --duplicate 5 --jitter 10 --seed 3 --rtcp-sr
# ---- HEVC (H.265): o simulador empacota como o app (AP com VPS+SPS+PPS antes do IRAP, FU, RFC 7798)
# e o WELCOME leva codec "hevc" + vps; o receptor (core/) remonta e confere os NALs VCL de cada quadro.
run hevc_limpo --codec hevc
run hevc_perda $PERDA --codec hevc
# Receptor sem HEVC (caps.video=["h264"]): a fonte HEVC tem de recusar com ERROR CODEC (o app reinicia
# em H.264; o simulador so recusa).
"$PY" "$ROOT/scripts-python/bsp_source_sim.py" --token "$TOKEN" --port "$PORT" --feedback-port "$FB" \
  --width 640 --height 360 --fps 30 --bitrate-kbps 1500 --codec hevc >"$OUT/sim_hevc_sem_caps.log" 2>&1 &
pid=$!
for _ in $(seq 1 60); do
  "$PY" -c "import socket,sys; s=socket.socket(); s.settimeout(0.3); sys.exit(0 if s.connect_ex(('127.0.0.1', $PORT)) == 0 else 1)" \
    2>/dev/null && break
  sleep 0.5
done
echo "=== cenario: hevc_sem_caps (receptor so com h264)"
"$OUT/bsp_core_client" 127.0.0.1 "$PORT" "$TOKEN" 2 "nack,fec,h264only" >"$OUT/client_hevc_sem_caps.log" 2>&1
if grep -q "ERROR da fonte: CODEC" "$OUT/client_hevc_sem_caps.log"; then
  echo "receptor sem HEVC recebeu ERROR CODEC OK"
else
  echo "FALHA: receptor sem HEVC deveria receber ERROR CODEC"; cat "$OUT/client_hevc_sem_caps.log"; fail=1
fi
kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null
sleep 1
for c in hevc_limpo hevc_perda; do
  if grep -q "WELCOME: .* hevc " "$OUT/client_$c.log"; then echo "$c: WELCOME com codec hevc OK"; else echo "FALHA: $c sem WELCOME hevc"; fail=1; fi
done
campo() { grep -o "$2=[0-9.]*" "$OUT/client_$1.log" | head -n 1 | cut -d= -f2; }
esperados=$((SECS * 30))
echo "=== 3% de perda: quadros entregues de ~$esperados (30 fps x ${SECS} s)"
printf "%-24s %8s %6s %12s %5s %8s %8s\n" cenario quadros "%" maior_buraco plis nack_rec fec_rec
for c in perda3_sem_recuperacao perda3_so_nack perda3_so_fec perda_e_reordenacao; do
  q=$(campo "$c" quadros); q=${q:-0}
  printf "%-24s %8s %5s%% %10sms %5s %8s %8s\n" "$c" "$q" "$((q * 100 / esperados))" \
    "$(campo "$c" maior_intervalo)" "$(campo "$c" plis)" "$(campo "$c" nack_recuperados)" "$(campo "$c" fec_recuperados)"
done
# Com NACK + FEC, a perda de 3% nao pode derrubar a entrega como na Fase 1 (~25%): exige 80% dos quadros
# (5 sementes em 2026-12-07: 90% a 99%; o piso tem folga para a variacao de tempo do simulador em Python).
q=$(campo perda_e_reordenacao quadros)
if [ -n "$q" ] && [ $((q * 100)) -ge $((esperados * 80)) ]; then
  echo "NACK + FEC com 3% de perda: $q de ~$esperados quadros OK"
else
  echo "FALHA: NACK + FEC com 3% de perda entregou '${q:-?}' de ~$esperados quadros (minimo 80%)"; fail=1
fi
if [ "$fail" = 0 ]; then echo "TODOS OS CENARIOS OK"; else echo "HOUVE FALHAS (veja $OUT/sim_*.log)"; fi
exit $fail
