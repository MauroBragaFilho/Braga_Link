#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Simulador da FONTE (o celular) do protocolo BSP v2, para testar o receptor
(plugin do OBS / Braga Link) sem celular.  Somente biblioteca padrao (Python 3.12)
mais o ffmpeg (executavel externo) para gerar a midia de teste.

O que faz: escuta no TCP (controle, porta 7070), autentica o receptor (prova HMAC),
responde WELCOME, espera READY e passa a enviar video H.264 + audio AAC em RTP/UDP
(com AES-128-GCM opcional, implementado aqui em Python puro), ouve o retorno UDP
(REPORT/NACK/PLI) e, opcionalmente, anuncia-se por mDNS (`_bsp._tcp.local`). Fase 2: atende NACK
(anel de retransmissao de 250 ms, teto de 15%) e gera FEC XOR (PT 98) sob demanda, como o app.

EXEMPLOS
  # servidor + mDNS, com token de teste (o receptor usa o mesmo token)
  python bsp_source_sim.py --token meu-token --mdns --name Scorpio

  # sem criptografia, com 3% de perda e jitter de ate 20 ms (reproduzivel)
  python bsp_source_sim.py --token meu-token --no-aead --loss 3 --jitter 20 --seed 7

  # HEVC (libx265 no ffmpeg), empacotado como o app: AP com VPS+SPS+PPS antes do IRAP, FU (RFC 7798)
  python bsp_source_sim.py --token meu-token --codec hevc

  # gerar uma captura binaria deterministica (sem rede) para testes do receptor
  python bsp_source_sim.py --dump-capture ..\\tests\\data --capture-name bsp_capture_aead \\
      --token test-token-0123456789abcdef --frames 45 --width 320 --height 180 --fps 15 \\
      --bitrate-kbps 150 --audio-bitrate-kbps 32 --seed 1

  python bsp_source_sim.py --selftest          # vetores NIST/RFC; codigo 0 = ok
  python bsp_source_sim.py --verify-capture ..\\tests\\data\\bsp_capture_aead   # confere uma captura

DECISOES DE PROJETO (o receptor C++ segue exatamente estas; onde a spec e ambigua vale isto)
 1. Kt = SHA-256(token UTF-8), 32 bytes. proof = base64(HMAC-SHA256(Kt, nonceR(16 bytes) ||
    "BSP-HELLO")). Variante legada com "HELLO" aceita (so loga aviso). O simulador guarda so
    o Kt; `--no-auth` aceita qualquer HELLO. clientId livre.
 2. AEAD (quando WELCOME.net.aead=true E HELLO.caps.aead=true): HKDF-SHA256 (RFC 5869),
    ikm=Kt, salt=nonceR||nonceS (32 bytes), info="BSP v2 key"||sessionId (u32 big-endian),
    L=20: K=OKM[0:16] (AES-128), salt32=OKM[16:20]. Nonce GCM de 12 bytes =
    salt32 || ssrc(u32 BE) || extseq(u32 BE), extseq = rollover*65536 + seq (rollover conta
    cada volta do seq de 16 bits por SSRC, comecando em 0 no primeiro pacote enviado).
    AAD = os 12 bytes do cabecalho RTP. Datagrama = RTP(12) || ciphertext || tag(16).
 3. SR (formato do app BDSM, spec 0.1 item 5): a cada 1 s PELO CANAL DE CONTROLE:
    {"type":"SR","ntpSec":N,"ntpFrac":N,"video":{"ssrc","rtp","packets","octets"},"audio":{...}}
    (NTP de 64 bits; `rtp` = timestamp RTP do fluxo nesse instante). O receptor C++ aceita
    tambem o formato simples antigo {"type":"SR","ntpMs":<ms Unix>,"vrtp":<ts RTP de video>,"artp":<ts RTP de
    audio desse instante>}. Opcional `--rtcp-sr`: tambem RTCP SR padrao (PT=200) em claro
    no socket de midia, por SSRC.
 4. Retorno UDP (receptor -> fonte, porta feedbackPort), little-endian, cabecalho de 6
    bytes 'B','F', version=2, type, len(u16)=tamanho do corpo. Corpos: 1 REPORT = ts_ms u32,
    highestSeqV u16, lossFracV u8, jitterMs u16, delayGradUs i16, bufferMs u16, recvKbps u16,
    lossFracA u8 (16 bytes); 2 NACK = ssrc u32, baseSeq u16, bitmask u16; 3 PLI = ssrc u32;
    4 SR_ECHO (opaco). Malformado e ignorado em silencio. PLI (max 1 por 500 ms) forca IDR
    no proximo quadro (SIMPLIFICACAO: reenvia STAP-A SPS/PPS + o IDR do inicio do clipe
    com o timestamp atual e reinicia a posicao do GOP).
 5. Controle: JSON por linha (\\n), UTF-8, max 8 KiB (acima: ERROR e fecha). HELLO ->
    (VERSION se protocolVersion != 2) -> (AUTH se prova invalida; 4 s para autenticar) ->
    max 2 sessoes (a 3a recebe ERROR BUSY) -> WELCOME -> READY {udpPort} -> midia para
    (IP do par TCP):udpPort. HEARTBEAT nos dois sentidos (a fonte responde HEARTBEAT_ACK e
    envia o seu a cada 1 s; 5 s sem ACK derruba), META a cada 5 s, START/STOP (`--stop-after`,
    `--start-after`), FORMAT (`--format-change-after`). Campos desconhecidos sao ignorados.
    Queda do TCP: para de enviar e volta a aceitar.
 6. RTP (RFC 3550, 12 bytes, V=2): M so no ultimo pacote do access unit (audio: 1 quadro por
    pacote, M=1); seq 16 bits por SSRC com inicio aleatorio; ts video = round(pts_s*90000);
    ts audio = abase + 1024*quadros (abase aleatorio). Datagrama de midia: payload <= 1200
    (max 1228 bytes com AEAD; a spec diz 1252). H.264 RFC 6184 modo 1: STAP-A (SPS+PPS,
    marker 0, mesmo ts do IDR) antes de cada IDR, NAL <= 1200 bytes em NAL unica, maior em
    FU-A. AAC RFC 3640 AAC-hbr: AU-headers-length=16 | AU-header(13+3 bits) | AU. Pacing:
    pacotes de um quadro espalhados em 1/3 do intervalo do quadro.
 7. Midia gerada por ffmpeg uma vez (testsrc2 -> libx264 ultrafast/zerolatency, sem B-frames,
    repeat-headers; sine 440 Hz -> AAC-LC 48 kHz estereo) e reproduzida em loop.
 8. Falhas: --loss, --burst-loss, --reorder, --jitter, --duplicate, --seed. Valem para todo datagrama
    de midia, inclusive retransmissoes e FEC.
 8b. Fase 2 (secao 0.2 da especificacao do app): HELLO.caps.nack/fec -> WELCOME.net.nack e fecK=10
    (+ fecSsrc, comum a todas as sessoes, e fecPt=98). NACK: reenvia o datagrama JA CIFRADO guardado
    no anel (250 ms), ate 15% dos bytes enviados a sessao no ultimo 1 s; se o teto barrar NACKs por
    mais de 500 ms, forca um IDR (limite do PLI). FEC: um pacote de paridade XOR (SSRC/seq proprios,
    mesmo AEAD, ts do ultimo protegido, M=0) logo apos cada grupo de K=10 pacotes de video ou ao fim
    do quadro; liga com lossFracV >= 3/255 no REPORT e desliga apos 10 s com <= 1/255 (--fec auto).
    `--no-nack` e `--fec off` desligam do lado da fonte.
 9. mDNS (--mdns): responde PTR/SRV/TXT/A para `_bsp._tcp.local` em 224.0.0.251:5353.
10. AES-GCM/GHASH/AES-128 em Python puro; validado por --selftest (vetores NIST/McGrew-Viega
    1-4, RFC 4231, RFC 5869 1 e 3; conferidos com o crypto do Node).
11. --dump-capture: determinista, sem rede e sem sleep (ver --help). Formato do .bin:
    "BSPCAP1\\n" + registros [u8 tipo (0 = datagrama UDP de midia, 1 = bytes do controle
    TCP fonte->receptor, com o \\n) | u32 LE tempo_ms | u32 LE comprimento | bytes]; o .json
    traz token, nonces, sessionId, welcomeLine/helloLine exatas e `expected` (AUs de video
    com sha256 do Annex-B reconstruido com start codes 00 00 00 01 e SPS/PPS inline, AUs de
    audio, droppedSeqVideo, framesCompleteWithoutLoss). Detalhes de implementacao:
    - BUSY e enviado assim que a 3a conexao e aceita (a vaga conta desde o accept);
    - o simulador envia o proprio HEARTBEAT a cada 1 s e fecha se ficar 5 s sem ACK;
    - limite de 20 mensagens/s por conexao (excedido: ERROR RATE e fecha);
    - mensagens de controle antes da autenticacao so recebem ERROR (AUTH/FORMAT/VERSION).

REGERAR AS CAPTURAS (tests/data; saida identica a cada execucao):
  C="--token test-token-0123456789abcdef --frames 45 --width 320 --height 180 --fps 15
     --bitrate-kbps 150 --audio-bitrate-kbps 32"
  python bsp_source_sim.py --dump-capture ..\\tests\\data --capture-name bsp_capture_plain $C --seed 1 --no-aead
  python bsp_source_sim.py --dump-capture ..\\tests\\data --capture-name bsp_capture_aead  $C --seed 1 --aead
  python bsp_source_sim.py --dump-capture ..\\tests\\data --capture-name bsp_capture_loss  $C --seed 20 --no-aead --loss 5 --loss-target video
