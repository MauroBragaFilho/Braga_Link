"""Testes do simulador da fonte BSP v2 (bsp_source_sim.py): criptografia, empacotador,
derivacao de chave/nonce, retorno UDP, mDNS, injecao de falhas e uma sessao TCP/UDP
real em loopback. Os testes de sessao precisam do ffmpeg (sao pulados sem ele).

Rodar (cwd = scripts-python):  python -m unittest tests.test_bsp_source_sim -v
"""
import base64
import hashlib
import hmac
import json
import os
import random
import socket
import struct
import sys
import tempfile
import time
import unittest

import _setup  # noqa: F401

import bsp_source_sim as bsp
from bdsm_link import mdns as bdsm_mdns

TOKEN = "test-token-0123456789abcdef"
KT = hashlib.sha256(TOKEN.encode()).digest()


def _ffmpeg_ok() -> bool:
    try:
        bsp.find_ffmpeg(None)
        return True
    except RuntimeError:
        return False


# ------------------------------------------------------------------ criptografia
class TestCrypto(unittest.TestCase):
    def test_selftest_vetores(self):
        self.assertTrue(bsp.run_selftest(verbose=False))

    def test_hkdf_derivacao_manual(self):
        """K e salt32 batem com uma derivacao HKDF escrita na mao (RFC 5869) com hmac."""
        nr, ns, sid = bytes(range(16)), bytes(range(100, 116)), 0xDEADBEEF
        key, salt32 = bsp.derive_session_keys(KT, nr, ns, sid)
        prk = hmac.new(nr + ns, KT, hashlib.sha256).digest()
        info = b"BSP v2 key" + struct.pack(">I", sid)
        t1 = hmac.new(prk, info + b"\x01", hashlib.sha256).digest()
        self.assertEqual(key, t1[:16])
        self.assertEqual(salt32, t1[16:20])
        self.assertEqual(len(key), 16)
        self.assertEqual(len(salt32), 4)
        # outro sessionId muda a chave
        self.assertNotEqual(key, bsp.derive_session_keys(KT, nr, ns, sid + 1)[0])

    def test_prova_hello(self):
        nr = bytes(range(16))
        p = bsp.hello_proof(KT, nr)
        self.assertEqual(p, hmac.new(KT, nr + b"BSP-HELLO", hashlib.sha256).digest())
        self.assertNotEqual(p, bsp.hello_proof(KT, nr, b"HELLO"))

    def test_nonce_gcm_e_rollover(self):
        salt32 = b"\x01\x02\x03\x04"
        self.assertEqual(bsp.gcm_nonce(salt32, 0x11223344, 0x00010005),
                         b"\x01\x02\x03\x04" + b"\x11\x22\x33\x44" + b"\x00\x01\x00\x05")
        st = bsp.RtpStream(ssrc=7, pt=96, seq0=65534)
        got = [st.take() for _ in range(4)]
        self.assertEqual(got, [(65534, 65534), (65535, 65535), (0, 65536), (1, 65537)])

    def test_gcm_cifra_e_decifra_tamanhos_variados(self):
        g = bsp.AesGcm(bytes(range(16)))
        for n in (0, 1, 15, 16, 17, 31, 32, 33, 1199, 1200):
            pt = bytes((i * 31 + n) & 255 for i in range(n))
            iv = bytes([n & 255] * 12)
            sealed = g.seal(iv, b"aad-12-bytes", pt)
            self.assertEqual(len(sealed), n + 16)
            self.assertEqual(g.open(iv, b"aad-12-bytes", sealed), pt)


# ------------------------------------------------------------------ empacotador
def _fake_nal(header: int, size: int, fill: int = 0x55, first_mb: bool = True) -> bytes:
    body = bytearray([fill] * (size - 1))
    if body:
        body[0] = 0x80 | (body[0] & 0x7F) if first_mb else body[0] & 0x7F
    return bytes([header]) + bytes(body)


def _annexb(nals):
    return b"".join(b"\x00\x00\x00\x01" + n for n in nals)


def _make_adts(payload: bytes) -> bytes:
    flen = 7 + len(payload)
    hdr = bytes([0xFF, 0xF1, (1 << 6) | (3 << 2), ((2 & 3) << 6) | ((flen >> 11) & 3),
                 (flen >> 3) & 255, ((flen & 7) << 5) | 0x1F, 0xFC])
    return hdr + payload


