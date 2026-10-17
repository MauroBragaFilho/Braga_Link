#!/usr/bin/env python3
"""Receptor BSP v2 simulado (teste ponta a ponta da FONTE no celular).

Fala o protocolo da especificacao `.docs/BSP_ESPECIFICACAO.md` do app BDSM (Fase 1):
  descoberta mDNS opcional -> controle TCP (HELLO com prova HMAC do token do Link) -> WELCOME
  -> READY -> midia UDP (H.264 RFC 6184, AAC RFC 3640) com AEAD AES-128-GCM -> retorno
  (REPORT a cada 250 ms; PLI sob pedido) -> BYE.

Escreve o video em Annex-B (`video.h264`) e o audio em ADTS (`audio.aac`), imprime estatisticas
a cada segundo e, se o ffmpeg existir, gera um MP4 de verificacao e roda o ffprobe.

Seguranca: o token do Link vem SOMENTE da variavel de ambiente BSP_TOKEN (nunca de argumento) e
nunca e impresso. Nada de IP completo ou chave em log.

Dependencias: so a biblioteca padrao. O AES-GCM usa o pacote `cryptography` SE estiver instalado;
sem ele use `--no-aead` (o celular so aceita sem criptografia se a opcao "Permitir sem criptografia"
estiver ligada nos detalhes da tela BSP). Nada e instalado por este script.

Exemplos (PowerShell):
    $env:BSP_TOKEN = "<token do pareamento>"
    python bsp_receiver_sim.py --discover --duration 15 --out saida
    python bsp_receiver_sim.py --host 192.168.0.20 --port 7070 --duration 15
    python bsp_receiver_sim.py --host 192.168.0.20 --probe-auth        # sem token: espera ERROR AUTH
"""

import argparse
import base64
import hashlib
import hmac
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import uuid

try:  # opcional: so o AES-GCM depende dele
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
except Exception:  # pragma: no cover - depende do ambiente
    AESGCM = None

PROTOCOL_VERSION = 2
MAX_LINE = 8 * 1024
START_CODE = b"\x00\x00\x00\x01"
DEFAULT_FFMPEG_DIRS = (r"C:\Users\mauri\AppData\Local\ffmpeg\bin",)


def log(msg):
    print(msg, flush=True)


# ---------------------------------------------------------------------------------------
# Criptografia (4.1 e 5.3)
# ---------------------------------------------------------------------------------------
def hkdf_extract(salt, ikm):
    """RFC 5869: PRK = HMAC(salt, IKM); sal vazio vale 32 zeros."""
    return hmac.new(salt or b"\x00" * 32, ikm, hashlib.sha256).digest()


def hkdf_expand(prk, info, length):
    out = b""
    block = b""
    counter = 1
    while len(out) < length:
        block = hmac.new(prk, block + info + bytes([counter]), hashlib.sha256).digest()
        out += block
        counter += 1
    return out[:length]


def hkdf(ikm, salt, info, length):
    return hkdf_expand(hkdf_extract(salt, ikm), info, length)


def link_key(token):
    """Kt = SHA-256(token). O token e o texto de 64 hex que o celular entregou no pareamento."""
    return hashlib.sha256(token.encode("utf-8")).digest()


def hello_proof(kt, nonce_r):
    return hmac.new(kt, nonce_r + b"BSP-HELLO", hashlib.sha256).digest()


def welcome_proof(kt, nonce_r, nonce_s):
    return hmac.new(kt, nonce_r + nonce_s + b"BSP-WELCOME", hashlib.sha256).digest()


def derive_session_keys(kt, nonce_r, nonce_s, session_id):
    """(chave AES-128 de 16 bytes, sal de 4 bytes do nonce GCM). sessionId entra como 4 bytes big-endian."""
    info = b"BSP v2 key" + struct.pack(">I", session_id & 0xFFFFFFFF)
    okm = hkdf(kt, nonce_r + nonce_s, info, 20)
    return okm[:16], okm[16:20]


class SequenceExtender:
    """Estende o seq RTP de 16 bits para um indice crescente (RFC 3711, 3.3.1)."""

    def __init__(self):
        self.highest = None

    def estimate(self, seq):
        if self.highest is None:
            return seq
        base = (self.highest & ~0xFFFF) | seq
        best, best_d = base, abs(base - self.highest)
        for cand in (base - 0x10000, base + 0x10000):
            if cand >= 0 and abs(cand - self.highest) < best_d:
                best, best_d = cand, abs(cand - self.highest)
        return best

    def extend(self, seq):
        idx = self.estimate(seq)
        if self.highest is None or idx > self.highest:
            self.highest = idx
        return idx