TESTES: (cwd scripts-python)  python -m unittest discover -s tests -p "test_bsp_source_sim.py" -v
"""

from __future__ import annotations

import argparse
import base64
import collections
import hashlib
import heapq
import hmac
import itertools
import json
import logging
import os
import random
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from typing import Callable, Dict, List, Optional, Sequence, Tuple

log = logging.getLogger("bsp")

# ------------------------------------------------------------------ constantes
MASK32 = 0xFFFFFFFF
MAX_PAYLOAD = 1200            # payload RTP maximo em claro
MAX_LINE = 8 * 1024           # linha de controle maxima
AUTH_TIMEOUT_S = 4.0
MAX_SESSIONS = 2
HEARTBEAT_PERIOD_S = 1.0
HEARTBEAT_TIMEOUT_S = 5.0
META_PERIOD_S = 5.0
READY_TIMEOUT_S = 10.0
PLI_MIN_INTERVAL_S = 0.5
FEC_PT = 98                   # Fase 2: paridade XOR
FEC_K = 10
FEC_ON_LOSS = 3               # lossFracV (x/255) que liga a FEC
FEC_OFF_LOSS = 1              # ... e abaixo do qual, por FEC_OFF_AFTER_S, desliga
FEC_OFF_AFTER_S = 10.0
NACK_RING_S = 0.25            # janela de retransmissao
NACK_CAP = 0.15               # retransmissoes <= 15% dos bytes enviados no ultimo 1 s
NACK_BLOCK_IDR_S = 0.5        # teto barrando NACK por mais que isso: pede IDR
RATE_LIMIT_MSGS = 20          # mensagens por segundo, por conexao
AUDIO_RATE = 48000
AUDIO_FRAME = 1024
VIDEO_CLOCK = 90000
DEFAULT_TOKEN_NOTE = "test-token-0123456789abcdef"
CAPTURE_MAGIC = b"BSPCAP1\n"
NTP_UNIX_OFFSET = 2208988800
SIM_NTP_BASE_MS = 1760000000000       # relogio simulado das capturas


# ================================================================== CRIPTOGRAFIA
def _rotl8(x: int, n: int) -> int:
    return ((x << n) | (x >> (8 - n))) & 0xFF


def _build_aes_tables():
    """S-box e tabelas T de criptografia do AES (geradas, nao digitadas)."""
    sbox = [0] * 256
    p = q = 1
    while True:
        p = (p ^ ((p << 1) & 0xFF) ^ (0x1B if p & 0x80 else 0)) & 0xFF   # p *= 3
        q ^= (q << 1) & 0xFF                                              # q /= 3
        q ^= (q << 2) & 0xFF
        q ^= (q << 4) & 0xFF
        if q & 0x80:
            q ^= 0x09
        q &= 0xFF
        sbox[p] = (q ^ _rotl8(q, 1) ^ _rotl8(q, 2) ^ _rotl8(q, 3) ^ _rotl8(q, 4) ^ 0x63) & 0xFF
        if p == 1:
            break
    sbox[0] = 0x63
    te0, te1, te2, te3 = [], [], [], []
    for x in range(256):
        s = sbox[x]
        s2 = ((s << 1) ^ (0x11B if s & 0x80 else 0)) & 0xFF
        s3 = s2 ^ s
        w = (s2 << 24) | (s << 16) | (s << 8) | s3
        te0.append(w)
        te1.append(((w >> 8) | (w << 24)) & MASK32)
        te2.append(((w >> 16) | (w << 16)) & MASK32)
        te3.append(((w >> 24) | (w << 8)) & MASK32)
    return sbox, te0, te1, te2, te3


_SBOX, _TE0, _TE1, _TE2, _TE3 = _build_aes_tables()


def _expand_key_128(key: bytes) -> List[int]:
    if len(key) != 16:
        raise ValueError("a chave AES-128 deve ter 16 bytes")
    w = list(struct.unpack(">4I", key))
    rcon = 1
    for i in range(4, 44):
        t = w[i - 1]
        if i % 4 == 0:
            t = ((t << 8) | (t >> 24)) & MASK32                       # RotWord
            t = ((_SBOX[t >> 24] << 24) | (_SBOX[(t >> 16) & 255] << 16)
                 | (_SBOX[(t >> 8) & 255] << 8) | _SBOX[t & 255])      # SubWord
            t ^= rcon << 24
            rcon = ((rcon << 1) ^ (0x11B if rcon & 0x80 else 0)) & 0xFF
        w.append(w[i - 4] ^ t)
    return w


_GHASH_R = 0xE1 << 120


def _ghash_tables(h: int) -> List[List[int]]:
    """Tabelas H*(b << 8*(15-i)) para cada posicao de byte i (16 x 256), calculadas
    uma unica vez por chave. Multiplicacao em GF(2^128) com o polinomio do GCM."""
    hs = [0] * 128
    v = h
    hs[127] = h
    for p in range(127, 0, -1):
        lsb = v & 1
        v >>= 1
        if lsb:
            v ^= _GHASH_R
        hs[p - 1] = v
    tabs = []
    for i in range(16):
        tbl = [0] * 256
        for j in range(8):
            base = hs[8 * (15 - i) + j]
            step = 1 << j
            for b in range(step):
                tbl[b | step] = tbl[b] ^ base
        tabs.append(tbl)
    return tabs


class AesGcm:
    """AES-128-GCM com IV de 96 bits, em Python puro. A chave expandida e as tabelas
    do GHASH sao pre-computadas no construtor."""

    def __init__(self, key: bytes):
        self._rk = _expand_key_128(key)
        h = int.from_bytes(self._keystream(0, 0, 0, 0, 1), "big")     # E_K(0^128)
        self._t = _ghash_tables(h)

    def _keystream(self, w0: int, w1: int, w2: int, ctr: int, nblocks: int) -> bytes:
        """Cifra os blocos (w0,w1,w2,ctr+n) com ctr de 32 bits (inc32)."""
        rk = self._rk
        te0, te1, te2, te3, sb = _TE0, _TE1, _TE2, _TE3, _SBOX
        pack = struct.Struct(">4I").pack
        out = []
        k0, k1, k2, k3 = rk[0], rk[1], rk[2], rk[3]
        f0, f1, f2, f3 = rk[40], rk[41], rk[42], rk[43]
        for n in range(nblocks):
            s0 = w0 ^ k0
            s1 = w1 ^ k1
            s2 = w2 ^ k2
            s3 = ((ctr + n) & MASK32) ^ k3
            for r in range(4, 40, 4):
                t0 = te0[s0 >> 24] ^ te1[(s1 >> 16) & 255] ^ te2[(s2 >> 8) & 255] ^ te3[s3 & 255] ^ rk[r]
                t1 = te0[s1 >> 24] ^ te1[(s2 >> 16) & 255] ^ te2[(s3 >> 8) & 255] ^ te3[s0 & 255] ^ rk[r + 1]
                t2 = te0[s2 >> 24] ^ te1[(s3 >> 16) & 255] ^ te2[(s0 >> 8) & 255] ^ te3[s1 & 255] ^ rk[r + 2]
                t3 = te0[s3 >> 24] ^ te1[(s0 >> 16) & 255] ^ te2[(s1 >> 8) & 255] ^ te3[s2 & 255] ^ rk[r + 3]
                s0, s1, s2, s3 = t0, t1, t2, t3
            o0 = ((sb[s0 >> 24] << 24) | (sb[(s1 >> 16) & 255] << 16) | (sb[(s2 >> 8) & 255] << 8) | sb[s3 & 255]) ^ f0
            o1 = ((sb[s1 >> 24] << 24) | (sb[(s2 >> 16) & 255] << 16) | (sb[(s3 >> 8) & 255] << 8) | sb[s0 & 255]) ^ f1
            o2 = ((sb[s2 >> 24] << 24) | (sb[(s3 >> 16) & 255] << 16) | (sb[(s0 >> 8) & 255] << 8) | sb[s1 & 255]) ^ f2
            o3 = ((sb[s3 >> 24] << 24) | (sb[(s0 >> 16) & 255] << 16) | (sb[(s1 >> 8) & 255] << 8) | sb[s2 & 255]) ^ f3
            out.append(pack(o0, o1, o2, o3))
        return b"".join(out)

    def encrypt_block(self, block: bytes) -> bytes:
        w0, w1, w2, w3 = struct.unpack(">4I", block)
        return self._keystream(w0, w1, w2, w3, 1)

    def _mul(self, y: int) -> int:
        t = self._t
        return (t[0][y >> 120] ^ t[1][(y >> 112) & 255] ^ t[2][(y >> 104) & 255] ^ t[3][(y >> 96) & 255]
                ^ t[4][(y >> 88) & 255] ^ t[5][(y >> 80) & 255] ^ t[6][(y >> 72) & 255] ^ t[7][(y >> 64) & 255]
                ^ t[8][(y >> 56) & 255] ^ t[9][(y >> 48) & 255] ^ t[10][(y >> 40) & 255] ^ t[11][(y >> 32) & 255]
                ^ t[12][(y >> 24) & 255] ^ t[13][(y >> 16) & 255] ^ t[14][(y >> 8) & 255] ^ t[15][y & 255])

    def _ghash(self, aad: bytes, ct: bytes) -> int:
        t0, t1, t2, t3, t4, t5, t6, t7, t8, t9, t10, t11, t12, t13, t14, t15 = self._t
        y = 0
        for data in (aad, ct):
            n = len(data)
            if n % 16:
                data = data + bytes(16 - n % 16)
            words = struct.unpack(">%dQ" % (len(data) // 8), data)
            for i in range(0, len(words), 2):
                y ^= (words[i] << 64) | words[i + 1]
                y = (t0[y >> 120] ^ t1[(y >> 112) & 255] ^ t2[(y >> 104) & 255] ^ t3[(y >> 96) & 255]
                     ^ t4[(y >> 88) & 255] ^ t5[(y >> 80) & 255] ^ t6[(y >> 72) & 255] ^ t7[(y >> 64) & 255]
                     ^ t8[(y >> 56) & 255] ^ t9[(y >> 48) & 255] ^ t10[(y >> 40) & 255] ^ t11[(y >> 32) & 255]
                     ^ t12[(y >> 24) & 255] ^ t13[(y >> 16) & 255] ^ t14[(y >> 8) & 255] ^ t15[y & 255])
        y ^= ((len(aad) * 8) << 64) | (len(ct) * 8)
        return self._mul(y)

    def _crypt(self, iv: bytes, data: bytes) -> bytes:
        n = len(data)
        if not n:
            return b""
        w0, w1, w2 = struct.unpack(">3I", iv)
        ks = self._keystream(w0, w1, w2, 2, (n + 15) // 16)[:n]
        return (int.from_bytes(data, "big") ^ int.from_bytes(ks, "big")).to_bytes(n, "big")

    def _tag(self, iv: bytes, aad: bytes, ct: bytes) -> bytes:
        w0, w1, w2 = struct.unpack(">3I", iv)
        ej0 = int.from_bytes(self._keystream(w0, w1, w2, 1, 1), "big")
        return (self._ghash(aad, ct) ^ ej0).to_bytes(16, "big")

    def seal(self, iv: bytes, aad: bytes, plaintext: bytes) -> bytes:
        """Devolve ciphertext || tag(16)."""
        if len(iv) != 12:
            raise ValueError("IV deve ter 12 bytes")
        ct = self._crypt(iv, plaintext)
        return ct + self._tag(iv, aad, ct)

    def open(self, iv: bytes, aad: bytes, sealed: bytes) -> bytes:
        """Verifica a tag e devolve o texto claro; levanta ValueError se a tag falhar."""
        if len(iv) != 12 or len(sealed) < 16:
            raise ValueError("entrada invalida")
        ct, tag = sealed[:-16], sealed[-16:]
        if not hmac.compare_digest(self._tag(iv, aad, ct), tag):
            raise ValueError("tag AEAD invalida")
        return self._crypt(iv, ct)


def hkdf_sha256(ikm: bytes, salt: bytes, info: bytes, length: int) -> bytes:
    """HKDF-SHA256 (RFC 5869)."""
    prk = hmac.new(salt if salt else bytes(32), ikm, hashlib.sha256).digest()
    okm, t, i = b"", b"", 1
    while len(okm) < length:
        t = hmac.new(prk, t + info + bytes([i]), hashlib.sha256).digest()
        okm += t
        i += 1
    return okm[:length]


def token_to_kt(token: str) -> bytes:
    """Kt = SHA-256(token em UTF-8)."""
    return hashlib.sha256(token.encode("utf-8")).digest()


def welcome_proof(kt: bytes, nonce_r: bytes, nonce_s: bytes) -> bytes:
    """Prova da FONTE no WELCOME (spec 0.1 item 3): HMAC(Kt, nonceR || nonceS || "BSP-WELCOME")."""
    return hmac.new(kt, nonce_r + nonce_s + b"BSP-WELCOME", hashlib.sha256).digest()


def sr_message(unix_ms: int, vrtp: int, artp: int, vssrc: int, assrc: int) -> dict:
    """SR no formato do app: NTP de 64 bits (s desde 1900 + fracao de 2^-32) e o `rtp` de cada fluxo."""
    sec = unix_ms // 1000 + 2208988800
    frac = (unix_ms % 1000) * (1 << 32) // 1000
    return {"type": "SR", "ntpSec": sec, "ntpFrac": frac,
            "video": {"ssrc": vssrc, "rtp": vrtp, "packets": 0, "octets": 0},
            "audio": {"ssrc": assrc, "rtp": artp, "packets": 0, "octets": 0}}


def hello_proof(kt: bytes, nonce_r: bytes, label: bytes = b"BSP-HELLO") -> bytes:
    return hmac.new(kt, nonce_r + label, hashlib.sha256).digest()


def derive_session_keys(kt: bytes, nonce_r: bytes, nonce_s: bytes, session_id: int) -> Tuple[bytes, bytes]:
    """Devolve (K de 16 bytes, salt32 de 4 bytes). Decisao 2."""
    okm = hkdf_sha256(kt, nonce_r + nonce_s, b"BSP v2 key" + struct.pack(">I", session_id), 20)
    return okm[:16], okm[16:20]


def gcm_nonce(salt32: bytes, ssrc: int, extseq: int) -> bytes:
    return salt32 + struct.pack(">II", ssrc & MASK32, extseq & MASK32)


# Vetores (gerados/conferidos com o modulo crypto do Node.js).
_Z16 = bytes(16)
_P3 = bytes.fromhex(
    "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
    "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255")
_K3 = bytes.fromhex("feffe9928665731c6d6a8f9467308308")
_IV3 = bytes.fromhex("cafebabefacedbaddecaf888")
_GCM_VECTORS = [
    # (nome, chave, iv, aad, texto claro, ciphertext, tag)
    ("NIST GCM caso 1", _Z16, bytes(12), b"", b"", "", "58e2fccefa7e3061367f1d57a4e7455a"),
    ("NIST GCM caso 2", _Z16, bytes(12), b"", _Z16, "0388dace60b6a392f328c2b971b2fe78",
     "ab6e47d42cec13bdf53a67b21257bddf"),
    ("NIST GCM caso 3", _K3, _IV3, b"", _P3,
     "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
     "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091473f5985",
     "4d5c2af327cd64a62cf35abd2ba6fab4"),
    ("NIST GCM caso 4", _K3, _IV3, bytes.fromhex("feedfacedeadbeeffeedfacedeadbeefabaddad2"), _P3[:60],
     "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
     "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091",
     "5bc94fbc3221a5db94fae95ae7121a47"),
]
_BIG_PLAIN = bytes((i * 7 + 3) & 255 for i in range(1200))
_BIG_AAD = bytes.fromhex("800060000000000100000000")
_BIG_CT_SHA256 = "5620d0b6b8c7ecd319bcbc8e18f663a150fcfa7e712ba9af38b4a0efb18a8140"
_BIG_TAG = "ae9111e01b993d8b305b8172c432d1a7"
_HMAC_VECTORS = [
    ("RFC 4231 caso 1", b"\x0b" * 20, b"Hi There",
     "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"),
    ("RFC 4231 caso 2", b"Jefe", b"what do ya want for nothing?",
     "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
    ("RFC 4231 caso 3", b"\xaa" * 20, b"\xdd" * 50,
     "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"),
    ("RFC 4231 caso 4", bytes(range(1, 26)), b"\xcd" * 50,
     "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"),
    ("RFC 4231 caso 6", b"\xaa" * 131, b"Test Using Larger Than Block-Size Key - Hash Key First",
     "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"),
]
_HKDF_VECTORS = [
    ("RFC 5869 caso 1", b"\x0b" * 22, bytes(range(13)), bytes(range(0xF0, 0xFA)), 42,
     "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"),
    ("RFC 5869 caso 3", b"\x0b" * 22, b"", b"", 42,
     "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8"),
]


def run_selftest(verbose: bool = True) -> bool:
    """Roda os vetores de teste. Devolve True se tudo passou."""
    falhas = []

    def check(nome: str, ok: bool) -> None:
        if verbose:
            print("  [%s] %s" % ("ok" if ok else "FALHOU", nome))
        if not ok:
            falhas.append(nome)

    if verbose:
        print("Selftest BSP: vetores de criptografia")
    for nome, key, iv, aad, pt, ct_hex, tag_hex in _GCM_VECTORS:
        g = AesGcm(key)
        sealed = g.seal(iv, aad, pt)
        check(nome + " (cifrar)", sealed == bytes.fromhex(ct_hex) + bytes.fromhex(tag_hex))
        try:
            ok = g.open(iv, aad, sealed) == pt
        except ValueError:
            ok = False
        check(nome + " (decifrar)", ok)
    g = AesGcm(_K3)
    sealed = g.seal(_IV3, _BIG_AAD, _BIG_PLAIN)
    check("GCM 1200 bytes (sha256 do ciphertext e tag)",
          hashlib.sha256(sealed[:-16]).hexdigest() == _BIG_CT_SHA256 and sealed[-16:].hex() == _BIG_TAG)
    adulterado = bytearray(sealed)
    adulterado[5] ^= 1
    try:
        g.open(_IV3, _BIG_AAD, bytes(adulterado))
        check("GCM rejeita ciphertext adulterado", False)
    except ValueError:
        check("GCM rejeita ciphertext adulterado", True)
    try:
        g.open(_IV3, _BIG_AAD[:-1] + b"\x01", sealed)
        check("GCM rejeita AAD adulterado", False)
    except ValueError:
        check("GCM rejeita AAD adulterado", True)
    for nome, key, data, esperado in _HMAC_VECTORS:
        check(nome, hmac.new(key, data, hashlib.sha256).hexdigest() == esperado)
    for nome, ikm, salt, info, ln, esperado in _HKDF_VECTORS:
        check(nome, hkdf_sha256(ikm, salt, info, ln).hex() == esperado)
    fec = build_fec_payload([(65534, 0x11223344, 1, bytes.fromhex("010203")),
                             (65535, 0x55667788, 0, bytes.fromhex("0a0b0c0d0e")),
                             (0, 0x55667788, 1, bytes.fromhex("ff"))])
    check("FEC XOR: vetor de referencia da especificacao (0.2)", fec.hex() == "fffe0300071122334400f4090f0d0e")
    if verbose:
        print("  AES-GCM em Python puro: ~%.1f Mbit/s (pacotes de 1200 bytes)" % benchmark_gcm_mbps())
        print("Selftest: %s" % ("OK" if not falhas else "FALHOU (%d)" % len(falhas)))
    return not falhas


def benchmark_gcm_mbps(packets: int = 150) -> float:
    g = AesGcm(bytes(range(16)))
    iv = bytes(12)
    hdr = bytes(12)
    pl = bytes(1200)
    t0 = time.perf_counter()
    for _ in range(packets):
        g.seal(iv, hdr, pl)
    dt = max(time.perf_counter() - t0, 1e-9)
    return packets * 1200 * 8 / dt / 1e6


# ================================================================== MIDIA (ffmpeg)
NAL_SLICE, NAL_IDR, NAL_SEI, NAL_SPS, NAL_PPS, NAL_AUD = 1, 5, 6, 7, 8, 9
# HEVC (H.265, tabela 7-1): VPS/SPS/PPS, AUD, SEI prefixo/sufixo; IRAP = 16..23; AP/FU da RFC 7798
H_VPS, H_SPS, H_PPS, H_AUD, H_SEI_PREFIX, H_SEI_SUFFIX = 32, 33, 34, 35, 39, 40
H_AP, H_FU = 48, 49
CODECS = ("h264", "hevc")


def hevc_type(nal: bytes) -> int:
    """Tipo do NAL HEVC: 6 bits do primeiro byte do cabecalho de 2 bytes."""
    return (nal[0] >> 1) & 0x3F


def is_param_set(codec: str, nal: bytes) -> bool:
    return hevc_type(nal) in (H_VPS, H_SPS, H_PPS) if codec == "hevc" else (nal[0] & 0x1F) in (NAL_SPS, NAL_PPS)


def is_key_nal(codec: str, nal: bytes) -> bool:
    return 16 <= hevc_type(nal) <= 23 if codec == "hevc" else (nal[0] & 0x1F) == NAL_IDR
ADTS_RATES = [96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350]


def split_annexb(data: bytes) -> List[bytes]:
    """Annex-B -> lista de NALs (sem start code, sem zeros finais)."""
    nals: List[bytes] = []
    i = data.find(b"\x00\x00\x01")
    while i >= 0:
        start = i + 3
        j = data.find(b"\x00\x00\x01", start)
        nal = data[start:(len(data) if j < 0 else j)].rstrip(b"\x00")
        if nal:
            nals.append(nal)
        i = j
    return nals


class AccessUnit:
    """Um quadro codificado: lista de NALs na ordem em que sao enviados/reconstruidos
    (em IDR: SPS, PPS e depois o restante; no HEVC, VPS, SPS, PPS) e a pre-computacao do pacote."""
    __slots__ = ("nals", "key", "units", "annexb", "sha256")

    def __init__(self, nals: List[bytes], params: List[bytes], codec: str = "h264"):
        self.key = any(is_key_nal(codec, n) for n in nals)
        rest = [n for n in nals if not is_param_set(codec, n)] if self.key else list(nals)
        if self.key:
            # como o app: os conjuntos de parametros agregados num STAP-A (H.264) ou AP (HEVC) antes do IRAP
            self.nals = list(params) + rest
            self.units = [("ap" if codec == "hevc" else "stap", list(params))] + [("nal", n) for n in rest]
        else:
            self.nals = list(nals)
            self.units = [("nal", n) for n in nals]
        self.annexb = b"".join(b"\x00\x00\x00\x01" + n for n in self.nals)
        self.sha256 = hashlib.sha256(self.annexb).hexdigest()


def group_access_units(nals: List[bytes]) -> List[List[bytes]]:
    """Agrupa NALs em access units: um AU comeca no primeiro NAL VCL (1/5) com
    first_mb_in_slice == 0, incluindo os SPS/PPS/SEI/AUD que o precedem."""
    aus: List[List[bytes]] = []
    cur: List[bytes] = []
    cur_vcl = False
    for nal in nals:
        t = nal[0] & 0x1F
        if t in (NAL_SLICE, NAL_IDR):
            first_mb0 = len(nal) > 1 and bool(nal[1] & 0x80)
            if cur_vcl and first_mb0:
                aus.append(cur)
                cur, cur_vcl = [], False
            cur.append(nal)
            cur_vcl = True
        elif t in (NAL_SEI, NAL_SPS, NAL_PPS, NAL_AUD) or t >= 14:
            if cur_vcl:
                aus.append(cur)
                cur, cur_vcl = [], False
            cur.append(nal)
        else:
            cur.append(nal)
    if cur_vcl:
        aus.append(cur)
    return aus


def group_access_units_hevc(nals: List[bytes]) -> List[List[bytes]]:
    """Agrupa NALs HEVC em access units: um AU comeca no primeiro NAL VCL (0..31) com
    first_slice_segment_in_pic_flag = 1 (bit alto do 3o byte), incluindo os VPS/SPS/PPS/AUD/SEI
    prefixo que o precedem; SEI sufixo, EOS e EOB ficam no AU corrente."""
    aus: List[List[bytes]] = []
    cur: List[bytes] = []
    cur_vcl = False
    for nal in nals:
        if len(nal) < 2:
            continue
        t = hevc_type(nal)
        if t <= 31:
            first_slice = len(nal) > 2 and bool(nal[2] & 0x80)
            if cur_vcl and first_slice:
                aus.append(cur)
                cur, cur_vcl = [], False
            cur.append(nal)
            cur_vcl = True
        elif t in (H_VPS, H_SPS, H_PPS, H_AUD, H_SEI_PREFIX) or 41 <= t <= 44 or 48 <= t <= 55:
            if cur_vcl:
                aus.append(cur)
                cur, cur_vcl = [], False
            cur.append(nal)
        else:
            cur.append(nal)
    if cur_vcl:
        aus.append(cur)
    return aus


class VideoClip:
    def __init__(self, width: int, height: int, fps: int, bitrate_kbps: int, bitstream: bytes, codec: str = "h264"):
        if codec not in CODECS:
            raise ValueError("codec de video desconhecido: %s" % codec)
        self.codec = codec
        nals = split_annexb(bitstream)
        self.vps: Optional[bytes] = None
        if codec == "hevc":
            nals = [n for n in nals if len(n) >= 2]
            self.vps = next((n for n in nals if hevc_type(n) == H_VPS), None)
            self.sps = next((n for n in nals if hevc_type(n) == H_SPS), None)
            self.pps = next((n for n in nals if hevc_type(n) == H_PPS), None)
            if self.vps is None or self.sps is None or self.pps is None:
                raise RuntimeError("o ffmpeg nao gerou VPS/SPS/PPS (repeat-headers)")
            params = [self.vps, self.sps, self.pps]
            groups = group_access_units_hevc(nals)
        else:
            self.sps = next((n for n in nals if (n[0] & 0x1F) == NAL_SPS), None)
            self.pps = next((n for n in nals if (n[0] & 0x1F) == NAL_PPS), None)
            if self.sps is None or self.pps is None:
                raise RuntimeError("o ffmpeg nao gerou SPS/PPS (repeat-headers)")
            params = [self.sps, self.pps]
            groups = group_access_units(nals)
        self.aus = [AccessUnit(g, params, codec) for g in groups]
        if not self.aus or not self.aus[0].key:
            raise RuntimeError("o clipe de video deve comecar em IDR")
        self.width, self.height, self.fps, self.bitrate_kbps = width, height, fps, bitrate_kbps


class AudioClip:
    def __init__(self, adts: bytes):
        frames: List[bytes] = []
        pos = 0
        asc = None
        rate = channels = 0
        while pos + 7 <= len(adts):
            if adts[pos] != 0xFF or (adts[pos + 1] & 0xF0) != 0xF0:
                raise RuntimeError("ADTS invalido (sincronismo perdido)")
            hlen = 7 if adts[pos + 1] & 1 else 9
            flen = ((adts[pos + 3] & 3) << 11) | (adts[pos + 4] << 3) | (adts[pos + 5] >> 5)
            if flen < hlen or pos + flen > len(adts):
                break
            if asc is None:
                profile = (adts[pos + 2] >> 6) & 3
                fidx = (adts[pos + 2] >> 2) & 15
                chan = ((adts[pos + 2] & 1) << 2) | (adts[pos + 3] >> 6)
                asc = (((profile + 1) << 11) | (fidx << 7) | (chan << 3)).to_bytes(2, "big")
                rate, channels = ADTS_RATES[fidx], chan
            frames.append(adts[pos + hlen:pos + flen])
            pos += flen
        if not frames or asc is None:
            raise RuntimeError("o ffmpeg nao gerou audio AAC")
        self.frames, self.asc, self.rate, self.channels = frames, asc, rate, channels


def find_ffmpeg(explicit: Optional[str]) -> str:
    cands = []
    if explicit:
        cands.append(explicit)
    which = shutil.which("ffmpeg")
    if which:
        cands.append(which)
    local = os.environ.get("LOCALAPPDATA")
    if local:
        cands.append(os.path.join(local, "ffmpeg", "bin", "ffmpeg.exe"))
    for c in cands:
        if os.path.isfile(c):
            return c
    raise RuntimeError("ffmpeg nao encontrado (use --ffmpeg CAMINHO ou ponha no PATH)")


def _run_ffmpeg(ffmpeg: str, args: List[str]) -> None:
    cmd = [ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y"] + args
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("ffmpeg falhou: " + r.stderr.decode("utf-8", "replace").strip()[:500])


def make_video_clip(ffmpeg: str, width: int, height: int, fps: int, bitrate_kbps: int,
                    keyframe_ms: int, nframes: int, codec: str = "h264") -> VideoClip:
    gop = max(1, round(fps * keyframe_ms / 1000.0))
    src = ["-f", "lavfi", "-i", "testsrc2=size=%dx%d:rate=%d" % (width, height, fps),
           "-frames:v", str(nframes), "-pix_fmt", "yuv420p"]
    with tempfile.TemporaryDirectory(prefix="bspsim_") as tmp:
        if codec == "hevc":
            # como o encoder do app: sem B-frames, GOP fixo e VPS/SPS/PPS repetidos em todo IRAP
            out = os.path.join(tmp, "v.hevc")
            _run_ffmpeg(ffmpeg, src + [
                "-c:v", "libx265", "-preset", "ultrafast", "-tune", "zerolatency", "-g", str(gop),
                "-x265-params", "keyint=%d:min-keyint=%d:scenecut=0:bframes=0:repeat-headers=1:aud=0:info=0:"
                "frame-threads=1:log-level=error" % (gop, gop),
                "-b:v", "%dk" % bitrate_kbps, "-f", "hevc", out])
        else:
            out = os.path.join(tmp, "v.h264")
            _run_ffmpeg(ffmpeg, src + [
                "-c:v", "libx264",
                "-preset", "ultrafast", "-tune", "zerolatency", "-bf", "0", "-g", str(gop),
                "-threads", "1", "-x264-params", "repeat-headers=1:aud=0:scenecut=0",
                "-b:v", "%dk" % bitrate_kbps, "-f", "h264", out])
        with open(out, "rb") as f:
            return VideoClip(width, height, fps, bitrate_kbps, f.read(), codec)


def make_audio_clip(ffmpeg: str, seconds: float, bitrate_kbps: int = 96) -> AudioClip:
    with tempfile.TemporaryDirectory(prefix="bspsim_") as tmp:
        out = os.path.join(tmp, "a.aac")
        _run_ffmpeg(ffmpeg, [
            "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=%d" % AUDIO_RATE,
            "-t", "%.3f" % seconds, "-ac", "2", "-c:a", "aac", "-b:a", "%dk" % bitrate_kbps,
            "-threads", "1", "-f", "adts", out])
        with open(out, "rb") as f:
            return AudioClip(f.read())


# ================================================================== RTP / EMPACOTAMENTO
class RtpStream:
    """Estado por SSRC: seq de 16 bits (inicio aleatorio) e contador de rollover."""

    def __init__(self, ssrc: int, pt: int, seq0: int):
        self.ssrc, self.pt, self.seq = ssrc & MASK32, pt, seq0 & 0xFFFF
        self.roc = 0
        self.packets = 0
        self.octets = 0

    def take(self) -> Tuple[int, int]:
        seq = self.seq
        ext = self.roc * 65536 + seq
        self.seq = (seq + 1) & 0xFFFF
        if self.seq == 0:
            self.roc += 1
        return seq, ext


class Pkt:
    __slots__ = ("kind", "seq", "ts", "marker", "au", "data", "plain")

    def __init__(self, kind: str, seq: int, ts: int, marker: int, au: int, data: bytes, plain: bytes = b""):
        self.kind, self.seq, self.ts, self.marker, self.au, self.data = kind, seq, ts, marker, au, data
        self.plain = plain                 # payload RTP em claro (so para gerar a FEC)


def build_fec_payload(group: Sequence[Tuple[int, int, int, bytes]]) -> bytes:
    """Payload (em claro) do pacote FEC XOR de `group` = [(seq, ts, marker, payload)] com seqs consecutivos.
    Cabecalho big-endian: baseSeq u16, K u8, lengthRecovery u16, tsRecovery u32, mRecovery u8; depois a
    paridade (XOR dos payloads completados com zeros ate o maior)."""
    if not 1 <= len(group) <= 16:
        raise ValueError("grupo FEC com %d pacotes (1..16)" % len(group))
    maxlen = max(len(g[3]) for g in group)
    par = bytearray(maxlen)
    len_x = ts_x = m_x = 0
    for _seq, ts, marker, payload in group:
        len_x ^= len(payload)
        ts_x ^= ts & MASK32
        m_x ^= 1 if marker else 0
        for i, b in enumerate(payload):
            par[i] ^= b
    return struct.pack("!HBHIB", group[0][0] & 0xFFFF, len(group), len_x & 0xFFFF, ts_x, m_x) + bytes(par)


def rtp_header(marker: int, pt: int, seq: int, ts: int, ssrc: int) -> bytes:
    return struct.pack("!BBHII", 0x80, (marker << 7) | pt, seq & 0xFFFF, ts & MASK32, ssrc & MASK32)


def packetize_h264_unit(unit: Tuple[str, object], max_payload: int = MAX_PAYLOAD) -> List[bytes]:
    """Payloads RTP (RFC 6184) de uma unidade: STAP-A(SPS+PPS), NAL unica ou FU-A."""
    kind, val = unit
    if kind == "stap":
        nals: List[bytes] = val  # type: ignore[assignment]
        body = bytes([(nals[0][0] & 0x60) | 24]) + b"".join(struct.pack(">H", len(n)) + n for n in nals)
        if len(body) <= max_payload:
            return [body]
        return [n for nal in nals for n in packetize_h264_unit(("nal", nal), max_payload)]
    nal: bytes = val  # type: ignore[assignment]
    if len(nal) <= max_payload:
        return [nal]
    indicator = (nal[0] & 0x60) | 28
    ntype = nal[0] & 0x1F
    data = nal[1:]
    step = max_payload - 2
    out = []
    for off in range(0, len(data), step):
        chunk = data[off:off + step]
        hdr = ntype | (0x80 if off == 0 else 0) | (0x40 if off + step >= len(data) else 0)
        out.append(bytes([indicator, hdr]) + chunk)
    return out


def packetize_hevc_unit(unit: Tuple[str, object], max_payload: int = MAX_PAYLOAD) -> List[bytes]:
    """Payloads RTP (RFC 7798, sem DONL) de uma unidade, no formato do HevcRtpPacketizer do app:
    AP (tipo 48) com VPS+SPS+PPS, NAL unica, ou FU (tipo 49) com S/E e o tipo original."""
    kind, val = unit
    if kind == "ap":
        nals: List[bytes] = val  # type: ignore[assignment]
        body = b"".join(struct.pack(">H", len(n)) + n for n in nals)
        if len(nals) >= 2 and 2 + len(body) <= max_payload:
            forbidden = 0
            layer = tid = 0xFF
            for n in nals:
                forbidden |= n[0] & 0x80
                layer = min(layer, ((n[0] & 0x01) << 5) | (n[1] >> 3))
                tid = min(tid, n[1] & 0x07)
            hdr = bytes([forbidden | (H_AP << 1) | (layer >> 5), ((layer & 0x1F) << 3) | tid])
            return [hdr + body]
        return [x for nal in nals for x in packetize_hevc_unit(("nal", nal), max_payload)]
    nal: bytes = val  # type: ignore[assignment]
    if len(nal) <= max_payload:
        return [nal]
    h0, h1 = nal[0], nal[1]
    ntype = hevc_type(nal)
    data = nal[2:]
    step = max_payload - 3
    out = []
    for off in range(0, len(data), step):
        chunk = data[off:off + step]
        fu = ntype | (0x80 if off == 0 else 0) | (0x40 if off + step >= len(data) else 0)
        out.append(bytes([(h0 & 0x81) | (H_FU << 1), h1, fu]) + chunk)
    return out


def packetize_unit(codec: str, unit: Tuple[str, object], max_payload: int = MAX_PAYLOAD) -> List[bytes]:
    return packetize_hevc_unit(unit, max_payload) if codec == "hevc" else packetize_h264_unit(unit, max_payload)


def packetize_aac(frame: bytes) -> bytes:
    """RFC 3640 AAC-hbr: AU-headers-length(16 bits)=16 | AU-header(13 bits tamanho, 3 bits indice 0) | AU."""
    if len(frame) > 0x1FFF or len(frame) + 4 > MAX_PAYLOAD:
        raise ValueError("quadro AAC grande demais para um pacote (%d bytes)" % len(frame))
    return struct.pack(">HH", 16, len(frame) << 3) + frame


class Engine:
    """Gera os datagramas de midia (mesma logica para o servidor e para --dump-capture).
    Nao conhece relogio: o chamador diz qual quadro (indice) e gera."""

    def __init__(self, vclip: VideoClip, aclip: AudioClip, vstream: RtpStream, astream: RtpStream,
                 voff: int, abase: int, gcm: Optional[AesGcm] = None, salt32: bytes = b""):
        self.vclip, self.aclip = vclip, aclip
        self.vs, self.as_ = vstream, astream
        self.voff, self.abase = voff & MASK32, abase & MASK32
        self.gcm, self.salt32 = gcm, salt32
        self.fs: Optional[RtpStream] = None   # fluxo FEC (Fase 2), se negociado
        self.gop_pos = 0
        self.force_idr = False
        self.paused = False
        self.idr_forced = 0
        self.last_au: Optional[AccessUnit] = None

    @property
    def fps(self) -> int:
        return self.vclip.fps

    def set_vclip(self, clip: VideoClip) -> None:
        self.vclip = clip
        self.gop_pos = 0

    def video_ts(self, pts_s: float) -> int:
        return (self.voff + round(pts_s * VIDEO_CLOCK)) & MASK32

    def audio_ts(self, pts_s: float) -> int:
        return (self.abase + round(pts_s * AUDIO_RATE)) & MASK32

    def _build(self, st: RtpStream, kind: str, ts: int, marker: int, payload: bytes, au: int) -> Pkt:
        seq, ext = st.take()
        hdr = rtp_header(marker, st.pt, seq, ts, st.ssrc)
        if self.gcm is not None:
            body = self.gcm.seal(gcm_nonce(self.salt32, st.ssrc, ext), hdr, payload)
        else:
            body = payload
        st.packets += 1
        st.octets += len(payload)
        return Pkt(kind, seq, ts, marker, au, hdr + body, payload)

    def fec_packet(self, group: Sequence[Pkt]) -> Pkt:
        """Pacote FEC (SSRC/seq proprios, PT 98, mesmo AEAD) do grupo de pacotes de video `group`."""
        assert self.fs is not None
        payload = build_fec_payload([(p.seq, p.ts, p.marker, p.plain) for p in group])
        return self._build(self.fs, "f", group[-1].ts, 0, payload, group[-1].au)

    def video_frame(self, index: int) -> List[Pkt]:
        """Pacotes do quadro `index` (timestamp = round(index/fps*90000))."""
        if self.paused:
            return []
        clip = self.vclip
        if self.force_idr:
            self.force_idr = False
            self.gop_pos = 0
            self.idr_forced += 1
        pos = self.gop_pos % len(clip.aus)
        self.gop_pos = pos + 1
        au = clip.aus[pos]
        self.last_au = au
        ts = self.video_ts(index / clip.fps)
        payloads: List[bytes] = []
        for unit in au.units:
            payloads.extend(packetize_unit(clip.codec, unit))
        n = len(payloads)
        return [self._build(self.vs, "v", ts, 1 if i == n - 1 else 0, p, index) for i, p in enumerate(payloads)]

    def audio_frame(self, index: int) -> List[Pkt]:
        if self.paused:
            return []
        frame = self.aclip.frames[index % len(self.aclip.frames)]
        ts = (self.abase + AUDIO_FRAME * index) & MASK32
        return [self._build(self.as_, "a", ts, 1, packetize_aac(frame), index)]

    def rtcp_sr(self, wall_unix: float, media_s: float) -> List[bytes]:
        """RTCP SR (RFC 3550, PT 200) em claro, video e audio."""
        secs = int(wall_unix) + NTP_UNIX_OFFSET
        frac = int((wall_unix - int(wall_unix)) * 4294967296) & MASK32
        out = []
        for st, ts in ((self.vs, self.video_ts(media_s)), (self.as_, self.audio_ts(media_s))):
            out.append(struct.pack("!BBHIIIIII", 0x80, 200, 6, st.ssrc, secs & MASK32, frac, ts,
                                   st.packets & MASK32, st.octets & MASK32))
        return out


# ------------------------------------------------------------------ depacketizador (referencia)
class _RocEstimator:
    """Estima o rollover (extseq) de um SSRC (estilo RFC 3711)."""

    def __init__(self):
        self.roc = 0
        self.last: Optional[int] = None

    def extseq(self, seq: int) -> int:
        if self.last is None:
            self.last = seq
            return seq
        s_l = self.last
        if s_l < 32768:
            v = self.roc - 1 if seq - s_l > 32768 else self.roc
        else:
            v = self.roc + 1 if s_l - seq > 32768 else self.roc
        v = max(v, 0)
        if v > self.roc or (v == self.roc and seq > s_l):
            self.roc, self.last = v, seq
        return v * 65536 + seq


def parse_rtp(datagram: bytes) -> Optional[Tuple[int, int, int, int, int, bytes, bytes]]:
    """(marker, pt, seq, ts, ssrc, header(12 bytes), resto) ou None."""
    if len(datagram) < 12 or (datagram[0] >> 6) != 2:
        return None
    marker, pt = datagram[1] >> 7, datagram[1] & 0x7F
    seq, ts, ssrc = struct.unpack("!HII", datagram[2:12])
    return marker, pt, seq, ts, ssrc, datagram[:12], datagram[12:]


def depacketize_video(packets: Sequence[Tuple[int, int, int, bytes]]) -> List[Tuple[int, List[bytes], bool]]:
    """packets: (seq, ts, marker, payload) ordenados por chegada. Devolve
    [(ts, [NALs], completo)]. Um AU com lacuna de seq ou sem marker e `completo=False`."""
    aus: List[Tuple[int, List[bytes], bool]] = []
    cur_ts: Optional[int] = None
    nals: List[bytes] = []
    broken = False
    fu: Optional[bytearray] = None
    prev: Optional[int] = None

    def flush(complete: bool) -> None:
        nonlocal nals, broken, fu, cur_ts
        if cur_ts is not None:
            aus.append((cur_ts, nals, complete and not broken and fu is None))
        nals, broken, fu, cur_ts = [], False, None, None

    for seq, ts, marker, payload in packets:
        if cur_ts is not None and ts != cur_ts:
            flush(False)
        if prev is not None and seq != (prev + 1) & 0xFFFF and cur_ts == ts:
            broken = True       # lacuna dentro do mesmo AU (na fronteira, o hash decide)
            fu = None
        prev = seq
        cur_ts = ts
        if not payload:
            continue
        t = payload[0] & 0x1F
        if t == 24:
            pos = 1
            while pos + 2 <= len(payload):
                ln = struct.unpack(">H", payload[pos:pos + 2])[0]
                nals.append(bytes(payload[pos + 2:pos + 2 + ln]))
                pos += 2 + ln
        elif t == 28:
            ind, hdr = payload[0], payload[1]
            if hdr & 0x80:
                fu = bytearray([(ind & 0xE0) | (hdr & 0x1F)])
                fu += payload[2:]
            elif fu is not None:
                fu += payload[2:]
            else:
                broken = True
            if hdr & 0x40 and fu is not None:
                nals.append(bytes(fu))
                fu = None
        elif 1 <= t <= 23:
            nals.append(bytes(payload))
        if marker:
            flush(True)
    if cur_ts is not None:
        flush(False)
    return aus


def depacketize_aac(payload: bytes) -> List[bytes]:
    """RFC 3640 AAC-hbr: devolve os AUs do pacote."""
    if len(payload) < 2:
        return []
    hlen_bits = struct.unpack(">H", payload[:2])[0]
    nh = hlen_bits // 16
    pos = 2 + (hlen_bits + 7) // 8
    sizes = [struct.unpack(">H", payload[2 + 2 * i:4 + 2 * i])[0] >> 3 for i in range(nh)]
    out = []
    for s in sizes:
        out.append(payload[pos:pos + s])
        pos += s
    return out


# ================================================================== FALHAS DE REDE
class Impairer:
    """Injeta perda, perda em rajada, reordenacao, duplicacao e jitter. Tempos em segundos
    (relogio do chamador). A ordem so muda se `reorder` > 0 (o jitter e monotonico)."""

    def __init__(self, rng: random.Random, loss: float = 0.0, burst: int = 0, reorder: float = 0.0,
                 duplicate: float = 0.0, jitter_ms: float = 0.0, loss_target: str = "all"):
        self.rng, self.loss, self.burst = rng, loss, max(0, burst)
        self.reorder, self.duplicate, self.jitter = reorder, duplicate, jitter_ms / 1000.0
        self.loss_target = loss_target
        self.dropped: List[Pkt] = []
        self._burst_left = 0
        self._held: Optional[Pkt] = None
        self._last_t = 0.0

    @property
    def active(self) -> bool:
        return bool(self.loss or self.burst or self.reorder or self.duplicate or self.jitter)

    def process(self, pkt: Pkt, t: float) -> List[Tuple[float, Pkt]]:
        rng = self.rng
        if self.loss_target == "all" or pkt.kind in ("v", "f"):
            if self._burst_left > 0:
                self._burst_left -= 1
                self.dropped.append(pkt)
                return []
            if self.loss and rng.random() * 100.0 < self.loss:
                self._burst_left = max(0, self.burst - 1)
                self.dropped.append(pkt)
                return []
        tt = t
        if self.jitter:
            tt = max(self._last_t, t + rng.random() * self.jitter)
        self._last_t = max(self._last_t, tt)
        if self._held is not None:
            held, self._held = self._held, None
            outs = [(tt, pkt), (tt, held)]
        elif self.reorder and rng.random() * 100.0 < self.reorder:
            self._held = pkt
            return []
        else:
            outs = [(tt, pkt)]
        if self.duplicate and rng.random() * 100.0 < self.duplicate:
            outs.append((tt, pkt))
        return outs

    def flush(self) -> List[Tuple[float, Pkt]]:
        if self._held is None:
            return []
        held, self._held = self._held, None
        return [(self._last_t, held)]


# ================================================================== SESSAO (parametros)
class SessionParams:
    def __init__(self, session_id: int, nonce_s: bytes, vssrc: int, assrc: int, vseq0: int, aseq0: int,
                 abase: int):
        self.session_id, self.nonce_s = session_id, nonce_s
        self.vssrc, self.assrc, self.vseq0, self.aseq0, self.abase = vssrc, assrc, vseq0, aseq0, abase


def _rand_bytes(rng: random.Random, n: int) -> bytes:
    return rng.getrandbits(8 * n).to_bytes(n, "big")


def derive_params(rng: random.Random) -> SessionParams:
    """Sorteia os parametros da sessao. Com um Random semeado e determinista
    (ordem fixa de sorteio; o nonceR, quando sintetico, deve ser sorteado antes)."""
    session_id = rng.getrandbits(32) or 1
    nonce_s = _rand_bytes(rng, 16)
    vssrc = rng.getrandbits(32)
    assrc = rng.getrandbits(32)
    while assrc == vssrc:
        assrc = rng.getrandbits(32)
    return SessionParams(session_id, nonce_s, vssrc, assrc, rng.getrandbits(16), rng.getrandbits(16),
                         rng.getrandbits(32))


def b64(data: bytes) -> str:
    return base64.b64encode(data).decode("ascii")


def json_line(obj: dict) -> bytes:
    return (json.dumps(obj, separators=(",", ":"), ensure_ascii=False) + "\n").encode("utf-8")


def video_fields(vclip: VideoClip, vssrc: int) -> dict:
    out = {"codec": vclip.codec, "width": vclip.width, "height": vclip.height, "fps": vclip.fps,
           "bitrateKbps": vclip.bitrate_kbps, "ssrc": vssrc, "pt": 96}
    if vclip.vps is not None:
        out["vps"] = b64(vclip.vps)            # so no HEVC, como o WELCOME do app
    out.update({"sps": b64(vclip.sps), "pps": b64(vclip.pps), "orientation": 0})
    return out


def audio_fields(aclip: AudioClip, assrc: int) -> dict:
    return {"codec": "aac", "rate": aclip.rate, "channels": aclip.channels, "ssrc": assrc, "pt": 97,
            "config": b64(aclip.asc)}


def build_welcome(device_name: str, params: SessionParams, vclip: VideoClip, aclip: AudioClip,
                  latency_ms: int, feedback_port: int, aead: bool, keyframe_ms: int,
                  source_proof: Optional[bytes] = None, nack: bool = False, fec_k: int = 0,
                  fec_ssrc: int = 0) -> dict:
    w = {"type": "WELCOME", "protocolVersion": 2, "sessionId": params.session_id,
            "deviceName": device_name, "nonce": b64(params.nonce_s),
            "video": video_fields(vclip, params.vssrc), "audio": audio_fields(aclip, params.assrc),
            "net": {"mtu": 1200, "latencyMs": latency_ms, "fecK": fec_k, "nack": nack,
                    "feedbackPort": feedback_port, "aead": aead},
            "keyframeIntervalMs": keyframe_ms}
    if fec_k > 0:
        w["net"]["fecSsrc"] = fec_ssrc & MASK32
        w["net"]["fecPt"] = FEC_PT
    if source_proof:
        w["auth"] = {"proof": b64(source_proof)}
    return w


def build_hello(client_id: str, nonce_r: bytes, kt: bytes, aead_cap: bool, udp_port: int = 50123,
                client_name: str = "OBS (PC)") -> dict:
    return {"type": "HELLO", "protocolVersion": 2, "clientId": client_id, "clientName": client_name,
            "nonce": b64(nonce_r),
            "caps": {"video": ["h264"], "audio": ["aac"], "nack": True, "fec": True, "aead": aead_cap},
            "udpPort": udp_port,
            "auth": {"scheme": "link-token", "proof": b64(hello_proof(kt, nonce_r))}}


def make_engine(vclip: VideoClip, aclip: AudioClip, params: SessionParams, aead_keys: Optional[Tuple[bytes, bytes]],
                video_ts_offset: int = 0, vseq0: Optional[int] = None, aseq0: Optional[int] = None) -> Engine:
    vs = RtpStream(params.vssrc, 96, params.vseq0 if vseq0 is None else vseq0)
    as_ = RtpStream(params.assrc, 97, params.aseq0 if aseq0 is None else aseq0)
    gcm = salt = None
    if aead_keys:
        gcm, salt = AesGcm(aead_keys[0]), aead_keys[1]
    return Engine(vclip, aclip, vs, as_, video_ts_offset, params.abase, gcm, salt or b"")


# ================================================================== CAPTURA (--dump-capture)
def _json_compact_lines(meta: dict) -> str:
    """JSON legivel e compacto: um campo por linha (e uma entrada por linha em 'expected')."""
    def dumps(v) -> str:
        return json.dumps(v, separators=(",", ":"), ensure_ascii=False)

    lines = []
    for k, v in meta.items():
        if k == "expected":
            sub = []
            for k2, v2 in v.items():
                if isinstance(v2, list) and v2 and isinstance(v2[0], dict):
                    sub.append(" %s:[\n  %s\n ]" % (dumps(k2), ",\n  ".join(dumps(e) for e in v2)))
                else:
                    sub.append(" %s:%s" % (dumps(k2), dumps(v2)))
            lines.append("%s:{\n%s\n}" % (dumps(k), ",\n".join(sub)))
        else:
            lines.append("%s:%s" % (dumps(k), dumps(v)))
    return "{\n" + ",\n".join(lines) + "\n}\n"


def dump_capture(args: argparse.Namespace) -> int:
    out_dir = args.dump_capture
    if not args.frames or args.frames < 1:
        log.error("--dump-capture exige --frames N")
        return 2
    if not args.token:
        log.error("--dump-capture exige --token")
        return 2
    os.makedirs(out_dir, exist_ok=True)
    ffmpeg = find_ffmpeg(args.ffmpeg)
    frames, fps = args.frames, args.fps
    duration_s = frames / float(fps)
    vclip = make_video_clip(ffmpeg, args.width, args.height, fps, args.bitrate_kbps,
                            args.keyframe_interval_ms, frames)
    aclip = make_audio_clip(ffmpeg, duration_s + 0.3, args.audio_bitrate_kbps)
    seed = args.seed if args.seed is not None else 1
    rng = random.Random("bsp-session-%d" % seed)
    nonce_r = _rand_bytes(rng, 16)
    params = derive_params(rng)
    kt = token_to_kt(args.token)
    aead = not args.no_aead
    keys = derive_session_keys(kt, nonce_r, params.nonce_s, params.session_id) if aead else None
    eng = make_engine(vclip, aclip, params, keys, args.video_ts_offset, args.video_seq_start,
                      args.audio_seq_start)
    imp = Impairer(random.Random("bsp-fault-%d" % seed), args.loss, args.burst_loss, args.reorder,
                   args.duplicate, args.jitter, args.loss_target)

    welcome = build_welcome(args.name, params, vclip, aclip, args.latency, args.feedback_port, aead,
                            args.keyframe_interval_ms, welcome_proof(kt, nonce_r, params.nonce_s))
    welcome_line = json_line(welcome)
    hello = build_hello(args.client_id, nonce_r, kt, aead)
    hello_line = json_line(hello)

    # 1) gera todos os pacotes com seu instante nominal (relogio simulado, sem sleep)
    nominal: List[Tuple[float, int, Pkt]] = []
    au_log: List[Tuple[int, AccessUnit]] = []
    vint = 1.0 / fps
    for i in range(frames):
        pk = eng.video_frame(i)
        au_log.append((pk[0].ts if pk else 0, eng.last_au))  # type: ignore[arg-type]
        n = len(pk)
        for j, p in enumerate(pk):
            nominal.append((i * vint + (vint / 3.0) * j / n, len(nominal), p))
    n_audio = int(-(-duration_s * AUDIO_RATE // AUDIO_FRAME))
    aint = AUDIO_FRAME / float(AUDIO_RATE)
    for k in range(n_audio):
        for p in eng.audio_frame(k):
            nominal.append((k * aint, len(nominal), p))
    nominal.sort(key=lambda e: (e[0], e[1]))

    # 2) injeta falhas na ordem do tempo
    events: List[Tuple[int, int, int, bytes]] = []     # (t_ms, ordem, tipo, bytes)
    seqno = itertools.count(1)
    for t, _, p in nominal:
        for tt, pp in imp.process(p, t):
            events.append((int(round(tt * 1000)), next(seqno), 0, pp.data))
    for tt, pp in imp.flush():
        events.append((int(round(tt * 1000)), next(seqno), 0, pp.data))

    # 3) controle: WELCOME, META, HEARTBEAT e SR a cada 1 s
    ctrl = [(0, 0, 1, welcome_line),
            (0, 1, 1, json_line({"type": "META", "orientation": 0, "lens": "1x", "battery": 73,
                                 "rec": False, "thermal": 0}))]
    secs = 1
    while secs * 1000 < duration_s * 1000:
        t_ms = secs * 1000
        ctrl.append((t_ms, 2 * secs, 1, json_line({"type": "HEARTBEAT", "id": secs, "ts": t_ms})))
        ctrl.append((t_ms, 2 * secs + 1, 1, json_line(sr_message(
            SIM_NTP_BASE_MS + t_ms, eng.video_ts(secs), eng.audio_ts(secs), params.vssrc, params.assrc))))
        secs += 1
    records = [(t, 0, o, ty, b) for (t, o, ty, b) in ctrl] + [(t, 1, o, ty, b) for (t, o, ty, b) in events]
    records.sort(key=lambda r: (r[0], r[1], r[2]))

    name = args.capture_name
    bin_path = os.path.join(out_dir, name + ".bin")
    with open(bin_path, "wb") as f:
        f.write(CAPTURE_MAGIC)
        for t, _, _, ty, data in records:
            f.write(struct.pack("<BII", ty, t, len(data)))
            f.write(data)

    dropped_v = [p.seq for p in imp.dropped if p.kind == "v"]
    dropped_a = [p.seq for p in imp.dropped if p.kind == "a"]
    hit = sorted({p.au for p in imp.dropped if p.kind == "v"})
    hit_set = set(hit)
    vaus = []
    for i, (ts, au) in enumerate(au_log):
        e = {"ts": ts, "key": au.key, "size": len(au.annexb), "sha256": au.sha256}
        if i in hit_set:
            e["hit"] = True
        vaus.append(e)
    aaus = []
    for k in range(n_audio):
        fr = aclip.frames[k % len(aclip.frames)]
        aaus.append({"ts": (params.abase + AUDIO_FRAME * k) & MASK32, "size": len(fr),
                     "sha256": hashlib.sha256(fr).hexdigest()})
    meta = {
        "format": "BSPCAP1: 8 bytes 'BSPCAP1\\n' + registros [u8 tipo (0=UDP midia, 1=TCP controle "
                  "fonte->receptor) | u32 LE tempo_ms | u32 LE comprimento | bytes]",
        "token": args.token, "clientId": args.client_id, "nonceR": b64(nonce_r), "nonceS": b64(params.nonce_s),
        "sessionId": params.session_id, "aead": aead,
        "welcomeLine": welcome_line.decode("utf-8").rstrip("\n"),
        "helloLine": hello_line.decode("utf-8").rstrip("\n"),
        "video": {"ssrc": params.vssrc, "pt": 96, "width": vclip.width, "height": vclip.height, "fps": fps,
                  "seqStart": args.video_seq_start if args.video_seq_start is not None else params.vseq0},
        "audio": {"ssrc": params.assrc, "pt": 97, "rate": aclip.rate, "channels": aclip.channels,
                  "seqStart": args.audio_seq_start if args.audio_seq_start is not None else params.aseq0},
        "expected": {
            "note": "videoAUs.size = bytes do Annex-B reconstruido (start code 00 00 00 01, todos os NALs "
                    "do AU, SPS/PPS inline); audioAUs.size/sha256 = quadro AAC cru. 'hit' = AU atingido "
                    "por perda (inclui o STAP-A de SPS/PPS do IDR).",
            "videoAUs": vaus, "audioAUs": aaus,
            "droppedSeqVideo": dropped_v, "droppedSeqAudio": dropped_a,
            "framesCompleteWithoutLoss": len(au_log) - len(hit),
            "hitVideoAUs": hit,
        },
        "params": {"seed": seed, "loss": args.loss, "lossTarget": args.loss_target,
                   "burstLoss": args.burst_loss, "reorder": args.reorder, "duplicate": args.duplicate,
                   "jitterMs": args.jitter, "frames": frames, "audioFrames": n_audio,
                   "videoBitrateKbps": args.bitrate_kbps, "audioBitrateKbps": args.audio_bitrate_kbps},
    }
    with open(os.path.join(out_dir, name + ".json"), "w", encoding="utf-8", newline="\n") as f:
        f.write(_json_compact_lines(meta))
    keys_hit = [a for a in hit if au_log[a][1].key]
    key_ok = sum(1 for i, (_, au) in enumerate(au_log) if au.key and i not in hit_set)
    log.info("captura %s: %d registros, %d bytes; AUs video=%d (atingidos=%d, IDR atingidos=%d, IDR intactos=%d); "
             "seq video perdidos=%d", name, len(records), os.path.getsize(bin_path), len(au_log), len(hit),
             len(keys_hit), key_ok, len(dropped_v))
    return 0


def read_capture(base: str) -> Tuple[List[Tuple[int, int, bytes]], dict]:
    """Le NOME.bin/NOME.json (base sem extensao). Devolve (registros, metadados)."""
    with open(base + ".json", "r", encoding="utf-8") as f:
        meta = json.load(f)
    with open(base + ".bin", "rb") as f:
        raw = f.read()
    if raw[:8] != CAPTURE_MAGIC:
        raise ValueError("cabecalho BSPCAP1 ausente")
    pos, recs = 8, []
    while pos < len(raw):
        ty, t, ln = struct.unpack("<BII", raw[pos:pos + 9])
        pos += 9
        recs.append((ty, t, raw[pos:pos + ln]))
        pos += ln
    return recs, meta


def verify_capture(base: str, verbose: bool = True) -> dict:
    """Decifra, remonta e compara uma captura com o `expected` do JSON (referencia para o
    receptor). Devolve contadores; `ok` e True se tudo que deveria estar intacto esta."""
    recs, meta = read_capture(base)
    kt = token_to_kt(meta["token"])
    nonce_r, nonce_s = base64.b64decode(meta["nonceR"]), base64.b64decode(meta["nonceS"])
    gcm = salt = None
    if meta["aead"]:
        k, salt = derive_session_keys(kt, nonce_r, nonce_s, meta["sessionId"])
        gcm = AesGcm(k)
    vssrc, assrc = meta["video"]["ssrc"], meta["audio"]["ssrc"]
    roc: Dict[int, _RocEstimator] = {vssrc: _RocEstimator(), assrc: _RocEstimator()}
    vpk_map: Dict[int, Tuple[int, int, int, bytes]] = {}      # extseq -> pacote (remove duplicatas)
    apk: List[Tuple[int, bytes]] = []
    stats = {"datagrams": 0, "bad_tag": 0, "ok": True, "errors": []}
    for ty, _, data in recs:
        if ty != 0:
            continue
        p = parse_rtp(data)
        if p is None:
            stats["errors"].append("datagrama invalido")
            continue
        marker, pt, seq, ts, ssrc, hdr, rest = p
        stats["datagrams"] += 1
        ext = roc.setdefault(ssrc, _RocEstimator()).extseq(seq)
        if gcm is not None:
            try:
                rest = gcm.open(gcm_nonce(salt, ssrc, ext), hdr, rest)
            except ValueError:
                stats["bad_tag"] += 1
                continue
        if ssrc == vssrc:
            vpk_map[ext] = (seq, ts, marker, rest)
        elif ssrc == assrc:
            apk.append((ts, rest))
    exp = meta["expected"]
    vpk = [vpk_map[k] for k in sorted(vpk_map)]                # reordena por extseq
    got = {ts: (nals, ok) for ts, nals, ok in depacketize_video(vpk)}
    v_ok = v_missing = 0
    for au in exp["videoAUs"]:
        nals_ok = got.get(au["ts"])
        if nals_ok and nals_ok[1]:
            annexb = b"".join(b"\x00\x00\x00\x01" + n for n in nals_ok[0])
            same = hashlib.sha256(annexb).hexdigest() == au["sha256"]
            if same:
                v_ok += 1
            elif au.get("hit"):
                v_missing += 1          # perda na fronteira (ex.: STAP-A): AU incompleto, como esperado
            else:
                stats["errors"].append("AU de video ts=%d com hash diferente" % au["ts"])
        else:
            v_missing += 1
            if not au.get("hit"):
                stats["errors"].append("AU de video ts=%d deveria estar intacto" % au["ts"])
    a_map: Dict[int, bytes] = {}
    for ts, payload in apk:
        aus = depacketize_aac(payload)
        if aus:
            a_map[ts] = aus[0]
    a_ok = 0
    for au in exp["audioAUs"]:
        fr = a_map.get(au["ts"])
        if fr is not None and hashlib.sha256(fr).hexdigest() == au["sha256"]:
            a_ok += 1
        else:
            stats["errors"].append("AU de audio ts=%d ausente/diferente" % au["ts"])
    stats.update(video_ok=v_ok, video_incomplete=v_missing, audio_ok=a_ok,
                 video_total=len(exp["videoAUs"]), audio_total=len(exp["audioAUs"]))
    stats["ok"] = not stats["errors"] and not stats["bad_tag"]
    if verbose:
        print("%s: datagramas=%d, video %d/%d integros (%d incompletos), audio %d/%d, tags invalidas=%d -> %s" % (
            os.path.basename(base), stats["datagrams"], v_ok, stats["video_total"], v_missing, a_ok,
            stats["audio_total"], stats["bad_tag"], "OK" if stats["ok"] else "FALHOU"))
        for e in stats["errors"][:10]:
            print("   -", e)
    return stats


# ================================================================== RETORNO UDP
FB_TYPES = {1: "REPORT", 2: "NACK", 3: "PLI", 4: "SR_ECHO"}


def parse_feedback(data: bytes) -> Optional[Tuple[str, dict]]:
    """Valida e interpreta um pacote de retorno (little-endian). None se malformado."""
    if len(data) < 6 or data[0:2] != b"BF" or data[2] != 2:
        return None
    ftype, blen = data[3], struct.unpack("<H", data[4:6])[0]
    if len(data) != 6 + blen:
        return None
    body = data[6:]
    if ftype == 1 and blen == 16:
        ts, hi, lf, jit, dg, buf, kbps, lfa = struct.unpack("<IHBHhHHB", body)
        return "REPORT", {"ts_ms": ts, "highestSeqV": hi, "lossFracV": lf, "jitterMs": jit,
                          "delayGradUs": dg, "bufferMs": buf, "recvKbps": kbps, "lossFracA": lfa}
    if ftype == 2 and blen == 8:
        ssrc, base, mask = struct.unpack("<IHH", body)
        return "NACK", {"ssrc": ssrc, "baseSeq": base, "bitmask": mask}
    if ftype == 3 and blen == 4:
        return "PLI", {"ssrc": struct.unpack("<I", body)[0]}
    if ftype == 4:
        return "SR_ECHO", {"len": blen}
    return None


# ================================================================== mDNS
MDNS_GROUP, MDNS_PORT = "224.0.0.251", 5353
MDNS_SERVICE = "_bsp._tcp.local"
T_A, T_PTR, T_TXT, T_SRV, T_ANY = 1, 12, 16, 33, 255


def dns_name(name: str) -> bytes:
    out = b""
    for label in name.strip(".").split("."):
        raw = label.encode("utf-8")
        if not 0 < len(raw) < 64:
            raise ValueError("rotulo DNS invalido: %r" % label)
        out += bytes([len(raw)]) + raw
    return out + b"\x00"


def _rr(name: str, rtype: int, ttl: int, rdata: bytes, flush: bool) -> bytes:
    rclass = 1 | (0x8000 if flush else 0)
    return dns_name(name) + struct.pack("!HHIH", rtype, rclass, ttl, len(rdata)) + rdata


def build_mdns_response(instance: str, host: str, port: int, txt: List[str], ips: List[str],
                        ttl: int = 120) -> bytes:
    """Resposta DNS-SD: PTR (resposta); SRV, TXT e A (adicionais). Sem compressao de nomes."""
    inst_fqdn = "%s.%s" % (instance, MDNS_SERVICE)
    ptr = _rr(MDNS_SERVICE, T_PTR, ttl, dns_name(inst_fqdn), False)
    srv = _rr(inst_fqdn, T_SRV, ttl, struct.pack("!HHH", 0, 0, port) + dns_name(host), True)
    txt_data = b"".join(bytes([len(s.encode("utf-8"))]) + s.encode("utf-8") for s in txt) or b"\x00"
    txtr = _rr(inst_fqdn, T_TXT, ttl, txt_data, True)
    arr = b"".join(_rr(host, T_A, ttl, socket.inet_aton(ip), True) for ip in ips)
    header = struct.pack("!HHHHHH", 0, 0x8400, 0, 1, 0, 2 + len(ips))
    return header + ptr + srv + txtr + arr


def _dns_read_name(data: bytes, pos: int) -> Tuple[str, int]:
    labels, end, jumps = [], -1, 0
    while True:
        if pos >= len(data):
            raise ValueError("nome truncado")
        n = data[pos]
        if n == 0:
            pos += 1
            break
        if n & 0xC0 == 0xC0:
            if pos + 1 >= len(data):
                raise ValueError("ponteiro truncado")
            if end < 0:
                end = pos + 2
            pos = ((n & 0x3F) << 8) | data[pos + 1]
            jumps += 1
            if jumps > 20:
                raise ValueError("laco de compressao")
            continue
        if n & 0xC0:
            raise ValueError("rotulo invalido")
        labels.append(data[pos + 1:pos + 1 + n].decode("utf-8", "replace"))
        pos += 1 + n
    return ".".join(labels), (end if end >= 0 else pos)


def parse_mdns_query(data: bytes) -> List[Tuple[str, int, bool]]:
    """Perguntas (nome em minusculas, tipo, bit QU) de um pacote de CONSULTA; [] se for
    resposta ou malformado."""
    try:
        _id, flags, qd = struct.unpack("!HHH", data[:6])
        if flags & 0x8000:
            return []
        pos, out = 12, []
        for _ in range(qd):
            name, pos = _dns_read_name(data, pos)
            qtype, qclass = struct.unpack("!HH", data[pos:pos + 4])
            pos += 4
            out.append((name.lower(), qtype, bool(qclass & 0x8000)))
        return out
    except (ValueError, struct.error):
        return []


def local_ipv4s() -> List[str]:
    ips: List[str] = []
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("192.0.2.1", 9))           # nao envia nada: so descobre a rota padrao
        ips.append(s.getsockname()[0])
        s.close()
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if not ip.startswith("127.") and ip not in ips:
                ips.append(ip)
    except OSError:
        pass
    return [ip for ip in ips if not ip.startswith("0.")]


def route_ip_for(peer: str) -> Optional[str]:
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect((peer, 9))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except OSError:
        return None


class MdnsResponder(threading.Thread):
    """Responde consultas PTR/SRV/TXT/A de `_bsp._tcp.local` (melhor esforco)."""

    def __init__(self, name: str, port: int, txt_fn: Callable[[], List[str]]):
        super().__init__(name="mdns", daemon=True)
        self.instance = "BDSM (%s)" % name
        self.host = "bsp-%s.local" % "".join(c for c in name.lower() if c.isalnum() or c == "-")[:20].strip("-")
        self.port, self.txt_fn = port, txt_fn
        self.sock: Optional[socket.socket] = None
        self.stop_ev = threading.Event()

    def start_ok(self) -> bool:
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            if hasattr(socket, "SO_REUSEPORT"):
                try:
                    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
                except OSError:
                    pass
            s.bind(("", MDNS_PORT))
            s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
            s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
            joined = 0
            for ip in local_ipv4s() or ["0.0.0.0"]:
                try:
                    s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                                 socket.inet_aton(MDNS_GROUP) + socket.inet_aton(ip))
                    joined += 1
                except OSError:
                    continue
            if not joined:
                s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                             socket.inet_aton(MDNS_GROUP) + socket.inet_aton("0.0.0.0"))
            s.settimeout(0.5)
            self.sock = s
        except OSError as e:
            log.warning("mDNS indisponivel (%s); seguindo sem mDNS", e)
            return False
        self.start()
        return True

    def _packet(self, ips: List[str], ttl: int = 120) -> bytes:
        return build_mdns_response(self.instance, self.host, self.port, self.txt_fn(), ips, ttl)

    def _multicast(self, ttl: int = 120) -> None:
        ips = local_ipv4s()
        if not ips or not self.sock:
            return
        try:
            self.sock.sendto(self._packet(ips, ttl), (MDNS_GROUP, MDNS_PORT))
        except OSError as e:
            log.debug("mDNS multicast falhou: %s", e)

    def run(self) -> None:
        assert self.sock is not None
        inst_fqdn = ("%s.%s" % (self.instance, MDNS_SERVICE)).lower()
        mine = {MDNS_SERVICE, inst_fqdn, self.host.lower()}
        self._multicast()
        last_announce = time.monotonic()
        while not self.stop_ev.is_set():
            if time.monotonic() - last_announce > 60:
                self._multicast()
                last_announce = time.monotonic()
            try:
                data, addr = self.sock.recvfrom(9000)
            except socket.timeout:
                continue
            except OSError:
                break
            qs = [q for q in parse_mdns_query(data)
                  if q[0] in mine and q[1] in (T_PTR, T_SRV, T_TXT, T_A, T_ANY)]
            if not qs:
                continue
            try:
                if any(q[2] for q in qs) or addr[1] != MDNS_PORT:
                    ip = route_ip_for(addr[0])
                    self.sock.sendto(self._packet([ip] if ip else local_ipv4s()), addr)
                else:
                    self._multicast()
                log.debug("mDNS: consulta respondida")
            except OSError as e:
                log.debug("mDNS: resposta falhou: %s", e)

    def stop(self) -> None:
        self.stop_ev.set()
        if self.sock:
            self._multicast(ttl=0)          # goodbye
            try:
                self.sock.close()
            except OSError:
                pass


# ================================================================== SERVIDOR
def mask_ip(ip: str) -> str:
    parts = ip.split(".")
    return ".".join(parts[:2] + ["x", "x"]) if len(parts) == 4 else "?"


def safe_text(s: object, limit: int = 40) -> str:
    return "".join(c for c in str(s) if c.isprintable())[:limit]


class _Abort(Exception):
    """Encerra a sessao (opcionalmente enviando ERROR antes)."""

    def __init__(self, reason: str, code: Optional[str] = None, extra: Optional[dict] = None):
        super().__init__(reason)
        self.reason, self.code, self.extra = reason, code, extra or {}


class LineReader:
    """Le linhas terminadas em \\n de um socket, com limite de 8 KiB por linha."""

    def __init__(self, sock: socket.socket):
        self.sock, self.buf = sock, b""

    def poll(self, timeout: float) -> Optional[bytes]:
        while True:
            i = self.buf.find(b"\n")
            if i >= 0:
                line, self.buf = self.buf[:i], self.buf[i + 1:]
                if len(line) > MAX_LINE:
                    raise _Abort("linha de controle maior que 8 KiB", "FORMAT")
                return line.rstrip(b"\r")
            if len(self.buf) > MAX_LINE:
                raise _Abort("linha de controle maior que 8 KiB", "FORMAT")
            r, _, _ = select.select([self.sock], [], [], max(0.0, timeout))
            if not r:
                return None
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("conexao fechada pelo receptor")
            self.buf += chunk
            timeout = 0.0


class MediaThread(threading.Thread):
    """Envia a midia em tempo real: um quadro de video e de audio por tick, pacotes
    espalhados em 1/3 do intervalo do quadro (pacing), com injecao de falhas opcional."""

    def __init__(self, engine: Engine, dest: Tuple[str, int], args: argparse.Namespace, label: str,
                 nack: bool = False, fec_k: int = 0, on_idr_request: Optional[Callable[[str], None]] = None):
        super().__init__(name="media-" + label, daemon=True)
        self.engine, self.dest, self.args = engine, dest, args
        self.stop_ev = threading.Event()
        self.wake_ev = threading.Event()
        # ---- Fase 2
        self.nack, self.fec_k = nack, fec_k
        self.fec_active = fec_k > 0 and args.fec == "on"
        self.on_idr_request = on_idr_request
        self.nack_queue: "collections.deque[Tuple[int, List[int]]]" = collections.deque()
        self.ring: Dict[Tuple[int, int], Tuple[float, Pkt]] = {}
        self.ring_order: "collections.deque[Tuple[float, Tuple[int, int]]]" = collections.deque()
        self.tx_window: "collections.deque[Tuple[float, int]]" = collections.deque()
        self.tx_bytes = 0
        self.rtx_window: "collections.deque[Tuple[float, int]]" = collections.deque()
        self.rtx_bytes = 0
        self.cap_blocked_since: Optional[float] = None
        self.stats = {"nack_pedidos": 0, "retransmitidos": 0, "fora_do_anel": 0, "barrados_teto": 0,
                      "fec_enviados": 0, "idr_por_teto": 0, "fec_ligou": 0, "fec_desligou": 0}
        self.t0 = time.monotonic()
        self.factor = max(0.05, args.realtime_factor)
        self.sent = 0
        seed = args.seed if args.seed is not None else random.SystemRandom().getrandbits(32)
        self.imp = Impairer(random.Random("bsp-fault-%d-%s" % (seed, label)), args.loss, args.burst_loss,
                            args.reorder, args.duplicate, args.jitter, args.loss_target)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
        try:
            self.sock.setsockopt(socket.IPPROTO_IP, socket.IP_TOS, 0x88)     # AF41
        except OSError:
            pass

    def elapsed(self) -> float:
        """Tempo de midia (s) desde o inicio do envio (considera --realtime-factor)."""
        return (time.monotonic() - self.t0) * self.factor

    def _send(self, data: bytes) -> None:
        now = time.monotonic()
        self.tx_window.append((now, len(data)))
        self.tx_bytes += len(data)
        try:
            self.sock.sendto(data, self.dest)
            self.sent += 1
        except OSError:
            pass                         # ICMP de porta fechada etc.: o TCP decide a queda

    # ---- Fase 2: NACK (chamado pela thread de retorno; o trabalho e feito na thread de midia)
    def on_nack(self, ssrc: int, seqs: List[int]) -> None:
        if self.nack:
            self.nack_queue.append((ssrc & MASK32, seqs))
            self.wake_ev.set()

    def set_fec(self, on: bool) -> None:
        if self.fec_k > 0 and on != self.fec_active:
            self.fec_active = on
            self.stats["fec_ligou" if on else "fec_desligou"] += 1
            log.info("[%s] FEC %s", self.name, "LIGADA" if on else "desligada")

    def _remember(self, pkts: Sequence[Pkt], now: float) -> None:
        if not self.nack:
            return
        for p in pkts:
            if p.kind in ("v", "a"):
                ssrc = struct.unpack_from("!I", p.data, 8)[0]
                key = (ssrc, p.seq)
                self.ring[key] = (now, p)
                self.ring_order.append((now, key))

    def _expire(self, now: float) -> None:
        while self.ring_order and now - self.ring_order[0][0] > NACK_RING_S:
            t, key = self.ring_order.popleft()
            ent = self.ring.get(key)
            if ent is not None and ent[0] == t:
                del self.ring[key]
        while self.tx_window and now - self.tx_window[0][0] > 1.0:
            self.tx_bytes -= self.tx_window.popleft()[1]
        while self.rtx_window and now - self.rtx_window[0][0] > 1.0:
            self.rtx_bytes -= self.rtx_window.popleft()[1]

    def _serve_nacks(self, now: float, push: Callable[[float, Pkt], None]) -> None:
        blocked = served = False
        while self.nack_queue:
            ssrc, seqs = self.nack_queue.popleft()
            for seq in seqs:
                self.stats["nack_pedidos"] += 1
                ent = self.ring.get((ssrc, seq))
                if ent is None:
                    self.stats["fora_do_anel"] += 1
                    continue
                p = ent[1]
                if self.rtx_bytes + len(p.data) > NACK_CAP * self.tx_bytes:
                    self.stats["barrados_teto"] += 1
                    blocked = True
                    continue
                self.rtx_window.append((now, len(p.data)))
                self.rtx_bytes += len(p.data)
                self.stats["retransmitidos"] += 1
                served = True
                for tt, pp in self.imp.process(p, now):
                    push(tt, pp)
        if blocked:
            if self.cap_blocked_since is None:
                self.cap_blocked_since = now
            elif now - self.cap_blocked_since > NACK_BLOCK_IDR_S:
                self.stats["idr_por_teto"] += 1
                self.cap_blocked_since = now
                if self.on_idr_request:
                    self.on_idr_request("teto de 15% de retransmissao barrando NACK")
        elif served:
            self.cap_blocked_since = None

    def _with_fec(self, pkts: List[Pkt]) -> List[Pkt]:
        """Insere um pacote FEC logo apos cada grupo de K pacotes de video ou o fim do quadro."""
        if not self.fec_active or not pkts or pkts[0].kind != "v":
            return pkts
        out: List[Pkt] = []
        group: List[Pkt] = []
        for p in pkts:
            out.append(p)
            group.append(p)
            if len(group) >= self.fec_k or p.marker:
                out.append(self.engine.fec_packet(group))
                self.stats["fec_enviados"] += 1
                group = []
        if group:                                 # quadro sem M (nao deveria acontecer)
            out.append(self.engine.fec_packet(group))
            self.stats["fec_enviados"] += 1
        return out

    def run(self) -> None:
        eng, fac = self.engine, self.factor
        vint = 1.0 / eng.fps
        aint = AUDIO_FRAME / float(AUDIO_RATE)
        t0 = self.t0
        vi = ai = 0
        heap: List[Tuple[float, int, bytes]] = []
        cnt = itertools.count()
        next_rtcp = t0 + 1.0 / fac

        def push(tt: float, pp: Pkt) -> None:
            heapq.heappush(heap, (tt, next(cnt), pp.data))

        try:
            while not self.stop_ev.is_set():
                now = time.monotonic()
                self._expire(now)
                if self.nack_queue:
                    self._serve_nacks(now, push)
                for kind in ("v", "a"):
                    while True:
                        idx = vi if kind == "v" else ai
                        iv = vint if kind == "v" else aint
                        due = t0 + idx * iv / fac
                        if now - due > 0.5:                       # muito atrasado: pula quadros
                            idx = int((now - t0) * fac / iv)
                            due = t0 + idx * iv / fac
                            if kind == "v":
                                vi = idx
                            else:
                                ai = idx
                        if due > now:
                            break
                        pkts = eng.video_frame(idx) if kind == "v" else eng.audio_frame(idx)
                        self._remember(pkts, now)
                        pkts = self._with_fec(pkts)
                        span = iv / fac / 3.0
                        n = len(pkts)
                        for j, p in enumerate(pkts):
                            for tt, pp in self.imp.process(p, due + span * j / max(1, n)):
                                heapq.heappush(heap, (tt, next(cnt), pp.data))
                        if kind == "v":
                            vi += 1
                        else:
                            ai += 1
                if self.args.rtcp_sr and now >= next_rtcp and not eng.paused:
                    for sr in eng.rtcp_sr(time.time(), self.elapsed()):
                        self._send(sr)
                    next_rtcp = now + 1.0 / fac
                while heap and heap[0][0] <= now:
                    self._send(heapq.heappop(heap)[2])
                wake = min(heap[0][0] if heap else 1e18, t0 + vi * vint / fac, t0 + ai * aint / fac)
                self.wake_ev.wait(min(0.05, max(0.0005, wake - time.monotonic())))
                self.wake_ev.clear()
        finally:
            try:
                self.sock.close()
            except OSError:
                pass

    def stop(self) -> None:
        self.stop_ev.set()
        self.wake_ev.set()


class Session:
    """Uma conexao de controle (um receptor)."""

    def __init__(self, server: "SourceServer", conn: socket.socket, addr: Tuple[str, int]):
        self.server, self.conn, self.addr = server, conn, addr
        self.cfg = server.cfg
        self.tag = "%s:%d" % (mask_ip(addr[0]), addr[1])
        self.reader = LineReader(conn)
        self._send_lock = threading.Lock()
        self.engine: Optional[Engine] = None
        self.media: Optional[MediaThread] = None
        self.params: Optional[SessionParams] = None
        self.authed = False
        self.hello_at = time.monotonic()
        self.aead = False
        self.nack = False
        self.fec_k = 0
        self.fec_low_since: Optional[float] = None
        self.pending_hb: Dict[int, float] = {}
        self.msg_times: List[float] = []
        self.ready_at: Optional[float] = None
        self.last_pli = 0.0
        self.pli_count = 0
        self.pli_ignored = 0
        self.stop_requested = False
        self.thread = threading.Thread(target=self.run, name="sess-" + self.tag, daemon=True)

    # ---- envio de controle
    def send(self, obj: dict) -> None:
        data = json_line(obj)
        with self._send_lock:
            self.conn.sendall(data)

    def _error(self, code: str, message: str, extra: Optional[dict] = None) -> None:
        obj = {"type": "ERROR", "code": code, "message": message}
        obj.update(extra or {})
        try:
            self.send(obj)
        except OSError:
            pass

    # ---- ciclo de vida
    def run(self) -> None:
        try:
            self._handshake()
            self._serve()
        except _Abort as a:
            log.info("[%s] sessao encerrada: %s", self.tag, a.reason)
            if a.code:
                self._error(a.code, a.reason, a.extra)
        except (ConnectionError, OSError) as e:
            log.info("[%s] conexao encerrada (%s)", self.tag, e.__class__.__name__)
        except Exception:                                    # noqa: BLE001 - nunca derrubar o servidor
            log.exception("[%s] erro interno na sessao", self.tag)
            self._error("INTERNAL", "erro interno")
        finally:
            self._cleanup()

    def _cleanup(self) -> None:
        if self.media:
            self.media.stop()
        if self.stop_requested:
            try:
                self.send({"type": "BYE"})
            except OSError:
                pass
        try:
            self.conn.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.conn.close()
        except OSError:
            pass
        self.server.release(self)
        log.info("[%s] sessao liberada (datagramas enviados=%d, PLI=%d)", self.tag,
                 self.media.sent if self.media else 0, self.pli_count)
        if self.media and (self.nack or self.fec_k):
            log.info("[%s] recuperacao: %s", self.tag,
                     " ".join("%s=%d" % kv for kv in self.media.stats.items()))

    # ---- handshake
    def _handshake(self) -> None:
        deadline = time.monotonic() + AUTH_TIMEOUT_S
        line = None
        while line is None:
            if time.monotonic() >= deadline:
                raise _Abort("sem HELLO/autenticacao em %.0f s" % AUTH_TIMEOUT_S, "AUTH")
            line = self.reader.poll(0.1)
        try:
            hello = json.loads(line.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            raise _Abort("JSON invalido antes de autenticar", "FORMAT")
        if not isinstance(hello, dict) or hello.get("type") != "HELLO":
            raise _Abort("HELLO esperado", "AUTH")
        if hello.get("protocolVersion") != 2:
            raise _Abort("versao nao suportada", "VERSION", {"supported": [2]})
        try:
            nonce_r = base64.b64decode(str(hello.get("nonce", "")), validate=True)
        except (ValueError, TypeError):
            nonce_r = b""
        if len(nonce_r) != 16:
            raise _Abort("nonce do HELLO invalido (16 bytes em base64)", "FORMAT" if self.cfg.no_auth else "AUTH")
        srv = self.server
        if not self.cfg.no_auth:
            auth = hello.get("auth")
            try:
                proof = base64.b64decode(str(auth.get("proof", "")), validate=True) if isinstance(auth, dict) else b""
            except (ValueError, TypeError):
                proof = b""
            good = hmac.compare_digest(proof, hello_proof(srv.kt, nonce_r))
            legacy = hmac.compare_digest(proof, hello_proof(srv.kt, nonce_r, b"HELLO"))
            if not (good or legacy):
                raise _Abort("prova de autenticacao invalida", "AUTH")
            if legacy and not good:
                log.warning("[%s] receptor usou a prova LEGADA ('HELLO' em vez de 'BSP-HELLO')", self.tag)
        caps = hello.get("caps") if isinstance(hello.get("caps"), dict) else {}
        vcodec = self.server.vclip.codec
        for key, want in (("video", vcodec), ("audio", "aac")):
            lst = caps.get(key)
            if not isinstance(lst, list):
                continue
            names = {str(x).lower() for x in lst}
            if want == "hevc" and "h265" in names:
                names.add("hevc")
            if want not in names:
                # o app reinicia em H.264 quando o receptor nao tem HEVC; o simulador so recusa
                raise _Abort("sem %s em comum (%s)" % (key, want), "CODEC")
        aead = bool(srv.aead_enabled and caps.get("aead") is True)
        self.nack = bool(caps.get("nack") is True and not self.cfg.no_nack)
        want_fec = bool(caps.get("fec") is True and self.cfg.fec != "off")
        if self.cfg.seed is not None:
            rng = random.Random("bsp-live-%d-%d" % (self.cfg.seed, srv.next_session_no()))
        else:
            rng = random.SystemRandom()
        self.params = derive_params(rng)
        keys = derive_session_keys(srv.kt, nonce_r, self.params.nonce_s, self.params.session_id) if aead else None
        self.engine = make_engine(srv.vclip, srv.aclip, self.params, keys, self.cfg.video_ts_offset,
                                  self.cfg.video_seq_start, self.cfg.audio_seq_start)
        if want_fec and srv.fec_ssrc not in (self.params.vssrc, self.params.assrc):
            self.fec_k = FEC_K
            self.engine.fs = RtpStream(srv.fec_ssrc, FEC_PT, rng.getrandbits(16))
        welcome = build_welcome(self.cfg.name, self.params, srv.vclip, srv.aclip, self.cfg.latency,
                                srv.feedback_port, aead, self.cfg.keyframe_interval_ms,
                                welcome_proof(srv.kt, nonce_r, self.params.nonce_s) if srv.kt else None,
                                self.nack, self.fec_k, srv.fec_ssrc)
        self.send(welcome)
        self.authed = True
        self.hello_at = time.monotonic()
        self.aead = aead
        log.info("[%s] receptor autenticado: %s (aead=%s nack=%s fecK=%d); WELCOME enviado", self.tag,
                 safe_text(hello.get("clientName", hello.get("clientId", "?"))), aead, self.nack, self.fec_k)

    # ---- laco principal
    def _serve(self) -> None:
        t_next_hb = time.monotonic()
        t_next_meta = t_next_sr = 0.0
        hb_id = 0
        stop_at: Optional[float] = None
        start_at: Optional[float] = None
        fmt_at: Optional[float] = None
        while not self.server.stopping:
            line = self.reader.poll(0.05)
            while line is not None:
                self._handle(line)
                line = self.reader.poll(0.0)
            now = time.monotonic()
            if self.ready_at is None and now - self.hello_at > READY_TIMEOUT_S:
                raise _Abort("READY nao recebido em %.0f s" % READY_TIMEOUT_S, "INTERNAL")
            if now >= t_next_hb:
                hb_id += 1
                self.pending_hb[hb_id] = now
                self.send({"type": "HEARTBEAT", "id": hb_id, "ts": int(time.time() * 1000)})
                t_next_hb = now + HEARTBEAT_PERIOD_S
            if self.pending_hb and now - min(self.pending_hb.values()) > HEARTBEAT_TIMEOUT_S:
                raise _Abort("sem HEARTBEAT_ACK do receptor por %.0f s" % HEARTBEAT_TIMEOUT_S)
            if self.ready_at is not None and self.media is not None:
                if t_next_meta == 0.0:
                    t_next_meta = t_next_sr = now
                    cfg = self.cfg
                    stop_at = self.ready_at + cfg.stop_after if cfg.stop_after is not None else None
                    fmt_at = (self.ready_at + cfg.format_change_after
                              if cfg.format_change_after is not None and self.server.vclip2 else None)
                if now >= t_next_meta:
                    self.send({"type": "META", "orientation": 0, "lens": "1x", "battery": 73, "rec": False,
                               "thermal": 0})
                    t_next_meta = now + META_PERIOD_S
                if now >= t_next_sr:
                    el = self.media.elapsed()
                    eng = self.engine
                    self.send(sr_message(int(time.time() * 1000), eng.video_ts(el), eng.audio_ts(el),
                                         self.params.vssrc, self.params.assrc))
                    t_next_sr = now + 1.0
                if stop_at is not None and now >= stop_at:
                    self.engine.paused = True
                    self.send({"type": "STOP"})
                    log.info("[%s] STOP enviado (pausa)", self.tag)
                    stop_at = None
                    if self.cfg.start_after is not None:
                        start_at = now + self.cfg.start_after
                if start_at is not None and now >= start_at:
                    self.engine.force_idr = True
                    self.engine.paused = False
                    self.send({"type": "START"})
                    log.info("[%s] START enviado (retomando com IDR)", self.tag)
                    start_at = None
                if fmt_at is not None and now >= fmt_at:
                    v2 = self.server.vclip2
                    self.send({"type": "FORMAT", "video": video_fields(v2, self.params.vssrc),
                               "audio": audio_fields(self.server.aclip, self.params.assrc)})
                    self.engine.set_vclip(v2)
                    log.info("[%s] FORMAT enviado: %dx%d", self.tag, v2.width, v2.height)
                    fmt_at = None
        self.stop_requested = True

    # ---- Fase 2
    def request_idr(self, reason: str) -> bool:
        """IDR no proximo quadro, respeitando o limite do PLI (1 por 500 ms). Qualquer thread."""
        now = time.monotonic()
        if self.engine is None or now - self.last_pli < PLI_MIN_INTERVAL_S:
            self.pli_ignored += 1
            return False
        self.last_pli = now
        self.engine.force_idr = True
        log.info("[%s] IDR forcado: %s", self.tag, reason)
        return True

    def on_report(self, f: dict) -> None:
        """Liga/desliga a FEC desta sessao pela perda de video ANTES da recuperacao (lossFracV)."""
        media = self.media
        if media is None or self.fec_k == 0 or self.cfg.fec != "auto":
            return
        now = time.monotonic()
        loss = f["lossFracV"]
        if loss >= FEC_ON_LOSS:
            self.fec_low_since = None
            media.set_fec(True)
        elif loss <= FEC_OFF_LOSS:
            if self.fec_low_since is None:
                self.fec_low_since = now
            elif media.fec_active and now - self.fec_low_since >= FEC_OFF_AFTER_S:
                media.set_fec(False)
        else:
            self.fec_low_since = None

    def _handle(self, line: bytes) -> None:
        now = time.monotonic()
        self.msg_times = [t for t in self.msg_times if now - t < 1.0]
        self.msg_times.append(now)
        if len(self.msg_times) > RATE_LIMIT_MSGS:
            raise _Abort("receptor excedeu %d mensagens/s" % RATE_LIMIT_MSGS, "RATE")
        try:
            msg = json.loads(line.decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            log.warning("[%s] linha de controle nao e JSON; ignorada", self.tag)
            return
        if not isinstance(msg, dict):
            return
        t = msg.get("type")
        if t == "HEARTBEAT":
            self.send({"type": "HEARTBEAT_ACK", "id": msg.get("id"), "ts": msg.get("ts")})
        elif t == "HEARTBEAT_ACK":
            sent = self.pending_hb.pop(msg.get("id"), None) if isinstance(msg.get("id"), int) else None
            if sent is not None:
                log.debug("[%s] RTT do heartbeat: %.1f ms", self.tag, (now - sent) * 1000)
        elif t == "READY":
            port = msg.get("udpPort")
            if not isinstance(port, int) or not 0 < port < 65536:
                raise _Abort("READY com udpPort invalido", "FORMAT")
            if self.ready_at is None:
                self.ready_at = now
                self.media = MediaThread(self.engine, (self.addr[0], port), self.cfg, self.tag.replace(":", "-"),
                                         self.nack, self.fec_k, self.request_idr)
                self.media.start()
                self.server.note_streaming()
                log.info("[%s] READY: enviando midia para a porta UDP %d", self.tag, port)
        elif t == "BYE":
            raise _Abort("receptor enviou BYE")
        elif t == "ERROR":
            raise _Abort("receptor enviou ERROR %s" % safe_text(msg.get("code", "?"), 20))
        elif t == "TALLY":
            log.info("[%s] TALLY: %s", self.tag, safe_text(msg.get("state", "?"), 10))
        elif t == "HELLO":
            log.debug("[%s] HELLO repetido ignorado", self.tag)
        else:
            log.debug("[%s] mensagem desconhecida ignorada: %s", self.tag, safe_text(t, 20))


class SourceServer:
    def __init__(self, cfg: argparse.Namespace):
        self.cfg = cfg
        self.stopping = False
        self.lock = threading.Lock()
        self.sessions: List[Session] = []
        self.session_count = 0
        self.fb_stats = {"REPORT": 0, "NACK": 0, "PLI": 0, "SR_ECHO": 0, "bad": 0}
        fec_rng = random.Random("bsp-fec-%d" % cfg.seed) if cfg.seed is not None else random.SystemRandom()
        self.fec_ssrc = fec_rng.getrandbits(32)           # Fase 2: SSRC da FEC, comum a todas as sessoes
        self.kt: Optional[bytes] = token_to_kt(cfg.token) if cfg.token else None
        self.aead_enabled = not cfg.no_aead
        if self.aead_enabled and self.kt is None:
            log.warning("--no-auth sem --token: nao ha Kt para derivar a chave; AEAD desligado")
            self.aead_enabled = False
        if self.aead_enabled:
            mbps = benchmark_gcm_mbps(60)
            log.info("AES-GCM em Python puro: ~%.1f Mbit/s de capacidade", mbps)
            if cfg.bitrate_kbps > 3500 or mbps < cfg.bitrate_kbps * 1.5 / 1000.0:
                log.warning("bitrate alto para AEAD em Python puro (aceitavel ate ~3-4 Mbps); "
                            "use --no-aead ou reduza --bitrate-kbps")
        ffmpeg = find_ffmpeg(cfg.ffmpeg)
        log.info("gerando a midia de teste com ffmpeg (%dx%d @ %d fps, %d kbps)...", cfg.width, cfg.height,
                 cfg.fps, cfg.bitrate_kbps)
        nframes = max(cfg.fps, round(cfg.clip_seconds * cfg.fps))
        self.vclip = make_video_clip(ffmpeg, cfg.width, cfg.height, cfg.fps, cfg.bitrate_kbps,
                                     cfg.keyframe_interval_ms, nframes, cfg.codec)
        self.aclip = make_audio_clip(ffmpeg, cfg.clip_seconds, cfg.audio_bitrate_kbps)
        self.vclip2: Optional[VideoClip] = None
        if cfg.format_change_after is not None:
            w2, h2 = cfg.format_change_size
            self.vclip2 = make_video_clip(ffmpeg, w2, h2, cfg.fps, cfg.bitrate_kbps, cfg.keyframe_interval_ms,
                                          nframes, cfg.codec)
        self.tcp: Optional[socket.socket] = None
        self.fb: Optional[socket.socket] = None
        self.tcp_port = 0
        self.feedback_port = 0
        self.mdns: Optional[MdnsResponder] = None
        self.streaming = 0
        self._threads: List[threading.Thread] = []

    # ---- ciclo de vida
    def start(self) -> None:
        cfg = self.cfg
        self.fb = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
        self.fb.bind((cfg.bind, cfg.feedback_port))
        self.fb.settimeout(0.3)
        self.feedback_port = self.fb.getsockname()[1]
        self.tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.tcp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.tcp.bind((cfg.bind, cfg.port))
        self.tcp.listen(8)
        self.tcp.settimeout(0.3)
        self.tcp_port = self.tcp.getsockname()[1]
        for target, nm in ((self._accept_loop, "accept"), (self._feedback_loop, "feedback")):
            t = threading.Thread(target=target, name=nm, daemon=True)
            t.start()
            self._threads.append(t)
        if cfg.mdns:
            self.mdns = MdnsResponder(cfg.name, self.tcp_port, self._txt)
            if not self.mdns.start_ok():
                self.mdns = None
        log.info("fonte BSP '%s' escutando em TCP %d (retorno UDP %d); auth=%s aead=%s mdns=%s",
                 cfg.name, self.tcp_port, self.feedback_port, "off" if cfg.no_auth else "token",
                 "on" if self.aead_enabled else "off", "on" if self.mdns else "off")

    def stop(self) -> None:
        self.stopping = True
        if self.mdns:
            self.mdns.stop()
        for s in list(self.sessions):
            s.stop_requested = True
        deadline = time.monotonic() + 2.0
        while self.sessions and time.monotonic() < deadline:
            time.sleep(0.05)
        for sock in (self.tcp, self.fb):
            try:
                if sock:
                    sock.close()
            except OSError:
                pass

    def _txt(self) -> List[str]:
        c = self.cfg
        vc = "h264,hevc" if c.codec == "hevc" else "h264"   # como o app: H.264 primeiro
        return ["v=2", "id=%s" % self.device_id, "name=%s" % c.name, "vc=%s" % vc, "ac=aac",
                "res=%dx%d@%d" % (c.width, c.height, c.fps), "auth=link", "link=8080",
                "st=%s" % ("live" if self.streaming_now() else "idle")]

    device_id = str(uuid.uuid4())

    def streaming_now(self) -> bool:
        return any(s.media is not None for s in list(self.sessions))

    def note_streaming(self) -> None:
        self.streaming += 1

    def next_session_no(self) -> int:
        with self.lock:
            self.session_count += 1
            return self.session_count

    # ---- sessoes
    def _accept_loop(self) -> None:
        assert self.tcp is not None
        while not self.stopping:
            try:
                conn, addr = self.tcp.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            conn.settimeout(10.0)
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            with self.lock:
                busy = len(self.sessions) >= MAX_SESSIONS
                sess = None if busy else Session(self, conn, addr)
                if sess:
                    self.sessions.append(sess)
            if busy:
                threading.Thread(target=self._reject_busy, args=(conn, addr), daemon=True).start()
            else:
                sess.thread.start()
                log.info("[%s] conexao de controle aceita (%d/%d)", sess.tag, len(self.sessions), MAX_SESSIONS)

    def _reject_busy(self, conn: socket.socket, addr: Tuple[str, int]) -> None:
        log.info("[%s:%d] recusada: %d sessoes em uso (BUSY)", mask_ip(addr[0]), addr[1], MAX_SESSIONS)
        try:
            conn.sendall(json_line({"type": "ERROR", "code": "BUSY", "message": "maximo de sessoes atingido"}))
            conn.shutdown(socket.SHUT_WR)
            conn.settimeout(1.0)
            end = time.monotonic() + 1.0
            while time.monotonic() < end and conn.recv(1024):
                pass
        except OSError:
            pass
        finally:
            conn.close()

    def release(self, sess: Session) -> None:
        with self.lock:
            if sess in self.sessions:
                self.sessions.remove(sess)

    # ---- retorno UDP
    def _feedback_loop(self) -> None:
        assert self.fb is not None
        last_log = 0.0
        while not self.stopping:
            try:
                data, addr = self.fb.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                break
            parsed = parse_feedback(data)
            if parsed is None:
                self.fb_stats["bad"] += 1
                continue
            kind, f = parsed
            self.fb_stats[kind] += 1
            if kind == "REPORT":
                sess = self._session_for_report(addr[0], f["highestSeqV"])
                if sess is not None:
                    sess.on_report(f)
                now = time.monotonic()
                if now - last_log >= 1.0 or log.isEnabledFor(logging.DEBUG):
                    last_log = now
                    log.info("REPORT: perda V=%.1f%% A=%.1f%% jitter=%d ms grad=%d us buffer=%d ms rx=%d kbps seqV=%d",
                             f["lossFracV"] * 100 / 255.0, f["lossFracA"] * 100 / 255.0, f["jitterMs"],
                             f["delayGradUs"], f["bufferMs"], f["recvKbps"], f["highestSeqV"])
            elif kind == "PLI":
                self._on_pli(f["ssrc"], addr[0])
            elif kind == "NACK":
                self._on_nack(f, addr[0])

    def _session_for_report(self, ip: str, highest_seq_v: int) -> Optional[Session]:
        """O REPORT nao traz SSRC: escolhe, entre as sessoes desse IP, a de seq de video mais proximo."""
        with self.lock:
            cands = [s for s in self.sessions if s.addr[0] == ip and s.engine is not None]
        if len(cands) <= 1:
            return cands[0] if cands else None
        return min(cands, key=lambda s: min((s.engine.vs.seq - highest_seq_v) & 0xFFFF,
                                            (highest_seq_v - s.engine.vs.seq) & 0xFFFF))

    def _on_nack(self, f: dict, ip: str) -> None:
        ssrc = f["ssrc"]
        with self.lock:
            sess = next((s for s in self.sessions if s.params and s.addr[0] == ip
                         and ssrc in (s.params.vssrc, s.params.assrc)), None)
        if sess is None or sess.media is None or not sess.nack:
            log.debug("NACK ignorado (sessao sem nack): %s", f)
            return
        base, mask = f["baseSeq"], f["bitmask"]
        seqs = [base] + [(base + i + 1) & 0xFFFF for i in range(16) if mask >> i & 1]
        sess.media.on_nack(ssrc, seqs)

    def _on_pli(self, ssrc: int, ip: str) -> None:
        with self.lock:
            sess = next((s for s in self.sessions if s.params and s.params.vssrc == ssrc), None)
            if sess is None:
                sess = next((s for s in self.sessions if s.addr[0] == ip and s.engine), None)
        if sess is None or sess.engine is None:
            return
        now = time.monotonic()
        if now - sess.last_pli < PLI_MIN_INTERVAL_S:
            sess.pli_ignored += 1
            return
        sess.last_pli = now
        sess.pli_count += 1
        sess.engine.force_idr = True
        log.info("[%s] PLI recebido: IDR forcado no proximo quadro (total %d)", sess.tag, sess.pli_count)


# ================================================================== CLI
def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="bsp_source_sim.py",
        description="Simula a FONTE (celular) do protocolo BSP v2 para testar o receptor. "
                    "Veja a docstring do modulo para as decisoes de projeto.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="Exemplos:\n"
               "  python bsp_source_sim.py --token meu-token --mdns --name Scorpio\n"
               "  python bsp_source_sim.py --token t --no-aead --loss 3 --jitter 20 --seed 7\n"
               "  python bsp_source_sim.py --dump-capture DIR --capture-name x --token t --frames 45 "
               "--width 320 --height 180 --fps 15 --bitrate-kbps 150 --seed 1\n"
               "  python bsp_source_sim.py --selftest")
    g = p.add_argument_group("servidor e identidade")
    g.add_argument("--token", help="token de pareamento (so o Kt=SHA-256 e guardado; nunca e logado)")
    g.add_argument("--no-auth", action="store_true", help="nao verifica a prova do HELLO (aceita qualquer receptor)")
    g.add_argument("--aead", action="store_true", help="AEAD ligado (padrao; existe por clareza)")
    g.add_argument("--no-aead", action="store_true", help="midia em claro (WELCOME.net.aead=false)")
    g.add_argument("--name", default="Scorpio", help="deviceName e nome do anuncio mDNS (padrao: Scorpio)")
    g.add_argument("--bind", default="0.0.0.0", help="endereco de escuta (padrao: 0.0.0.0)")
    g.add_argument("--port", type=int, default=7070, help="porta TCP de controle (padrao: 7070; 0 = qualquer)")
    g.add_argument("--feedback-port", type=int, default=7071, help="porta UDP de retorno (padrao: 7071)")
    g.add_argument("--latency", type=int, default=40,
                   help="net.latencyMs do WELCOME (padrao: 40, o mesmo do app BDSM; o receptor usa como piso)")
    g.add_argument("--client-id", default="obs-sim-0001", help="clientId usado no HELLO das capturas")
    g.add_argument("--mdns", action="store_true", help="anuncia _bsp._tcp.local por mDNS (melhor esforco)")
    g.add_argument("--ffmpeg", help="caminho do ffmpeg (padrao: PATH, depois %%LOCALAPPDATA%%\\ffmpeg\\bin)")
    g = p.add_argument_group("midia")
    g.add_argument("--width", type=int, default=640, help="largura do video, par (padrao: 640)")
    g.add_argument("--height", type=int, default=360, help="altura do video, par (padrao: 360)")
    g.add_argument("--fps", type=int, default=30, help="quadros por segundo (padrao: 30)")
    g.add_argument("--codec", choices=CODECS, default="h264",
                   help="codec de video: h264 (padrao) ou hevc (libx265; AP/FU da RFC 7798, como o app)")
    g.add_argument("--bitrate-kbps", type=int, default=4000, help="bitrate do video em kbps (padrao: 4000)")
    g.add_argument("--audio-bitrate-kbps", type=int, default=96, help="bitrate do AAC em kbps (padrao: 96)")
    g.add_argument("--keyframe-interval-ms", type=int, default=2000, help="intervalo de IDR (padrao: 2000)")
    g.add_argument("--clip-seconds", type=float, default=4.0, help="duracao do clipe em loop (padrao: 4)")
    g.add_argument("--live", action="store_true", help="envio em tempo real (padrao; existe por clareza)")
    g.add_argument("--realtime-factor", type=float, default=1.0,
                   help="1.0 = tempo real; 2.0 = o dobro da velocidade (padrao: 1.0)")
    g.add_argument("--rtcp-sr", action="store_true", help="tambem envia RTCP SR (PT=200) em claro na midia")
    g.add_argument("--video-ts-offset", type=int, default=0,
                   help="soma ao timestamp RTP de video (ex.: 4294960000 para testar a volta de 32 bits)")
    g.add_argument("--video-seq-start", type=int, default=None, help="seq inicial do video (padrao: aleatorio)")
    g.add_argument("--audio-seq-start", type=int, default=None, help="seq inicial do audio (padrao: aleatorio)")
    g = p.add_argument_group("falhas de rede (para testes)")
    g.add_argument("--loss", type=float, default=0.0, help="perda aleatoria de P%% dos datagramas")
    g.add_argument("--burst-loss", type=int, default=0, help="cada perda derruba N datagramas seguidos")
    g.add_argument("--loss-target", choices=("all", "video"), default="all",
                   help="alvo da perda: todos os datagramas ou so o video (padrao: all)")
    g.add_argument("--reorder", type=float, default=0.0, help="P%% dos pacotes trocados com o seguinte")
    g.add_argument("--jitter", type=float, default=0.0, help="atraso aleatorio de 0..MS por pacote (ordem mantida)")
    g.add_argument("--duplicate", type=float, default=0.0, help="P%% dos pacotes duplicados")
    g.add_argument("--seed", type=int, default=None, help="semente (reproduzivel)")
    g = p.add_argument_group("recuperacao de perda (Fase 2)")
    g.add_argument("--no-nack", action="store_true", help="nao atende NACK (WELCOME.net.nack=false)")
    g.add_argument("--fec", choices=("auto", "on", "off"), default="auto",
                   help="FEC XOR (PT 98): auto = liga/desliga pelo REPORT (padrao); on = sempre; off = nunca")
    g = p.add_argument_group("controle de sessao (teste de START/STOP/FORMAT)")
    g.add_argument("--stop-after", type=float, default=None, help="manda STOP S segundos apos o READY")
    g.add_argument("--start-after", type=float, default=None, help="manda START S segundos apos o STOP")
    g.add_argument("--format-change-after", type=float, default=None,
                   help="manda FORMAT (outra resolucao + novo SPS/PPS + IDR) S segundos apos o READY")
    g.add_argument("--format-change-size", default=None, metavar="WxH",
                   help="resolucao do FORMAT (padrao: 1280x720, ou 640x360 se a atual for >= 1280)")
    g = p.add_argument_group("utilitarios")
    g.add_argument("--selftest", action="store_true", help="roda os vetores NIST/RFC e sai (0 = ok)")
    g.add_argument("--dump-capture", metavar="DIR",
                   help="NAO abre rede: grava NOME.bin/NOME.json deterministicos em DIR (exige --frames e --token)")
    g.add_argument("--capture-name", default="bsp_capture", help="NOME dos arquivos da captura (padrao: bsp_capture)")
    g.add_argument("--frames", type=int, default=None, help="quadros de video da captura")
    g.add_argument("--verify-capture", metavar="BASE",
                   help="confere BASE.bin/BASE.json (decifra, remonta, compara com 'expected') e sai")
    g.add_argument("-v", "--verbose", action="store_true", help="logs detalhados")
    return p


def _validate(args: argparse.Namespace, parser: argparse.ArgumentParser) -> None:
    if args.width < 16 or args.height < 16 or args.width % 2 or args.height % 2:
        parser.error("--width/--height devem ser pares e >= 16")
    if not 1 <= args.fps <= 120:
        parser.error("--fps deve estar entre 1 e 120")
    if args.bitrate_kbps < 50:
        parser.error("--bitrate-kbps deve ser >= 50")
    for n in ("loss", "reorder", "duplicate"):
        if not 0.0 <= getattr(args, n) <= 100.0:
            parser.error("--%s deve estar entre 0 e 100" % n)
    if args.no_aead and args.aead:
        parser.error("--aead e --no-aead sao exclusivos")
    if args.start_after is not None and args.stop_after is None:
        parser.error("--start-after exige --stop-after")
    if args.format_change_size:
        try:
            w, h = (int(x) for x in args.format_change_size.lower().split("x"))
        except ValueError:
            parser.error("--format-change-size deve ser WxH")
        args.format_change_size = (w, h)
    else:
        args.format_change_size = (1280, 720) if args.width < 1280 else (640, 360)
    for v in (args.video_seq_start, args.audio_seq_start):
        if v is not None and not 0 <= v <= 0xFFFF:
            parser.error("seq inicial deve estar em 0..65535")
    if not args.dump_capture and not args.no_auth and not args.token:
        parser.error("informe --token (ou --no-auth)")
    if args.dump_capture and args.codec != "h264":
        parser.error("--dump-capture so gera H.264 (o depacketizador de referencia e de H.264)")


def main(argv: Optional[Sequence[str]] = None) -> int:
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass
    parser = build_parser()
    args = parser.parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(levelname)s %(message)s", datefmt="%H:%M:%S")
    if args.selftest:
        return 0 if run_selftest() else 1
    if args.verify_capture:
        try:
            return 0 if verify_capture(args.verify_capture)["ok"] else 1
        except (OSError, ValueError, KeyError) as e:
            log.error("falha ao ler a captura: %s", e)
            return 2
    _validate(args, parser)
    try:
        if args.dump_capture:
            return dump_capture(args)
        server = SourceServer(args)
        server.start()
    except (RuntimeError, OSError) as e:
        log.error("%s", e)
        return 1
    try:
        while True:
            time.sleep(0.5)
    except KeyboardInterrupt:
        log.info("encerrando...")
    finally:
        server.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