class TestPacketizer(unittest.TestCase):
    SPS = bytes([0x67, 0x42, 0xC0, 0x0C, 0xDA, 0x05, 0x06, 0x7E])
    PPS = bytes([0x68, 0xCE, 0x3C, 0x80])

    def _clip(self, idr_size=3000, p_size=300):
        self.idr = _fake_nal(0x65, idr_size)
        self.sei = bytes([0x06, 0x05, 0x02, 0xAA, 0xBB, 0x80])
        self.p = _fake_nal(0x41, p_size)
        data = _annexb([self.SPS, self.PPS, self.sei, self.idr, self.p, self.p])
        return bsp.VideoClip(320, 180, 15, 150, data)

    def _engine(self, clip, gcm=None, salt=b""):
        aclip = bsp.AudioClip(_make_adts(b"\x11" * 200) * 3)
        return bsp.Engine(clip, aclip, bsp.RtpStream(1111, 96, 100), bsp.RtpStream(2222, 97, 7),
                          voff=1000, abase=5000, gcm=gcm, salt32=salt)

    def test_agrupamento_em_access_units(self):
        clip = self._clip()
        self.assertEqual(len(clip.aus), 3)
        self.assertTrue(clip.aus[0].key)
        self.assertFalse(clip.aus[1].key)
        self.assertEqual([n[0] & 0x1F for n in clip.aus[0].nals], [7, 8, 6, 5])   # SPS PPS SEI IDR
        self.assertEqual(clip.sps, self.SPS)
        self.assertEqual(clip.pps, self.PPS)

    def test_au_com_varias_fatias(self):
        s1, s2 = _fake_nal(0x41, 50, first_mb=True), _fake_nal(0x41, 50, first_mb=False)
        nals = bsp.split_annexb(_annexb([self.SPS, self.PPS, _fake_nal(0x65, 60), s1, s2]))
        grupos = bsp.group_access_units(nals)
        self.assertEqual([len(g) for g in grupos], [3, 2])      # (SPS PPS IDR) e (fatia fatia)

    def test_idr_stap_a_fu_a_marker(self):
        clip = self._clip(idr_size=3000)
        eng = self._engine(clip)
        pkts = eng.video_frame(0)
        parsed = [bsp.parse_rtp(p.data) for p in pkts]
        payloads = [x[6] for x in parsed]
        # 1) STAP-A com SPS+PPS, marker 0, mesmo timestamp do IDR
        self.assertEqual(payloads[0][0] & 0x1F, 24)
        self.assertEqual(payloads[0][0] & 0x60, self.SPS[0] & 0x60)
        sizes = struct.unpack(">H", payloads[0][1:3])[0]
        self.assertEqual(payloads[0][3:3 + sizes], self.SPS)
        self.assertEqual({x[3] for x in parsed}, {1000})
        # 2) SEI em NAL unica, IDR em FU-A (S no primeiro, E no ultimo)
        self.assertEqual(payloads[1][0] & 0x1F, 6)
        fu = [pl for pl in payloads if pl[0] & 0x1F == 28]
        self.assertGreaterEqual(len(fu), 3)
        self.assertTrue(fu[0][1] & 0x80 and not fu[0][1] & 0x40)
        self.assertTrue(fu[-1][1] & 0x40 and not fu[-1][1] & 0x80)
        self.assertTrue(all(pl[1] & 0x1F == 5 for pl in fu))
        self.assertTrue(all((pl[0] & 0x1F) == 28 and (pl[0] & 0x60) == (0x65 & 0x60) for pl in fu))
        # 3) marker so no ultimo; tamanhos; seq consecutivo; V=2
        self.assertEqual([x[0] for x in parsed], [0] * (len(parsed) - 1) + [1])
        self.assertTrue(all(len(p.data) <= 12 + bsp.MAX_PAYLOAD for p in pkts))
        self.assertEqual([x[2] for x in parsed], [(100 + i) & 0xFFFF for i in range(len(parsed))])
        self.assertTrue(all(p.data[0] == 0x80 and (p.data[1] & 0x7F) == 96 for p in pkts))
        # 4) remontagem (depacketizador de teste) reproduz o AU exato
        aus = bsp.depacketize_video([(x[2], x[3], x[0], x[6]) for x in parsed])
        self.assertEqual(len(aus), 1)
        ts, nals, ok = aus[0]
        self.assertTrue(ok)
        self.assertEqual(nals, [self.SPS, self.PPS, self.sei, self.idr])
        self.assertEqual(hashlib.sha256(_annexb(nals)).hexdigest(), clip.aus[0].sha256)

    def test_limites_nal_unica_e_fu_a(self):
        for size, esperado in ((1200, 1), (1201, 2), (2397, 2), (2398, 3)):
            nal = _fake_nal(0x41, size)
            pls = bsp.packetize_h264_unit(("nal", nal))
            self.assertEqual(len(pls), esperado, size)
            self.assertTrue(all(len(p) <= 1200 for p in pls))
            if esperado == 1:
                self.assertEqual(pls[0], nal)
            else:
                aus = bsp.depacketize_video([(i, 5, 1 if i == len(pls) - 1 else 0, p) for i, p in enumerate(pls)])
                self.assertEqual(aus[0][1], [nal])

    def test_quadro_p_e_loop_do_gop(self):
        clip = self._clip()
        eng = self._engine(clip)
        eng.video_frame(0)
        p1 = eng.video_frame(1)
        self.assertEqual(len(p1), 1)
        self.assertEqual(bsp.parse_rtp(p1[0].data)[0], 1)              # marker no unico pacote
        eng.video_frame(2)
        again = eng.video_frame(3)                                    # volta ao IDR do inicio do clipe
        self.assertEqual(bsp.parse_rtp(again[0].data)[6][0] & 0x1F, 24)

    def test_pli_forca_idr(self):
        eng = self._engine(self._clip())
        eng.video_frame(0)
        eng.video_frame(1)
        eng.force_idr = True
        pk = eng.video_frame(2)
        self.assertEqual(bsp.parse_rtp(pk[0].data)[6][0] & 0x1F, 24)
        self.assertEqual(bsp.parse_rtp(pk[0].data)[3], eng.video_ts(2 / 15.0))     # ts atual, nao o do clipe
        self.assertEqual(eng.idr_forced, 1)

    def test_pausa_nao_gera_pacotes(self):
        eng = self._engine(self._clip())
        eng.paused = True
        self.assertEqual(eng.video_frame(0), [])
        self.assertEqual(eng.audio_frame(0), [])

    def test_aac_hbr(self):
        frame = bytes(range(200))
        pl = bsp.packetize_aac(frame)
        self.assertEqual(pl[:2], b"\x00\x10")                               # AU-headers-length = 16 bits
        self.assertEqual(struct.unpack(">H", pl[2:4])[0], 200 << 3)        # 13 bits tamanho + indice 0
        self.assertEqual(bsp.depacketize_aac(pl), [frame])
        with self.assertRaises(ValueError):
            bsp.packetize_aac(bytes(1200))

    def test_audio_rtp_timestamp_e_asc(self):
        clip = self._clip()
        eng = self._engine(clip)
        a0, a1 = eng.audio_frame(0)[0], eng.audio_frame(1)[0]
        p0, p1 = bsp.parse_rtp(a0.data), bsp.parse_rtp(a1.data)
        self.assertEqual((p0[3], p1[3]), (5000, 5000 + 1024))
        self.assertEqual(p0[1], 97)
        self.assertEqual(p0[0], 1)
        self.assertEqual(eng.aclip.asc, bytes([0x11, 0x90]))                # AAC-LC, 48 kHz, estereo
        self.assertEqual((eng.aclip.rate, eng.aclip.channels), (48000, 2))

    def test_aead_roundtrip_com_derivacao_independente(self):
        clip = self._clip(idr_size=2500)
        nr, ns, sid = bytes(range(16)), bytes(range(50, 66)), 305419896
        key, salt = bsp.derive_session_keys(KT, nr, ns, sid)
        eng = self._engine(clip, bsp.AesGcm(key), salt)
        pkts = eng.video_frame(0) + eng.audio_frame(0)
        # decifra com uma instancia nova e o nonce montado na mao
        g2 = bsp.AesGcm(key)
        for i, p in enumerate(pkts):
            hdr, body = p.data[:12], p.data[12:]
            seq = struct.unpack(">H", hdr[2:4])[0]
            ssrc = struct.unpack(">I", hdr[8:12])[0]
            nonce = salt + struct.pack(">II", ssrc, seq)             # rollover 0
            pt = g2.open(nonce, hdr, body)
            self.assertLessEqual(len(pt), 1200)
            self.assertLessEqual(len(p.data), 12 + 1200 + 16)
        # a tag falha se o cabecalho (AAD) mudar
        p = pkts[0]
        hdr = bytearray(p.data[:12])
        hdr[1] ^= 0x80
        nonce = salt + struct.pack(">II", 1111, struct.unpack(">H", p.data[2:4])[0])
        with self.assertRaises(ValueError):
            g2.open(nonce, bytes(hdr), p.data[12:])

    def test_rollover_no_nonce_do_engine(self):
        key, salt = bsp.derive_session_keys(KT, bytes(16), bytes(16), 1)
        clip = self._clip()
        eng = bsp.Engine(clip, bsp.AudioClip(_make_adts(b"\x11" * 100)), bsp.RtpStream(1, 96, 65535),
                         bsp.RtpStream(2, 97, 0), 0, 0, bsp.AesGcm(key), salt)
        eng.video_frame(0)
        eng.video_frame(1)                  # seq 65535, 0 (rollover), ...
        g = bsp.AesGcm(key)
        pk = eng.video_frame(2)[0]          # seq ja apos a volta: extseq = 65536 + seq
        seq = struct.unpack(">H", pk.data[2:4])[0]
        self.assertLess(seq, 100)
        pt = g.open(bsp.gcm_nonce(salt, 1, 65536 + seq), pk.data[:12], pk.data[12:])
        self.assertTrue(pt)

    def test_rtcp_sr(self):
        eng = self._engine(self._clip())
        sr_v, sr_a = eng.rtcp_sr(1700000000.5, 2.0)
        self.assertEqual(len(sr_v), 28)
        v, pt, ln, ssrc, secs, frac, rts, pc, oc = struct.unpack("!BBHIIIIII", sr_v)
        self.assertEqual((v, pt, ln, ssrc), (0x80, 200, 6, 1111))
        self.assertEqual(secs, 1700000000 + bsp.NTP_UNIX_OFFSET)
        self.assertEqual(frac, 2 ** 31)
        self.assertEqual(rts, 1000 + 2 * 90000)
        self.assertEqual(struct.unpack("!BBHIIIIII", sr_a)[3], 2222)

    def test_adts_parser(self):
        a = bsp.AudioClip(_make_adts(b"\x01\x02\x03") + _make_adts(b"\x04" * 10))
        self.assertEqual(a.frames, [b"\x01\x02\x03", b"\x04" * 10])
        self.assertEqual(a.asc, bytes([0x11, 0x90]))