class ReplayWindow:
    """Janela anti-repeticao deslizante (1024 pacotes) por SSRC."""

    def __init__(self, size=1024):
        self.size = size
        self.highest = None
        self.seen = set()

    def is_replay(self, index):
        if self.highest is None or index > self.highest:
            return False
        if self.highest - index >= self.size:
            return True
        return index in self.seen

    def mark(self, index):
        if self.highest is None or index > self.highest:
            self.highest = index
        self.seen.add(index)
        floor = self.highest - self.size
        if len(self.seen) > self.size * 2:
            self.seen = {i for i in self.seen if i > floor}


class StreamDecryptor:
    """Decifra os datagramas de UM SSRC (cabecalho RTP = AAD, tag de 16 bytes ao final)."""

    def __init__(self, key, nonce_salt, ssrc):
        if AESGCM is None:
            raise RuntimeError("AES-GCM exige o pacote 'cryptography' (use --no-aead)")
        self.aes = AESGCM(key)
        self.salt = nonce_salt
        self.ssrc = ssrc
        self.ext = SequenceExtender()
        self.window = ReplayWindow()

    def open(self, datagram):
        """Devolve o RTP em claro, ou None (invalido, repetido ou velho)."""
        if len(datagram) < 12 + 16:
            return None
        seq = (datagram[2] << 8) | datagram[3]
        index = self.ext.estimate(seq)
        if self.window.is_replay(index):
            return None
        nonce = self.salt + struct.pack(">II", self.ssrc, index & 0xFFFFFFFF)
        try:
            plain = self.aes.decrypt(nonce, bytes(datagram[12:]), bytes(datagram[:12]))
        except Exception:
            return None
        self.ext.extend(seq)
        self.window.mark(index)
        return bytes(datagram[:12]) + plain


# ---------------------------------------------------------------------------------------
# RTP e depacotadores
# ---------------------------------------------------------------------------------------
def parse_rtp(data):
    """(marker, payload_type, seq, timestamp, ssrc, payload) ou None se nao for RTP v2 valido."""
    if len(data) < 12 or (data[0] >> 6) != 2:
        return None
    cc = data[0] & 0x0F
    header = 12 + 4 * cc
    if data[0] & 0x10:  # extensao de cabecalho
        if len(data) < header + 4:
            return None
        header += 4 + 4 * struct.unpack(">H", data[header + 2:header + 4])[0]
    if len(data) < header:
        return None
    payload = data[header:]
    if data[0] & 0x20 and payload:  # padding
        payload = payload[:-payload[-1]]
    marker = bool(data[1] & 0x80)
    pt = data[1] & 0x7F
    seq, ts, ssrc = struct.unpack(">HII", data[2:12])
    return marker, pt, seq, ts, ssrc, payload


class H264Depacketizer:
    """RFC 6184, modo 1: NAL unico, STAP-A e FU-A -> access units Annex-B."""

    def __init__(self):
        self.nals = []
        self.fu = None
        self.errors = 0

    def reset_frame(self):
        self.nals = []
        self.fu = None

    def push(self, payload, marker):
        """Devolve uma lista com 0 ou 1 access unit completo (bytes Annex-B)."""
        if not payload:
            return []
        t = payload[0] & 0x1F
        if 1 <= t <= 23:
            self.nals.append(bytes(payload))
        elif t == 24:  # STAP-A
            i = 1
            while i + 2 <= len(payload):
                size = (payload[i] << 8) | payload[i + 1]
                nal = payload[i + 2:i + 2 + size]
                if len(nal) != size:
                    self.errors += 1
                    break
                self.nals.append(bytes(nal))
                i += 2 + size
        elif t == 28:  # FU-A
            if len(payload) < 3:
                self.errors += 1
                return []
            indicator, header = payload[0], payload[1]
            if header & 0x80:  # S
                self.fu = bytearray([(indicator & 0xE0) | (header & 0x1F)])
            if self.fu is None:
                self.errors += 1
                return []
            self.fu += payload[2:]
            if header & 0x40:  # E
                self.nals.append(bytes(self.fu))
                self.fu = None
        else:
            self.errors += 1
        if marker:
            au = b"".join(START_CODE + n for n in self.nals)
            self.nals = []
            self.fu = None
            return [au] if au else []
        return []