# ------------------------------------------------------------------ retorno, mDNS, falhas
class TestFeedback(unittest.TestCase):
    def test_report(self):
        body = struct.pack("<IHBHhHHB", 123456, 777, 12, 9, -50, 80, 4000, 3)
        pkt = b"BF" + bytes([2, 1]) + struct.pack("<H", 16) + body
        t, f = bsp.parse_feedback(pkt)
        self.assertEqual(t, "REPORT")
        self.assertEqual((f["highestSeqV"], f["lossFracV"], f["delayGradUs"], f["recvKbps"], f["lossFracA"]),
                         (777, 12, -50, 4000, 3))

    def test_nack_e_pli(self):
        t, f = bsp.parse_feedback(b"BF\x02\x02" + struct.pack("<HIHH", 8, 5, 100, 0x8001))
        self.assertEqual((t, f["ssrc"], f["baseSeq"], f["bitmask"]), ("NACK", 5, 100, 0x8001))
        t, f = bsp.parse_feedback(b"BF\x02\x03" + struct.pack("<HI", 4, 99))
        self.assertEqual((t, f["ssrc"]), ("PLI", 99))
        self.assertEqual(bsp.parse_feedback(b"BF\x02\x04\x00\x00")[0], "SR_ECHO")

    def test_malformados_sao_ignorados(self):
        pli = b"BF\x02\x03" + struct.pack("<HI", 4, 99)
        for bad in (b"", b"BF", pli[:-1], pli + b"x", b"XF" + pli[2:], b"BF\x01" + pli[3:],
                    b"BF\x02\x03" + struct.pack("<HI", 5, 99), b"BF\x02\x09\x00\x00",
                    b"BF\x02\x01" + struct.pack("<H", 4) + bytes(4)):
            self.assertIsNone(bsp.parse_feedback(bad), bad)


class TestMdns(unittest.TestCase):
    def test_resposta_interpretada_pelo_receptor_existente(self):
        txt = ["v=2", "id=abc", "name=Scorpio", "vc=h264", "ac=aac", "res=640x360@30", "auth=link",
               "link=8080", "st=idle"]
        pkt = bsp.build_mdns_response("BDSM (Scorpio)", "bsp-scorpio.local", 7070, txt, ["192.168.1.20"])
        inst = bdsm_mdns.parse_response(pkt, sender="192.168.1.20", service="_bsp._tcp.local")
        self.assertEqual(len(inst), 1)
        si = inst[0]
        self.assertEqual(si.name, "BDSM (Scorpio)._bsp._tcp.local")
        self.assertEqual(si.label, "BDSM (Scorpio)")
        self.assertEqual((si.host, si.port), ("bsp-scorpio.local", 7070))
        self.assertEqual(si.addresses, ["192.168.1.20"])
        self.assertEqual(si.txt["v"], "2")
        self.assertEqual(si.txt["res"], "640x360@30")
        self.assertEqual(si.txt["st"], "idle")

    def test_consulta_ptr_do_receptor(self):
        q = bdsm_mdns.build_query("_bsp._tcp.local", bdsm_mdns.T_PTR, unicast=True)
        self.assertEqual(bsp.parse_mdns_query(q), [("_bsp._tcp.local", 12, True)])
        resp = bsp.build_mdns_response("X", "h.local", 1, [], ["10.0.0.1"])
        self.assertEqual(bsp.parse_mdns_query(resp), [])               # resposta nao e consulta
        self.assertEqual(bsp.parse_mdns_query(b"\x00\x01"), [])


class TestImpairer(unittest.TestCase):
    def _pkts(self, n):
        return [bsp.Pkt("v" if i % 3 else "a", i, 0, 0, i, bytes([i & 255])) for i in range(n)]

    def _run(self, imp, n=2000):
        out = []
        for i, p in enumerate(self._pkts(n)):
            out.extend(imp.process(p, i * 0.001))
        out.extend(imp.flush())
        return out

    def test_sem_falhas_nao_altera(self):
        out = self._run(bsp.Impairer(random.Random(1)))
        self.assertEqual([p.seq for _, p in out], list(range(2000)))

    def test_perda_reproduzivel_e_proporcional(self):
        a = self._run(bsp.Impairer(random.Random(5), loss=10))
        b = self._run(bsp.Impairer(random.Random(5), loss=10))
        self.assertEqual([p.seq for _, p in a], [p.seq for _, p in b])
        self.assertTrue(150 < 2000 - len(a) < 260)

    def test_perda_so_video_e_rajada(self):
        imp = bsp.Impairer(random.Random(2), loss=5, burst=4, loss_target="video")
        out = self._run(imp)
        self.assertTrue(all(p.kind == "v" for p in imp.dropped))
        self.assertEqual(len([p for _, p in out if p.kind == "a"]), len([p for p in self._pkts(2000) if p.kind == "a"]))
        seqs = [p.seq for p in imp.dropped]
        self.assertTrue(any(b - a < 4 for a, b in zip(seqs, seqs[1:])))         # rajadas de pacotes proximos

    def test_reordenacao_troca_com_o_seguinte_sem_perder(self):
        out = self._run(bsp.Impairer(random.Random(3), reorder=20), 500)
        seqs = [p.seq for _, p in out]
        self.assertEqual(sorted(seqs), list(range(500)))
        self.assertNotEqual(seqs, sorted(seqs))
        self.assertTrue(all(abs(s - i) <= 1 for i, s in enumerate(seqs)))

    def test_jitter_mantem_ordem_e_duplicacao(self):
        out = self._run(bsp.Impairer(random.Random(4), jitter_ms=20), 500)
        self.assertEqual([p.seq for _, p in out], list(range(500)))
        times = [t for t, _ in out]
        self.assertEqual(times, sorted(times))
        self.assertTrue(max(t - i * 0.001 for i, (t, _) in enumerate(out)) <= 0.5)
        dup = self._run(bsp.Impairer(random.Random(4), duplicate=10), 500)
        self.assertTrue(len(dup) > 500)