def nal_types(annexb):
    """Tipos de NAL de um access unit Annex-B."""
    types = []
    i = 0
    while True:
        j = annexb.find(b"\x00\x00\x00\x01", i)
        if j < 0:
            break
        if j + 4 < len(annexb):
            types.append(annexb[j + 4] & 0x1F)
        i = j + 4
    return types


class AacDepacketizer:
    """RFC 3640 AAC-hbr: AU-headers-length(16 bits) + AU-headers (13 bits de tamanho + 3 de indice) + AUs."""

    def __init__(self):
        self.errors = 0

    def push(self, payload):
        if len(payload) < 4:
            self.errors += 1
            return []
        headers_bits = (payload[0] << 8) | payload[1]
        n = headers_bits // 16
        if headers_bits % 16 or n < 1 or len(payload) < 2 + 2 * n:
            self.errors += 1
            return []
        sizes = []
        for k in range(n):
            word = (payload[2 + 2 * k] << 8) | payload[3 + 2 * k]
            sizes.append(word >> 3)
        data = payload[2 + 2 * n:]
        out = []
        pos = 0
        for size in sizes:
            if pos + size > len(data):
                self.errors += 1
                break
            out.append(bytes(data[pos:pos + size]))
            pos += size
        return out


ADTS_FREQ = (96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350)


def parse_audio_specific_config(asc):
    """(objeto, taxa, canais) de um AudioSpecificConfig de 2 bytes, ou None."""
    if len(asc) < 2:
        return None
    bits = (asc[0] << 8) | asc[1]
    obj = bits >> 11
    idx = (bits >> 7) & 0xF
    chan = (bits >> 3) & 0xF
    if idx >= len(ADTS_FREQ):
        return None
    return obj, ADTS_FREQ[idx], chan


def adts_header(aac_len, profile=2, rate=48000, channels=2):
    """Cabecalho ADTS de 7 bytes (sem CRC) para um quadro AAC de [aac_len] bytes."""
    idx = ADTS_FREQ.index(rate)
    frame_len = aac_len + 7
    return bytes([
        0xFF,
        0xF1,
        ((profile - 1) << 6) | (idx << 2) | (channels >> 2),
        ((channels & 3) << 6) | (frame_len >> 11),
        (frame_len >> 3) & 0xFF,
        ((frame_len & 7) << 5) | 0x1F,
        0xFC,
    ])


# ---------------------------------------------------------------------------------------
# Controle TCP
# ---------------------------------------------------------------------------------------
class LineReader:
    """Linhas JSON de ate 8 KiB (um objeto por linha, UTF-8)."""

    def __init__(self, sock):
        self.sock = sock
        self.buf = b""

    def read(self):
        """Proxima linha como objeto JSON; None no fim do stream. Estoura socket.timeout se nada chegar."""
        while True:
            nl = self.buf.find(b"\n")
            if nl >= 0:
                line, self.buf = self.buf[:nl], self.buf[nl + 1:]
                if not line.strip():
                    continue
                return json.loads(line.decode("utf-8"))
            if len(self.buf) > MAX_LINE:
                raise ValueError("linha de controle acima de 8 KiB")
            chunk = self.sock.recv(4096)
            if not chunk:
                return None
            self.buf += chunk


def send_json(sock, obj):
    sock.sendall(json.dumps(obj, separators=(",", ":")).encode("utf-8") + b"\n")


def build_hello(client_id, client_name, nonce_r, proof, udp_port, aead):
    return {
        "type": "HELLO",
        "protocolVersion": PROTOCOL_VERSION,
        "clientId": client_id,
        "clientName": client_name,
        "nonce": base64.b64encode(nonce_r).decode(),
        "caps": {"video": ["h264"], "audio": ["aac"], "nack": False, "fec": False, "aead": bool(aead)},
        "udpPort": udp_port,
        "auth": {"scheme": "link-token", "proof": base64.b64encode(proof).decode()},
    }


# ---------------------------------------------------------------------------------------
# Retorno binario (6.1): 'B','F', versao 2, tipo, len(u16 LE = bytes do corpo)
# ---------------------------------------------------------------------------------------
FB_REPORT, FB_NACK, FB_PLI, FB_SR_ECHO = 1, 2, 3, 4


def _feedback(ftype, body):
    return b"BF" + bytes([2, ftype]) + struct.pack("<H", len(body)) + body


def build_report(ts_ms, highest_seq_v, loss_frac_v, jitter_ms, delay_grad_us, buffer_ms, recv_kbps, loss_frac_a):
    body = struct.pack(
        "<IHBHhHHB",
        ts_ms & 0xFFFFFFFF, highest_seq_v & 0xFFFF, min(255, loss_frac_v), min(0xFFFF, jitter_ms),
        max(-32768, min(32767, delay_grad_us)), min(0xFFFF, buffer_ms), min(0xFFFF, recv_kbps), min(255, loss_frac_a),
    )
    return _feedback(FB_REPORT, body)


def build_pli(ssrc):
    return _feedback(FB_PLI, struct.pack("<I", ssrc & 0xFFFFFFFF))


# ---------------------------------------------------------------------------------------
# Estatisticas
# ---------------------------------------------------------------------------------------
class StreamStats:
    """Perda/duplicata/reordenacao de um SSRC e jitter RFC 3550."""

    def __init__(self, clock_rate):
        self.clock_rate = clock_rate
        self.ext = SequenceExtender()
        self.base = None
        self.max_idx = None
        self.received = 0
        self.dups = 0
        self.reordered = 0
        self.seen = set()
        self.bytes = 0
        self.jitter = 0.0
        self._last_transit = None
        self.expected_prior = 0
        self.received_prior = 0

    def on_packet(self, seq, ts, size, arrival_s):
        idx = self.ext.extend(seq)
        if self.base is None:
            self.base = idx
        if idx in self.seen:
            self.dups += 1
            return
        self.seen.add(idx)
        if len(self.seen) > 4096:
            floor = (self.max_idx or idx) - 2048
            self.seen = {i for i in self.seen if i > floor}
        self.received += 1
        self.bytes += size
        if self.max_idx is not None and idx < self.max_idx:
            self.reordered += 1
        self.max_idx = idx if self.max_idx is None else max(self.max_idx, idx)
        transit = arrival_s * self.clock_rate - ts
        if self._last_transit is not None:
            d = abs(transit - self._last_transit)
            self.jitter += (d - self.jitter) / 16.0
        self._last_transit = transit

    @property
    def expected(self):
        return 0 if self.max_idx is None else self.max_idx - self.base + 1

    @property
    def lost(self):
        return max(0, self.expected - self.received)

    def interval_loss_fraction(self):
        """Fracao 0..255 de perda desde a ultima chamada (como no REPORT)."""
        expected_interval = self.expected - self.expected_prior
        received_interval = self.received - self.received_prior
        self.expected_prior = self.expected
        self.received_prior = self.received
        lost = expected_interval - received_interval
        if expected_interval <= 0 or lost <= 0:
            return 0
        return min(255, (lost << 8) // expected_interval)

    def jitter_ms(self):
        return int(self.jitter * 1000.0 / self.clock_rate)


# ---------------------------------------------------------------------------------------
# Sessao
# ---------------------------------------------------------------------------------------
def find_ffmpeg_tool(name):
    exe = name + (".exe" if os.name == "nt" else "")
    found = shutil.which(name)
    if found:
        return found
    for d in DEFAULT_FFMPEG_DIRS:
        p = os.path.join(d, exe)
        if os.path.exists(p):
            return p
    return None


class Receiver:
    """Uma sessao de recepcao completa contra uma fonte BSP."""

    def __init__(self, host, port, token, out_dir, client_id=None, client_name="Receptor simulado", aead=True,
                 udp_port=0, duration=10.0, pli_at=None, quiet=False):
        self.host, self.port = host, port
        self.token = token
        self.out_dir = out_dir
        self.client_id = client_id or ("sim-" + uuid.uuid4().hex[:12])
        self.client_name = client_name
        self.aead = aead
        self.udp_port = udp_port
        self.duration = duration
        self.pli_at = pli_at
        self.quiet = quiet
        self.stop = threading.Event()
        self.video = StreamStats(90000)
        self.audio = StreamStats(48000)
        self.frames = 0
        self.audio_frames = 0
        self.idr_frames = 0
        self.crypto_failures = 0
        self.last_sr = None
        self.welcome = None
        self.error = None
        self.depay_v = H264Depacketizer()
        self.depay_a = AacDepacketizer()
        self.started_video = False
        self.v_file = None
        self.a_file = None
        self.video_ssrc = None
        self.audio_ssrc = None
        self.udp = None
        self.feedback_addr = None
        self._frame_broken = False
        self._last_v_seq_idx = None
        self.asc = (2, 48000, 2)

    # -- saida ----------------------------------------------------------------------------
    def _say(self, msg):
        if not self.quiet:
            log(msg)

    def connect_and_handshake(self):
        """HELLO -> WELCOME -> abre o UDP -> READY. Devolve (socket TCP, leitor). Em falha fecha tudo."""
        try:
            return self._handshake()
        except BaseException:
            self.close_sockets()
            raise

    def close_sockets(self):
        for s in (getattr(self, "tcp", None), self.udp):
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass
        for f in (self.v_file, self.a_file):
            if f:
                f.close()

    def _handshake(self):
        kt = link_key(self.token)
        nonce_r = os.urandom(16)
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.bind(("0.0.0.0", self.udp_port))
        self.udp_port = self.udp.getsockname()[1]
        sock = socket.create_connection((self.host, self.port), timeout=5)
        self.tcp = sock
        sock.settimeout(5)
        reader = LineReader(sock)
        send_json(sock, build_hello(self.client_id, self.client_name, nonce_r, hello_proof(kt, nonce_r), self.udp_port, self.aead))
        msg = reader.read()
        if msg is None:
            raise ConnectionError("a fonte fechou a conexao sem responder")
        if msg.get("type") == "ERROR":
            self.error = (msg.get("code"), msg.get("message"))
            raise PermissionError("ERROR %s: %s" % self.error)
        if msg.get("type") != "WELCOME":
            raise ValueError("resposta inesperada: %r" % msg.get("type"))
        self.welcome = msg
        nonce_s = base64.b64decode(msg["nonce"])
        session_id = int(msg["sessionId"])
        proof = base64.b64decode((msg.get("auth") or {}).get("proof", ""))
        if proof and not hmac.compare_digest(proof, welcome_proof(kt, nonce_r, nonce_s)):
            raise PermissionError("prova da fonte invalida (WELCOME nao confere com o token)")
        v = msg.get("video") or {}
        a = msg.get("audio")
        self.video_ssrc = int(v["ssrc"]) & 0xFFFFFFFF
        if a:
            self.audio_ssrc = int(a["ssrc"]) & 0xFFFFFFFF
            parsed = parse_audio_specific_config(base64.b64decode(a.get("config", "")))
            if parsed:
                self.asc = parsed
        net = msg.get("net") or {}
        aead_on = bool(net.get("aead"))
        self.decryptors = {}
        if aead_on:
            key, salt = derive_session_keys(kt, nonce_r, nonce_s, session_id)
            for ssrc in filter(None, (self.video_ssrc, self.audio_ssrc)):
                self.decryptors[ssrc] = StreamDecryptor(key, salt, ssrc)
        self.feedback_port = int(net.get("feedbackPort") or 0)
        self.feedback_addr = (self.host, self.feedback_port) if self.feedback_port else None
        os.makedirs(self.out_dir, exist_ok=True)
        self.v_file = open(os.path.join(self.out_dir, "video.h264"), "wb")
        if self.audio_ssrc:
            self.a_file = open(os.path.join(self.out_dir, "audio.aac"), "wb")
        self._say("WELCOME: %sx%s@%s, bitrate %s kbps, audio=%s, aead=%s" % (
            v.get("width"), v.get("height"), v.get("fps"), v.get("bitrateKbps"), bool(a), aead_on))
        send_json(sock, {"type": "READY", "udpPort": self.udp_port})
        return sock, reader

    # -- threads ---------------------------------------------------------------------------
    def control_loop(self, sock, reader):
        sock.settimeout(0.5)
        while not self.stop.is_set():
            try:
                msg = reader.read()
            except socket.timeout:
                continue
            except (OSError, ValueError):
                break
            if msg is None:
                self._say("controle: a fonte encerrou a conexao")
                break
            t = msg.get("type")
            try:
                if t == "HEARTBEAT":
                    send_json(sock, {"type": "HEARTBEAT_ACK", "id": msg.get("id"), "ts": msg.get("ts")})
                elif t == "SR":
                    self.last_sr = msg
                elif t == "ERROR":
                    self.error = (msg.get("code"), msg.get("message"))
                    self._say("controle: ERROR %s" % (self.error,))
                    break
                elif t == "BYE":
                    break
                elif t in ("STOP", "START", "META"):
                    self._say("controle: %s %s" % (t, {k: v for k, v in msg.items() if k != "type"}))
            except OSError:
                break
        self.stop.set()

    def handle_datagram(self, data, arrival_s):
        rtp = parse_rtp(data)
        if rtp is None:
            return
        ssrc = rtp[4]
        dec = self.decryptors.get(ssrc)
        if self.decryptors and dec is None:
            return
        if dec is not None:
            plain = dec.open(data)
            if plain is None:
                self.crypto_failures += 1
                return
            rtp = parse_rtp(plain)
            if rtp is None:
                return
        marker, pt, seq, ts, ssrc, payload = rtp
        if ssrc == self.video_ssrc:
            self.on_video(marker, seq, ts, payload, arrival_s, len(data))
        elif ssrc == self.audio_ssrc:
            self.on_audio(seq, ts, payload, arrival_s, len(data))

    def on_video(self, marker, seq, ts, payload, arrival_s, size):
        before = self.video.max_idx
        self.video.on_packet(seq, ts, size, arrival_s)
        # buraco no meio do quadro: descarta o quadro atual (nao ha NACK nesta fase)
        idx = self.video.ext.estimate(seq) if self.video.max_idx is None else self.video.max_idx
        if before is not None and idx - before > 1:
            self.depay_v.reset_frame()
            self._frame_broken = True
        for au in self.depay_v.push(payload, marker):
            broken, self._frame_broken = self._frame_broken, False
            if broken:
                continue
            types = nal_types(au)
            if not self.started_video:
                if 5 not in types:
                    continue  # espera o primeiro IDR
                self.started_video = True
            self.v_file.write(au)
            self.frames += 1
            if 5 in types:
                self.idr_frames += 1

    def on_audio(self, seq, ts, payload, arrival_s, size):
        self.audio.on_packet(seq, ts, size, arrival_s)
        if self.a_file is None:
            return
        for au in self.depay_a.push(payload):
            self.a_file.write(adts_header(len(au), self.asc[0], self.asc[1], self.asc[2]) + au)
            self.audio_frames += 1

    def udp_loop(self):
        self.udp.settimeout(0.25)
        while not self.stop.is_set():
            try:
                data, _addr = self.udp.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                break
            self.handle_datagram(data, time.monotonic())

    def feedback_loop(self):
        start = time.monotonic()
        pli_sent = False
        last_bytes = 0
        last_t = start
        while not self.stop.wait(0.25):
            now = time.monotonic()
            if self.feedback_addr and self.video_ssrc:
                kbps = int((self.video.bytes - last_bytes) * 8 / max(0.001, now - last_t) / 1000)
                last_bytes, last_t = self.video.bytes, now
                rep = build_report(int(now * 1000), self.video.max_idx or 0, self.video.interval_loss_fraction(),
                                   self.video.jitter_ms(), 0, 0, kbps, self.audio.interval_loss_fraction())
                try:
                    self.udp.sendto(rep, self.feedback_addr)
                    if self.pli_at is not None and not pli_sent and now - start >= self.pli_at:
                        self.udp.sendto(build_pli(self.video_ssrc), self.feedback_addr)
                        pli_sent = True
                        self._say("retorno: PLI enviado")
                except OSError:
                    pass

    def stats_line(self, seconds):
        return ("v: %d quadros (%d IDR) %.2f Mbps perda %.1f%% jitter %d ms dup %d reord %d | a: %d quadros perda %.1f%% | falhas AEAD %d" % (
            self.frames, self.idr_frames, self.video.bytes * 8 / max(0.001, seconds) / 1e6,
            100.0 * self.video.lost / max(1, self.video.expected), self.video.jitter_ms(), self.video.dups,
            self.video.reordered, self.audio_frames, 100.0 * self.audio.lost / max(1, self.audio.expected), self.crypto_failures))

    def run(self):
        sock, reader = self.connect_and_handshake()
        threads = [threading.Thread(target=self.control_loop, args=(sock, reader), daemon=True),
                   threading.Thread(target=self.udp_loop, daemon=True),
                   threading.Thread(target=self.feedback_loop, daemon=True)]
        for t in threads:
            t.start()
        start = time.monotonic()
        try:
            while not self.stop.is_set() and time.monotonic() - start < self.duration:
                self.stop.wait(1.0)
                self._say("[%4.0fs] %s" % (time.monotonic() - start, self.stats_line(time.monotonic() - start)))
        except KeyboardInterrupt:
            pass
        try:
            send_json(sock, {"type": "BYE"})
        except OSError:
            pass
        self.stop.set()
        for t in threads:
            t.join(1.5)
        sock.close()
        self.udp.close()
        for f in (self.v_file, self.a_file):
            if f:
                f.close()
        return self.summary(time.monotonic() - start)

    def summary(self, seconds):
        return {
            "seconds": round(seconds, 1),
            "video_frames": self.frames,
            "idr_frames": self.idr_frames,
            "video_packets": self.video.received,
            "video_lost": self.video.lost,
            "video_dups": self.video.dups,
            "audio_frames": self.audio_frames,
            "audio_packets": self.audio.received,
            "crypto_failures": self.crypto_failures,
            "error": self.error,
            "sr_received": self.last_sr is not None,
        }


# ---------------------------------------------------------------------------------------
# mDNS (opcional) e sonda de autenticacao
# ---------------------------------------------------------------------------------------
def discover_bsp(timeout=3.0):
    """Procura `_bsp._tcp` por mDNS (reusa o parser do pacote bdsm_link, se ao lado). [(ip, porta, nome)]."""
    here = os.path.dirname(os.path.abspath(__file__))
    if here not in sys.path:
        sys.path.insert(0, here)
    try:
        from bdsm_link import mdns
    except Exception:
        log("mDNS indisponivel (pacote bdsm_link nao encontrado); use --host e --port")
        return []
    service = "_bsp._tcp.local"
    found = {}
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    try:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
        sock.bind(("", 0))
        pkt = mdns.build_query(name=service, unicast=True)
        end = time.monotonic() + timeout
        next_send = 0.0
        while time.monotonic() < end:
            now = time.monotonic()
            if now >= next_send:
                for ip in (mdns._local_ipv4s() or [None]):
                    try:
                        if ip:
                            sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(ip))
                        sock.sendto(pkt, (mdns.MDNS_GROUP, mdns.MDNS_PORT))
                    except OSError:
                        continue
                next_send = now + timeout / 3
            sock.settimeout(0.3)
            try:
                data, addr = sock.recvfrom(9000)
            except socket.timeout:
                continue
            except OSError:
                break
            for si in mdns.parse_response(data, sender=addr[0], service=service):
                if si.port and si.addresses:
                    found[si.name] = (si.addresses[0], si.port, si.label, dict(si.txt))
    finally:
        sock.close()
    return list(found.values())