# ------------------------------------------------------------------ capturas gravadas
class TestCapturasGravadas(unittest.TestCase):
    DATA = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "tests", "data"))

    def test_capturas_conferem(self):
        for nome in ("bsp_capture_plain", "bsp_capture_aead", "bsp_capture_loss"):
            base = os.path.join(self.DATA, nome)
            if not os.path.exists(base + ".bin"):
                self.skipTest("capturas ausentes")
            st = bsp.verify_capture(base, verbose=False)
            self.assertTrue(st["ok"], (nome, st["errors"]))

    def test_captura_com_perda_tem_os_campos(self):
        base = os.path.join(self.DATA, "bsp_capture_loss")
        if not os.path.exists(base + ".bin"):
            self.skipTest("capturas ausentes")
        _, meta = bsp.read_capture(base)
        e = meta["expected"]
        self.assertGreaterEqual(len(e["hitVideoAUs"]), 2)
        self.assertEqual(e["framesCompleteWithoutLoss"], len(e["videoAUs"]) - len(e["hitVideoAUs"]))
        self.assertTrue(e["droppedSeqVideo"])
        intactos = [a for a in e["videoAUs"] if a["key"] and not a.get("hit")]
        self.assertGreaterEqual(len(intactos), 1)


# ------------------------------------------------------------------ sessao real (loopback)
class _Client:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""
        self.nonce_r = os.urandom(16)

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def send(self, obj):
        self.sock.sendall(bsp.json_line(obj))

    def send_raw(self, data):
        self.sock.sendall(data)

    def read(self, timeout=5.0):
        end = time.monotonic() + timeout
        while b"\n" not in self.buf:
            left = end - time.monotonic()
            if left <= 0:
                return None
            self.sock.settimeout(left)
            try:
                chunk = self.sock.recv(65536)
            except (socket.timeout, ConnectionError):
                return None
            if not chunk:
                return {"type": "<EOF>"}
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line)

    def expect(self, typ, timeout=5.0):
        end = time.monotonic() + timeout
        while True:
            m = self.read(max(0.01, end - time.monotonic()))
            if m is None:
                raise AssertionError("timeout esperando %s" % typ)
            if m["type"] == typ:
                return m
            if m["type"] in ("ERROR", "<EOF>") and typ not in ("ERROR", "<EOF>"):
                raise AssertionError("recebido %r esperando %s" % (m, typ))

    def hello(self, aead=True, version=2, label=b"BSP-HELLO", proof=None, token_kt=KT, extra=None):
        if proof is None:
            proof = base64.b64encode(hmac.new(token_kt, self.nonce_r + label, hashlib.sha256).digest()).decode()
        msg = {"type": "HELLO", "protocolVersion": version, "clientId": "obs-test", "clientName": "OBS (teste)",
               "nonce": base64.b64encode(self.nonce_r).decode(),
               "caps": {"video": ["h264"], "audio": ["aac"], "nack": True, "fec": True, "aead": aead},
               "udpPort": 50123, "auth": {"scheme": "link-token", "proof": proof}, "campoDesconhecido": [1, 2]}
        msg.update(extra or {})
        self.send(msg)


def _args(extra=()):
    parser = bsp.build_parser()
    args = parser.parse_args(["--token", TOKEN, "--bind", "127.0.0.1", "--port", "0", "--feedback-port", "0",
                              "--width", "160", "--height", "96", "--fps", "15", "--bitrate-kbps", "100",
                              "--audio-bitrate-kbps", "32", "--clip-seconds", "3",
                              "--keyframe-interval-ms", "60000", "--seed", "42"] + list(extra))
    bsp._validate(args, parser)
    return args


@unittest.skipUnless(_ffmpeg_ok(), "ffmpeg nao encontrado")
class TestSessaoReal(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = bsp.SourceServer(_args())
        cls.server.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.stop()

    def setUp(self):
        self.clients = []
        self.udps = []

    def tearDown(self):
        for c in self.clients:
            c.close()
        for u in self.udps:
            u.close()
        end = time.monotonic() + 3
        while self.server.sessions and time.monotonic() < end:
            time.sleep(0.02)

    def client(self):
        c = _Client(self.server.tcp_port)
        self.clients.append(c)
        return c

    def udp(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", 0))
        s.settimeout(2.0)
        self.udps.append(s)
        return s

    def start_stream(self, aead=True):
        c = self.client()
        c.hello(aead=aead)
        w = c.expect("WELCOME")
        u = self.udp()
        c.send({"type": "READY", "udpPort": u.getsockname()[1]})
        return c, u, w

    def decrypt_fn(self, c, w):
        key, salt = bsp.derive_session_keys(KT, c.nonce_r, base64.b64decode(w["nonce"]), w["sessionId"])
        gcm = bsp.AesGcm(key)
        roc = {}

        def dec(datagram):
            marker, pt, seq, ts, ssrc, hdr, rest = bsp.parse_rtp(datagram)
            ext = roc.setdefault(ssrc, bsp._RocEstimator()).extseq(seq)
            return (marker, pt, seq, ts, ssrc), gcm.open(bsp.gcm_nonce(salt, ssrc, ext), hdr, rest)
        return dec

    # ---- autenticacao e erros
    def test_welcome_conforme_a_spec(self):
        c = self.client()
        c.hello()
        w = c.expect("WELCOME")
        self.assertEqual(w["protocolVersion"], 2)
        self.assertEqual(w["deviceName"], "Scorpio")
        self.assertEqual(len(base64.b64decode(w["nonce"])), 16)
        v, a, n = w["video"], w["audio"], w["net"]
        self.assertEqual((v["codec"], v["width"], v["height"], v["fps"], v["pt"], v["orientation"]),
                         ("h264", 160, 96, 15, 96, 0))
        self.assertEqual(base64.b64decode(v["sps"])[0] & 0x1F, 7)
        self.assertEqual(base64.b64decode(v["pps"])[0] & 0x1F, 8)
        self.assertNotEqual(v["ssrc"], a["ssrc"])
        self.assertEqual((a["codec"], a["rate"], a["channels"], a["pt"]), ("aac", 48000, 2, 97))
        self.assertEqual(base64.b64decode(a["config"]), bytes([0x11, 0x90]))
        # Fase 2: o HELLO do teste declara caps.nack/fec, entao a fonte negocia NACK e FEC (K=10, PT 98)
        self.assertEqual((n["mtu"], n["latencyMs"], n["fecK"], n["nack"], n["aead"]), (1200, 40, 10, True, True))
        self.assertEqual(n["fecPt"], 98)
        self.assertNotIn(n["fecSsrc"], (v["ssrc"], a["ssrc"]))
        self.assertEqual(n["feedbackPort"], self.server.feedback_port)
        self.assertEqual(w["keyframeIntervalMs"], 60000)

    def test_sem_caps_de_recuperacao_nao_negocia_nack_nem_fec(self):
        c = self.client()
        c.hello(extra={"caps": {"video": ["h264"], "audio": ["aac"], "aead": True}})
        n = c.expect("WELCOME")["net"]
        self.assertEqual((n["nack"], n["fecK"]), (False, 0))
        self.assertNotIn("fecSsrc", n)

    def _feedback(self, sock, ftype, body):
        sock.sendto(b"BF" + bytes([2, ftype]) + struct.pack("<H", len(body)) + body,
                    ("127.0.0.1", self.server.feedback_port))

    def test_nack_reenvia_o_mesmo_datagrama_cifrado(self):
        c, u, w = self.start_stream()
        vssrc = w["video"]["ssrc"]
        last = None
        t_end = time.monotonic() + 0.8                  # acumula bytes enviados (teto de 15%)
        while time.monotonic() < t_end:
            data, _ = u.recvfrom(2048)
            if struct.unpack_from("!I", data, 8)[0] == vssrc:
                last = data
        self.assertIsNotNone(last)
        seq = struct.unpack_from("!H", last, 2)[0]
        self._feedback(u, 2, struct.pack("<IHH", vssrc, seq, 0))
        t_end = time.monotonic() + 1.0
        again = False
        while time.monotonic() < t_end and not again:
            try:
                data, _ = u.recvfrom(2048)
            except socket.timeout:
                break
            again = data == last                        # mesmo seq, mesmo ciphertext e mesma tag
        self.assertTrue(again, "retransmissao do seq %d nao chegou" % seq)
        # seq fora do anel (250 ms): ignorado em silencio
        self._feedback(u, 2, struct.pack("<IHH", vssrc, (seq + 30000) & 0xFFFF, 0))

    def test_fec_liga_pelo_report_e_a_paridade_confere(self):
        c, u, w = self.start_stream()
        dec = self.decrypt_fn(c, w)
        vssrc, fssrc = w["video"]["ssrc"], w["net"]["fecSsrc"]
        # REPORT com 10/255 de perda de video: liga a FEC desta sessao
        self._feedback(u, 1, struct.pack("<IHBHhHHB", 0, 0, 10, 5, 0, 40, 100, 0))
        video = {}
        groups = []
        t_end = time.monotonic() + 1.5
        while time.monotonic() < t_end:
            try:
                data, _ = u.recvfrom(2048)
            except socket.timeout:
                break
            (marker, pt, seq, ts, ssrc), pl = dec(data)
            if ssrc == vssrc:
                video[seq] = (seq, ts, marker, pl)
            elif ssrc == fssrc:
                self.assertEqual((pt, marker), (98, 0))
                base, k = struct.unpack_from("!HB", pl, 0)
                group = [video.get((base + i) & 0xFFFF) for i in range(k)]
                self.assertNotIn(None, group, "FEC chegou antes do grupo (loopback sem perda)")
                self.assertEqual(pl, bsp.build_fec_payload(group))
                self.assertEqual(ts, group[-1][1])                # ts do ultimo protegido
                self.assertTrue(k == 10 or group[-1][2] == 1)     # fecha em K ou no fim do quadro
                groups.append(k)
        self.assertGreater(len(groups), 3)

    def test_aead_so_se_o_receptor_declara(self):
        c = self.client()
        c.hello(aead=False)
        self.assertFalse(c.expect("WELCOME")["net"]["aead"])

    def test_prova_invalida_gera_auth(self):
        c = self.client()
        c.hello(token_kt=hashlib.sha256(b"outro token").digest())
        m = c.expect("ERROR")
        self.assertEqual(m["code"], "AUTH")
        self.assertEqual(c.read(2.0)["type"], "<EOF>")

    def test_prova_legada_hello_e_aceita(self):
        c = self.client()
        c.hello(label=b"HELLO")
        c.expect("WELCOME")

    def test_versao_errada(self):
        c = self.client()
        c.hello(version=3)
        m = c.expect("ERROR")
        self.assertEqual((m["code"], m["supported"]), ("VERSION", [2]))

    def test_nao_responde_antes_de_autenticar(self):
        c = self.client()
        c.send({"type": "HEARTBEAT", "id": 1, "ts": 1})
        m = c.expect("ERROR")
        self.assertEqual(m["code"], "AUTH")

    def test_linha_acima_de_8kib(self):
        c = self.client()
        c.send_raw(b"x" * 9000)
        m = c.expect("ERROR")
        self.assertEqual(m["code"], "FORMAT")
        self.assertEqual(c.read(2.0)["type"], "<EOF>")

    def test_sem_autenticar_em_4s_fecha(self):
        c = self.client()
        t0 = time.monotonic()
        m = c.expect("ERROR", timeout=6.0)
        self.assertEqual(m["code"], "AUTH")
        self.assertTrue(3.5 <= time.monotonic() - t0 <= 5.5)

    def test_terceira_sessao_recebe_busy(self):
        a, b = self.client(), self.client()
        a.hello()
        b.hello()
        a.expect("WELCOME")
        b.expect("WELCOME")
        c = self.client()
        self.assertEqual(c.expect("ERROR")["code"], "BUSY")

    # ---- controle
    def test_heartbeat_ack_e_heartbeat_da_fonte(self):
        c = self.client()
        c.hello()
        c.expect("WELCOME")
        c.send({"type": "HEARTBEAT", "id": 77, "ts": 123456})
        ack = c.expect("HEARTBEAT_ACK")
        self.assertEqual((ack["id"], ack["ts"]), (77, 123456))
        hb = c.expect("HEARTBEAT", timeout=3.0)
        c.send({"type": "HEARTBEAT_ACK", "id": hb["id"], "ts": hb["ts"]})
        c.send({"type": "MENSAGEM_NOVA", "x": 1})           # tipo desconhecido e ignorado
        c.send({"type": "HEARTBEAT", "id": 78, "ts": 1})
        self.assertEqual(c.expect("HEARTBEAT_ACK")["id"], 78)

    def test_ready_invalido(self):
        c = self.client()
        c.hello()
        c.expect("WELCOME")
        c.send({"type": "READY", "udpPort": 0})
        self.assertEqual(c.expect("ERROR")["code"], "FORMAT")

    # ---- midia
    def test_midia_aead_decifra_stap_a_e_sr_no_controle(self):
        c, u, w = self.start_stream(aead=True)
        dec = self.decrypt_fn(c, w)
        vssrc, assrc = w["video"]["ssrc"], w["audio"]["ssrc"]
        vpk, apk = [], []
        t_end = time.monotonic() + 1.5
        while time.monotonic() < t_end:
            data, _ = u.recvfrom(2048)
            self.assertLessEqual(len(data), 12 + 1200 + 16)
            (marker, pt, seq, ts, ssrc), pl = dec(data)
            if ssrc == vssrc:
                self.assertEqual(pt, 96)
                vpk.append((seq, ts, marker, pl))
            elif ssrc == assrc:
                self.assertEqual(pt, 97)
                apk.append((seq, ts, marker, pl))
        self.assertGreater(len(vpk), 10)
        self.assertGreater(len(apk), 30)
        # primeiro pacote de video: STAP-A com SPS e PPS do WELCOME
        first = vpk[0][3]
        self.assertEqual(first[0] & 0x1F, 24)
        ln = struct.unpack(">H", first[1:3])[0]
        self.assertEqual(first[3:3 + ln], base64.b64decode(w["video"]["sps"]))
        # remontagem: o primeiro AU e IDR
        aus = bsp.depacketize_video(vpk)
        self.assertTrue(aus[0][2])
        self.assertIn(5, [n[0] & 0x1F for n in aus[0][1]])
        # audio: 1 quadro AAC por pacote, ts +1024
        self.assertEqual(apk[1][1] - apk[0][1], 1024)
        self.assertEqual(len(bsp.depacketize_aac(apk[0][3])), 1)
        # SR no canal de controle (ntp, vrtp, artp)
        seen = {}
        end = time.monotonic() + 3.0
        while ("SR" not in seen or "META" not in seen) and time.monotonic() < end:
            m = c.read(0.5)
            if m:
                seen.setdefault(m["type"], m)
        sr = seen["SR"]
        unix = (sr["ntpSec"] - 2208988800) + sr["ntpFrac"] / 2 ** 32
        self.assertAlmostEqual(unix, time.time(), delta=5)
        self.assertTrue(0 <= sr["video"]["rtp"] < 2 ** 32 and 0 <= sr["audio"]["rtp"] < 2 ** 32)
        # META
        self.assertEqual(seen["META"]["orientation"], 0)

    def test_midia_em_claro(self):
        c, u, w = self.start_stream(aead=False)
        self.assertFalse(w["net"]["aead"])
        data, _ = u.recvfrom(2048)
        marker, pt, seq, ts, ssrc, hdr, rest = bsp.parse_rtp(data)
        self.assertEqual(ssrc, w["video"]["ssrc"])
        self.assertEqual(rest[0] & 0x1F, 24)                  # STAP-A em claro

    def test_pli_reenvia_idr_e_limita_a_1_por_500ms(self):
        c, u, w = self.start_stream(aead=True)
        dec = self.decrypt_fn(c, w)
        vssrc = w["video"]["ssrc"]

        def stap_times(duration):
            out = []
            end = time.monotonic() + duration
            while time.monotonic() < end:
                try:
                    data, _ = u.recvfrom(2048)
                except socket.timeout:
                    break
                (marker, pt, seq, ts, ssrc), pl = dec(data)
                if ssrc == vssrc and pl[0] & 0x1F == 24:
                    out.append(ts)
            return out

        first = stap_times(0.3)
        self.assertEqual(len(first), 1)                       # so o IDR inicial
        fb = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udps.append(fb)
        pli = b"BF\x02\x03" + struct.pack("<HI", 4, vssrc)
        fb.sendto(pli, ("127.0.0.1", self.server.feedback_port))
        fb.sendto(pli, ("127.0.0.1", self.server.feedback_port))     # dentro de 500 ms: ignorado
        fb.sendto(b"lixo", ("127.0.0.1", self.server.feedback_port))  # malformado: ignorado em silencio
        more = stap_times(0.8)
        self.assertEqual(len(more), 1)
        self.assertGreater((more[0] - first[0]) & 0xFFFFFFFF, 0)
        sess = self.server.sessions[0]
        self.assertEqual(sess.pli_count, 1)
        self.assertEqual(sess.pli_ignored, 1)
        self.assertEqual(sess.engine.idr_forced, 1)

    def test_queda_do_tcp_para_a_midia_e_libera_a_vaga(self):
        c, u, w = self.start_stream(aead=False)
        u.recvfrom(2048)
        c.close()
        end = time.monotonic() + 3
        while self.server.sessions and time.monotonic() < end:
            time.sleep(0.02)
        self.assertEqual(self.server.sessions, [])
        c2 = self.client()
        c2.hello()
        c2.expect("WELCOME")                                  # volta a aceitar


@unittest.skipUnless(_ffmpeg_ok(), "ffmpeg nao encontrado")
class TestStopStartFormat(unittest.TestCase):
    def test_stop_start_e_format(self):
        server = bsp.SourceServer(_args(["--no-aead", "--stop-after", "1.0", "--start-after", "0.8",
                                         "--format-change-after", "0.3", "--format-change-size", "192x108"]))
        server.start()
        c = _Client(server.tcp_port)
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        udp.bind(("127.0.0.1", 0))
        udp.settimeout(0.3)
        try:
            c.hello(aead=False)
            w = c.expect("WELCOME")
            c.send({"type": "READY", "udpPort": udp.getsockname()[1]})
            fmt = c.expect("FORMAT", timeout=3.0)
            self.assertEqual((fmt["video"]["width"], fmt["video"]["height"]), (192, 108))
            self.assertEqual(fmt["video"]["ssrc"], w["video"]["ssrc"])
            self.assertNotEqual(fmt["video"]["sps"], w["video"]["sps"])
            self.assertEqual(fmt["audio"]["config"], w["audio"]["config"])
            c.expect("STOP", timeout=3.0)
            while True:                                         # esvazia o que ja estava em transito
                try:
                    udp.recvfrom(2048)
                except socket.timeout:
                    break
            self.assertRaises(socket.timeout, udp.recvfrom, 2048)   # pausado: nada chega
            c.expect("START", timeout=3.0)
            vp = None
            for _ in range(20):                                 # o audio tambem volta; acha o 1o de video
                data, _ = udp.recvfrom(2048)
                if bsp.parse_rtp(data)[4] == w["video"]["ssrc"]:
                    vp = bsp.parse_rtp(data)
                    break
            self.assertIsNotNone(vp)
            self.assertEqual(vp[6][0] & 0x1F, 24)               # retoma com SPS/PPS + IDR
        finally:
            c.close()
            udp.close()
            server.stop()


if __name__ == "__main__":
    unittest.main()