def probe_auth(host, port, send_proof=False):
    """Conecta SEM prova valida; a fonte deve responder ERROR AUTH e fechar em ate ~4 s.
    Devolve (ok, descricao). Nao precisa de token."""
    start = time.monotonic()
    sock = socket.create_connection((host, port), timeout=5)
    sock.settimeout(6)
    reader = LineReader(sock)
    try:
        nonce = os.urandom(16)
        send_json(sock, build_hello("sonda-" + uuid.uuid4().hex[:8], "Sonda", nonce, os.urandom(32), 50000, True))
        msg = reader.read()
        elapsed = time.monotonic() - start
        if msg is None or msg.get("type") != "ERROR" or msg.get("code") != "AUTH":
            return False, "esperava ERROR AUTH, veio %r" % (msg,)
        closed = False
        try:
            sock.settimeout(4.5)
            closed = sock.recv(1) == b""
        except socket.timeout:
            closed = False
        except OSError:
            closed = True
        total = time.monotonic() - start
        ok = closed and total <= 4.5
        return ok, "ERROR AUTH em %.2f s, conexao %s em %.2f s" % (elapsed, "fechada" if closed else "ABERTA", total)
    finally:
        sock.close()


def make_mp4(out_dir, fps=30):
    """Se houver ffmpeg, une video.h264 + audio.aac em bsp_check.mp4 e roda o ffprobe. Devolve o texto do ffprobe ou None."""
    ffmpeg = find_ffmpeg_tool("ffmpeg")
    ffprobe = find_ffmpeg_tool("ffprobe")
    video = os.path.join(out_dir, "video.h264")
    audio = os.path.join(out_dir, "audio.aac")
    if not ffmpeg or not os.path.exists(video) or os.path.getsize(video) == 0:
        return None
    out = os.path.join(out_dir, "bsp_check.mp4")
    # genpts: o H.264 cru nao tem timestamps; sem isso o mux descarta o audio
    cmd = [ffmpeg, "-y", "-v", "error", "-fflags", "+genpts", "-r", str(fps), "-f", "h264", "-i", video]
    if os.path.exists(audio) and os.path.getsize(audio) > 0:
        cmd += ["-f", "aac", "-i", audio, "-c", "copy"]
    else:
        cmd += ["-c", "copy"]
    cmd.append(out)
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        return "ffmpeg falhou: " + r.stderr.strip()[:300]
    if not ffprobe:
        return "mp4 gerado: " + out
    p = subprocess.run([ffprobe, "-v", "error", "-show_entries", "stream=codec_name,codec_type,width,height,r_frame_rate,duration",
                        "-of", "default=nw=1", out], capture_output=True, text=True)
    return p.stdout.strip() or p.stderr.strip()


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description="Receptor BSP v2 simulado (a chave vem de BSP_TOKEN)")
    ap.add_argument("--host", help="IP ou nome do celular (ou use --discover)")
    ap.add_argument("--port", type=int, default=7070, help="porta de controle (padrao 7070)")
    ap.add_argument("--discover", action="store_true", help="procurar `_bsp._tcp` por mDNS")
    ap.add_argument("--out", default="bsp_out", help="pasta de saida (video.h264, audio.aac, bsp_check.mp4)")
    ap.add_argument("--duration", type=float, default=10.0, help="segundos de recepcao")
    ap.add_argument("--no-aead", action="store_true", help="pedir midia sem criptografia (o celular precisa permitir)")
    ap.add_argument("--udp-port", type=int, default=0, help="porta UDP local (0 = livre)")
    ap.add_argument("--client-id", help="clientId do pareamento (padrao: aleatorio; precisa ser o do token)")
    ap.add_argument("--pli-at", type=float, help="enviar um PLI apos N segundos (testa o pedido de IDR)")
    ap.add_argument("--probe-auth", action="store_true", help="sem token: espera ERROR AUTH e fechamento em ate 4 s")
    ap.add_argument("--no-mp4", action="store_true", help="nao gerar o mp4 de verificacao")
    return ap.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    host, port = args.host, args.port
    if args.discover:
        found = discover_bsp()
        if not found:
            log("nenhuma fonte BSP encontrada por mDNS")
            return 2
        for ip, p, name, txt in found:
            log("fonte: %s (porta %d) txt=%s" % (name, p, txt))
        host, port = found[0][0], found[0][1]
    if not host:
        log("informe --host (ou --discover)")
        return 2
    if args.probe_auth:
        ok, text = probe_auth(host, port)
        log(("OK: " if ok else "FALHOU: ") + text)
        return 0 if ok else 1
    token = os.environ.get("BSP_TOKEN", "").strip()
    if not token:
        log("defina a variavel de ambiente BSP_TOKEN com o token do pareamento (nunca por argumento)")
        return 2
    if not args.no_aead and AESGCM is None:
        log("o pacote 'cryptography' nao esta instalado: use --no-aead (e ligue 'Permitir sem criptografia' no app)")
        return 2
    rx = Receiver(host, port, token, args.out, client_id=args.client_id, aead=not args.no_aead,
                  udp_port=args.udp_port, duration=args.duration, pli_at=args.pli_at)
    try:
        summary = rx.run()
    except PermissionError as e:
        log("recusado: %s" % e)
        return 1
    except (OSError, ValueError) as e:
        log("falha: %s" % e)
        return 1
    log("RESUMO: " + json.dumps(summary, ensure_ascii=False))
    if not args.no_mp4:
        info = make_mp4(args.out)
        if info:
            log("ffprobe:\n" + info)
        else:
            log("ffmpeg nao encontrado (ou sem video): mp4 nao gerado; os arquivos .h264/.aac ficaram em " + args.out)
    ok = summary["video_frames"] > 0 and summary["crypto_failures"] == 0
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
