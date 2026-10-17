"""Testes do receptor BSP simulado (stdlib; sem rede real: so loopback 127.0.0.1)."""
import hashlib
import hmac
import json
import os
import socket
import struct
import tempfile
import threading
import time
import unittest

import _setup  # noqa: F401

import bsp_receiver_sim as sim

try:
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
except Exception:  # pragma: no cover
    AESGCM = None

START = b"\x00\x00\x00\x01"


def rtp_packet(seq, ts, ssrc, payload, marker=False, pt=96):
    return struct.pack(">BBHII", 0x80, (0x80 if marker else 0) | pt, seq & 0xFFFF, ts & 0xFFFFFFFF, ssrc) + payload


def nal(header, size, fill=0x55):
    return bytes([header]) + bytes([fill]) * (size - 1)


def hexbytes(s):
    return bytes.fromhex(s)


class CryptoTests(unittest.TestCase):
    def test_hkdf_rfc5869_case1(self):
        ikm = bytes([0x0B] * 22)
        salt = hexbytes("000102030405060708090a0b0c")
        info = hexbytes("f0f1f2f3f4f5f6f7f8f9")
        self.assertEqual(sim.hkdf_extract(salt, ikm).hex(), "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5")
        self.assertEqual(
            sim.hkdf(ikm, salt, info, 42).hex(),
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
        )

    def test_hkdf_rfc5869_case3_empty_salt_and_info(self):
        self.assertEqual(
            sim.hkdf(bytes([0x0B] * 22), b"", b"", 42).hex(),
            "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8",
        )

    def test_hmac_rfc4231_case2(self):
        mac = hmac.new(b"Jefe", b"what do ya want for nothing?", hashlib.sha256).hexdigest()
        self.assertEqual(mac, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843")

    def test_cross_implementation_vector_matches_the_kotlin_source(self):
        # Mesmos valores do BspCryptoTest.crossImplementationVector_matchesThePythonSimulator (Kotlin)
        kt = sim.link_key("token-de-teste")
        nonce_r = bytes(range(1, 17))
        nonce_s = bytes(range(0xA0, 0xB0))
        self.assertEqual(kt.hex(), "20fd0ba9f641280a22f72a1145a0892b225fb0b2fdd75a53ba4f83f4596c72ae")
        self.assertEqual(sim.hello_proof(kt, nonce_r).hex(), "d755f938554f211a0de3e5e8c33498eeac0f408caf34d21b903a514044554083")
        self.assertEqual(sim.welcome_proof(kt, nonce_r, nonce_s).hex(), "0a5809f5a82df32d07c82ec6c34ee2f7d58a8c29b7291765990292be3b7a4f91")
        key, salt = sim.derive_session_keys(kt, nonce_r, nonce_s, 0x12345678)
        self.assertEqual(key.hex(), "6a684270cb9909b92542a254994d4077")
        self.assertEqual(salt.hex(), "813d8333")

    def test_session_key_depends_on_every_input(self):
        kt = sim.link_key("a")
        base = sim.derive_session_keys(kt, b"r" * 16, b"s" * 16, 1)
        self.assertNotEqual(base, sim.derive_session_keys(kt, b"r" * 16, b"s" * 16, 2))
        self.assertNotEqual(base, sim.derive_session_keys(kt, b"r" * 16, b"t" * 16, 1))
        self.assertNotEqual(base, sim.derive_session_keys(sim.link_key("b"), b"r" * 16, b"s" * 16, 1))

    def test_sequence_extender_and_replay_window(self):
        e = sim.SequenceExtender()
        self.assertEqual(e.extend(65530), 65530)
        self.assertEqual(e.extend(65535), 65535)
        self.assertEqual(e.extend(0), 65536)
        self.assertEqual(e.extend(65534), 65534)
        self.assertEqual(e.extend(2), 65538)
        w = sim.ReplayWindow(1024)
        self.assertFalse(w.is_replay(100))
        w.mark(100)
        self.assertTrue(w.is_replay(100))
        self.assertFalse(w.is_replay(99))
        w.mark(5000)
        self.assertTrue(w.is_replay(100))  # fora da janela
        self.assertFalse(w.is_replay(5001))

    @unittest.skipIf(AESGCM is None, "pacote cryptography ausente")
    def test_stream_decryptor_round_trip_tamper_and_replay(self):
        key, salt = sim.derive_session_keys(sim.link_key("x"), b"r" * 16, b"s" * 16, 7)
        ssrc = 0xABCDEF01
        aes = AESGCM(key)

        def seal(seq, payload):
            header = rtp_packet(seq, 1000, ssrc, b"")
            index = seq  # sem rollover neste teste
            nonce = salt + struct.pack(">II", ssrc, index)
            return header + aes.encrypt(nonce, payload, header)

        dec = sim.StreamDecryptor(key, salt, ssrc)
        pkt = seal(10, b"carga util")
        plain = dec.open(pkt)
        self.assertEqual(plain[12:], b"carga util")
        self.assertIsNone(dec.open(pkt), "repeticao")
        tampered = bytearray(seal(11, b"abc"))
        tampered[-1] ^= 1
        self.assertIsNone(dec.open(bytes(tampered)))
        header_tamper = bytearray(seal(12, b"abc"))
        header_tamper[5] ^= 1
        self.assertIsNone(dec.open(bytes(header_tamper)))
        self.assertIsNotNone(dec.open(seal(12, b"abc")), "um pacote bom depois dos ruins continua valido")
        self.assertIsNone(sim.StreamDecryptor(key, salt, ssrc + 1).open(seal(13, b"abc")), "outro SSRC")

    @unittest.skipIf(AESGCM is None, "pacote cryptography ausente")
    def test_stream_decryptor_survives_sequence_rollover(self):
        key, salt = sim.derive_session_keys(sim.link_key("x"), b"r" * 16, b"s" * 16, 7)
        ssrc = 5
        aes = AESGCM(key)
        dec = sim.StreamDecryptor(key, salt, ssrc)
        for index in (65533, 65534, 65535, 65536, 65537):
            seq = index & 0xFFFF
            header = rtp_packet(seq, 0, ssrc, b"")
            nonce = salt + struct.pack(">II", ssrc, index)
            self.assertIsNotNone(dec.open(header + aes.encrypt(nonce, b"x" * 10, header)), "index %d" % index)


class RtpTests(unittest.TestCase):
    def test_parse_rtp_basic_and_invalid(self):
        p = rtp_packet(7, 123456, 0x11223344, b"hello", marker=True, pt=97)
        marker, pt, seq, ts, ssrc, payload = sim.parse_rtp(p)
        self.assertEqual((marker, pt, seq, ts, ssrc, payload), (True, 97, 7, 123456, 0x11223344, b"hello"))
        self.assertIsNone(sim.parse_rtp(b"\x00" * 5))
        self.assertIsNone(sim.parse_rtp(b"\x40" + b"\x00" * 20), "versao 1")

    def test_parse_rtp_handles_csrc_extension_and_padding(self):
        base = bytearray(rtp_packet(1, 2, 3, b""))
        base[0] = 0x80 | 0x20 | 0x10 | 0x01  # P, X, CC=1
        data = bytes(base) + b"\x00\x00\x00\x01" + b"\xBE\xDE\x00\x01" + b"\x00" * 4 + b"payload" + b"\x00\x00\x03"
        self.assertEqual(sim.parse_rtp(data)[5], b"payload")


class DepacketizerTests(unittest.TestCase):
    def test_single_nal_and_marker(self):
        d = sim.H264Depacketizer()
        n = nal(0x41, 50)
        self.assertEqual(d.push(n, marker=True), [START + n])

    def test_stap_a_then_fu_a_frame(self):
        d = sim.H264Depacketizer()
        sps, pps = nal(0x67, 20), nal(0x68, 8)
        stap = bytes([0x78]) + struct.pack(">H", len(sps)) + sps + struct.pack(">H", len(pps)) + pps
        idr = nal(0x65, 3000, 0x33)
        body = idr[1:]
        frags = [body[i:i + 1198] for i in range(0, len(body), 1198)]
        self.assertEqual(d.push(stap, marker=False), [])
        out = []
        for i, f in enumerate(frags):
            header = 5 | (0x80 if i == 0 else 0) | (0x40 if i == len(frags) - 1 else 0)
            out += d.push(bytes([(0x65 & 0xE0) | 28, header]) + f, marker=i == len(frags) - 1)
        self.assertEqual(len(out), 1)
        self.assertEqual(out[0], START + sps + START + pps + START + idr)
        self.assertEqual(sim.nal_types(out[0]), [7, 8, 5])

    def test_loss_in_the_middle_of_a_frame_is_dropped_by_reset(self):
        d = sim.H264Depacketizer()
        d.push(bytes([0x7C, 0x85]) + b"abc", marker=False)  # FU-A inicio
        d.reset_frame()  # o receptor detectou buraco de seq
        self.assertEqual(d.push(bytes([0x7C, 0x45]) + b"zzz", marker=True), [], "fim sem inicio nao gera NAL")
        self.assertGreaterEqual(d.errors, 1)

    def test_malformed_payloads_do_not_raise(self):
        d = sim.H264Depacketizer()
        for bad in (b"", b"\x18", b"\x18\x00\x10abc", b"\x1c", b"\x1d\x00"):
            d.push(bad, marker=True)

    def test_aac_hbr_depacketizer_and_adts(self):
        d = sim.AacDepacketizer()
        au = bytes(range(200))
        payload = b"\x00\x10" + struct.pack(">H", len(au) << 3) + au
        self.assertEqual(d.push(payload), [au])
        two = b"\x00\x20" + struct.pack(">HH", 3 << 3, 2 << 3) + b"abc" + b"de"
        self.assertEqual(d.push(two), [b"abc", b"de"])
        self.assertEqual(d.push(b"\x00\x10\x00"), [])
        self.assertEqual(d.push(b"\x00\x10" + struct.pack(">H", 100 << 3) + b"curto"), [])
        self.assertGreaterEqual(d.errors, 2)

    def test_adts_header_and_audio_specific_config(self):
        self.assertEqual(sim.adts_header(100).hex(), "fff14c800d7ffc")
        self.assertEqual(sim.parse_audio_specific_config(b"\x11\x90"), (2, 48000, 2))
        self.assertIsNone(sim.parse_audio_specific_config(b"\x11"))


class FeedbackTests(unittest.TestCase):
    def test_pli_layout(self):
        self.assertEqual(sim.build_pli(0xDEADBEEF), b"BF\x02\x03\x04\x00\xef\xbe\xad\xde")

    def test_report_layout_matches_the_spec_table(self):
        pkt = sim.build_report(123456, 4321, 26, 12, -300, 45, 9000, 5)
        self.assertEqual(pkt[:6], b"BF\x02\x01\x10\x00")
        ts, seq, lossv, jitter, grad, buf, kbps, lossa = struct.unpack("<IHBHhHHB", pkt[6:])
        self.assertEqual((ts, seq, lossv, jitter, grad, buf, kbps, lossa), (123456, 4321, 26, 12, -300, 45, 9000, 5))
        self.assertEqual(len(pkt), 6 + 16)

    def test_report_clamps_out_of_range_values(self):
        pkt = sim.build_report(1, 70000, 999, 99999, -99999, 99999, 99999, 999)
        _, seq, lossv, jitter, grad, buf, kbps, lossa = struct.unpack("<IHBHhHHB", pkt[6:])
        self.assertEqual((seq, lossv, jitter, grad, buf, kbps, lossa), (70000 & 0xFFFF, 255, 0xFFFF, -32768, 0xFFFF, 0xFFFF, 255))


class StatsTests(unittest.TestCase):
    def test_loss_dup_reorder_and_wrap(self):
        s = sim.StreamStats(90000)
        for seq in (65533, 65534, 0, 2, 1, 1, 3):  # 65535 perdido; 1 chega fora de ordem; 1 duplicado
            s.on_packet(seq, seq * 3000, 100, seq / 30.0)
        self.assertEqual(s.expected, 7)  # 65533..3 = 7 indices
        self.assertEqual(s.received, 6)
        self.assertEqual(s.lost, 1)
        self.assertEqual(s.dups, 1)
        self.assertEqual(s.reordered, 1)

    def test_interval_loss_fraction(self):
        s = sim.StreamStats(90000)
        for seq in (0, 1, 2, 4, 5, 6, 7, 8, 9, 10):  # 3 perdido: 1 de 11 -> 23/256
            s.on_packet(seq, 0, 10, 0)
        self.assertEqual(s.interval_loss_fraction(), (1 << 8) // 11)
        self.assertEqual(s.interval_loss_fraction(), 0, "sem pacotes novos")


class LineReaderTests(unittest.TestCase):
    def test_lines_split_and_limit(self):
        a, b = socket.socketpair()
        try:
            b.sendall(b'{"type":"A"}\n{"type":"B"}\n\n{"type":"C"}\n')
            r = sim.LineReader(a)
            a.settimeout(2)
            self.assertEqual([r.read()["type"] for _ in range(3)], ["A", "B", "C"])
            b.sendall(b"x" * (sim.MAX_LINE + 10))
            with self.assertRaises(ValueError):
                r.read()
            b.close()
        finally:
            a.close()


# ------------------------------------------------------------------------------------------
# Celular simulado (lado FONTE) em loopback, para exercitar o receptor de ponta a ponta
# ------------------------------------------------------------------------------------------
class FakePhone(threading.Thread):
    """Servidor BSP minimo: autentica o HELLO, manda WELCOME, espera READY e envia midia UDP."""

    def __init__(self, token, aead=True, accept=True, frames=12, send_media=True):
        super().__init__(daemon=True)
        self.token = token
        self.aead = aead and AESGCM is not None
        self.accept = accept
        self.frames = frames
        self.send_media = send_media
        self.srv = socket.socket()
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen(2)
        self.port = self.srv.getsockname()[1]
        self.fb = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.fb.bind(("127.0.0.1", 0))
        self.fb.settimeout(0.2)
        self.feedback = []
        self.ready_port = None
        self.done = threading.Event()
        self.hello = None

    def run(self):
        threading.Thread(target=self._collect_feedback, daemon=True).start()
        try:
            conn, _ = self.srv.accept()
            conn.settimeout(5)
            reader = sim.LineReader(conn)
            hello = reader.read()
            self.hello = hello
            kt = sim.link_key(self.token)
            nonce_r = __import__("base64").b64decode(hello["nonce"])
            proof = __import__("base64").b64decode(hello["auth"]["proof"])
            if not self.accept or not hmac.compare_digest(proof, sim.hello_proof(kt, nonce_r)):
                sim.send_json(conn, {"type": "ERROR", "code": "AUTH", "message": "autenticação inválida"})
                time.sleep(0.2)
                conn.close()
                return
            nonce_s = os.urandom(16)
            session_id = 0x01020304
            b64 = __import__("base64").b64encode
            welcome = {
                "type": "WELCOME", "protocolVersion": 2, "sessionId": session_id, "deviceName": "Fake", "nonce": b64(nonce_s).decode(),
                "video": {"codec": "h264", "width": 1280, "height": 720, "fps": 30, "bitrateKbps": 4000, "ssrc": 1111, "pt": 96},
                "audio": {"codec": "aac", "rate": 48000, "channels": 2, "ssrc": 2222, "pt": 97, "config": b64(b"\x11\x90").decode()},
                "net": {"mtu": 1200, "latencyMs": 80, "fecK": 0, "nack": False, "feedbackPort": self.fb.getsockname()[1], "aead": self.aead},
                "keyframeIntervalMs": 2000,
                "auth": {"proof": b64(sim.welcome_proof(kt, nonce_r, nonce_s)).decode()},
            }
            sim.send_json(conn, welcome)
            ready = reader.read()
            while ready and ready.get("type") != "READY":
                ready = reader.read()
            self.ready_port = ready["udpPort"]
            if self.send_media:
                self._send_media(kt, nonce_r, nonce_s, session_id)
            time.sleep(0.8)
            try:
                sim.send_json(conn, {"type": "BYE"})
            except OSError:
                pass
            conn.close()
        except Exception:
            pass
        finally:
            self.done.set()
            for s in (self.srv, self.fb):
                try:
                    s.close()
                except OSError:
                    pass

    def _collect_feedback(self):
        while not self.done.is_set():
            try:
                data, _ = self.fb.recvfrom(256)
                self.feedback.append(data)
            except socket.timeout:
                continue
            except OSError:
                return

    def _send_media(self, kt, nonce_r, nonce_s, session_id):
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        seal = {}
        if self.aead:
            key, salt = sim.derive_session_keys(kt, nonce_r, nonce_s, session_id)
            aes = AESGCM(key)
            seal = {ssrc: (aes, salt) for ssrc in (1111, 2222)}

        def send(seq, ts, ssrc, payload, marker, pt):
            header = rtp_packet(seq, ts, ssrc, b"", marker, pt)
            if ssrc in seal:
                aes, salt = seal[ssrc]
                nonce = salt + struct.pack(">II", ssrc, seq)
                data = header + aes.encrypt(nonce, payload, header)
            else:
                data = header + payload
            udp.sendto(data, ("127.0.0.1", self.ready_port))

        sps, pps = nal(0x67, 20, 0x11), nal(0x68, 8, 0x22)
        seq_v, seq_a = 100, 500
        for f in range(self.frames):
            ts = 90000 + f * 3000
            if f == 0:  # IDR com STAP-A (SPS+PPS) e FU-A
                send(seq_v, ts, 1111, bytes([0x78]) + struct.pack(">H", len(sps)) + sps + struct.pack(">H", len(pps)) + pps, False, 96)
                seq_v += 1
                idr = nal(0x65, 2500, 0x33)
                body = idr[1:]
                frags = [body[i:i + 1198] for i in range(0, len(body), 1198)]
                for i, frag in enumerate(frags):
                    header = 5 | (0x80 if i == 0 else 0) | (0x40 if i == len(frags) - 1 else 0)
                    send(seq_v, ts, 1111, bytes([0x7C, header]) + frag, i == len(frags) - 1, 96)
                    seq_v += 1
            else:
                send(seq_v, ts, 1111, nal(0x41, 400 + f, 0x44), True, 96)
                seq_v += 1
            for _ in range(2):  # ~2 quadros AAC por quadro de video
                au = bytes([f]) * 100
                send(seq_a, 48000 + (seq_a - 500) * 1024, 2222, b"\x00\x10" + struct.pack(">H", len(au) << 3) + au, True, 97)
                seq_a += 1
            time.sleep(0.02)
        udp.close()


def split_access_units(annexb):
    """Separa um H.264 Annex-B (com AUD, tipo 9, no inicio de cada quadro) em access units de NALs cruas."""
    nals = sim_split_nals(annexb)
    aus, cur = [], []
    for n in nals:
        if (n[0] & 0x1F) == 9 and cur:
            aus.append(cur)
            cur = []
        if (n[0] & 0x1F) != 9:
            cur.append(n)
    if cur:
        aus.append(cur)
    return aus


def sim_split_nals(data):
    out, i = [], 0
    starts = []
    while True:
        j = data.find(b"\x00\x00\x01", i)
        if j < 0:
            break
        starts.append(j + 3)
        i = j + 3
    for k, s in enumerate(starts):
        e = starts[k + 1] - 3 if k + 1 < len(starts) else len(data)
        while e > s and data[e - 1] == 0:
            e -= 1
        out.append(data[s:e])
    return out


def split_adts(data):
    frames, i = [], 0
    while i + 7 <= len(data):
        flen = ((data[i + 3] & 3) << 11) | (data[i + 4] << 3) | (data[i + 5] >> 5)
        frames.append(data[i + 7:i + flen])
        i += flen
    return frames


class RealMediaPhone(FakePhone):
    """FakePhone que empacota H.264/AAC reais (STAP-A para SPS+PPS, FU-A, RFC 3640), como a fonte Kotlin."""

    def _send_media(self, kt, nonce_r, nonce_s, session_id):
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        seal = {}
        if self.aead:
            key, salt = sim.derive_session_keys(kt, nonce_r, nonce_s, session_id)
            aes = AESGCM(key)
            seal = {ssrc: (aes, salt) for ssrc in (1111, 2222)}

        def send(seq, ts, ssrc, payload, marker, pt):
            header = rtp_packet(seq, ts, ssrc, b"", marker, pt)
            if ssrc in seal:
                aes, salt = seal[ssrc]
                payload = aes.encrypt(salt + struct.pack(">II", ssrc, seq), payload, header)
            udp.sendto(header + payload, ("127.0.0.1", self.ready_port))

        seq_v = 7
        aus = split_access_units(self.video)
        audio_frames = split_adts(self.audio)
        for f, nals in enumerate(aus):
            ts = 90000 + f * 3000
            params = [n for n in nals if (n[0] & 0x1F) in (7, 8)]
            rest = [n for n in nals if (n[0] & 0x1F) not in (7, 8)]
            packets = []
            if params:
                packets.append(bytes([0x78]) + b"".join(struct.pack(">H", len(n)) + n for n in params))
            for n in rest:
                if len(n) <= 1200:
                    packets.append(n)
                else:
                    body, nri, typ = n[1:], n[0] & 0x60, n[0] & 0x1F
                    chunks = [body[i:i + 1198] for i in range(0, len(body), 1198)]
                    for i, c in enumerate(chunks):
                        hdr = typ | (0x80 if i == 0 else 0) | (0x40 if i == len(chunks) - 1 else 0)
                        packets.append(bytes([nri | 28, hdr]) + c)
            for i, p in enumerate(packets):
                send(seq_v, ts, 1111, p, i == len(packets) - 1, 96)
                seq_v += 1
            for k in range(2):  # 48000/1024 = 46,9 quadros AAC por segundo contra 30 de video
                idx = f * 2 + k
                if idx < len(audio_frames):
                    au = audio_frames[idx]
                    send(900 + idx, 48000 + idx * 1024, 2222, b"\x00\x10" + struct.pack(">H", len(au) << 3) + au, True, 97)
            time.sleep(0.01)
        # o resto do audio
        for idx in range(len(aus) * 2, len(audio_frames)):
            au = audio_frames[idx]
            send(900 + idx, 48000 + idx * 1024, 2222, b"\x00\x10" + struct.pack(">H", len(au) << 3) + au, True, 97)
        udp.close()

    def __init__(self, token, video, audio, **kw):
        super().__init__(token, **kw)
        self.video, self.audio = video, audio


class EndToEndTests(unittest.TestCase):
    TOKEN = "ab" * 32

    def _run(self, phone, **kw):
        phone.start()
        out = tempfile.mkdtemp(prefix="bspsim_")
        rx = sim.Receiver("127.0.0.1", phone.port, kw.pop("token", self.TOKEN), out, duration=kw.pop("duration", 2.0),
                          aead=phone.aead, quiet=True, **kw)
        summary = rx.run()
        return rx, summary, out

    def test_full_session_writes_video_and_audio(self):
        phone = FakePhone(self.TOKEN, aead=True)
        rx, summary, out = self._run(phone)
        self.assertEqual(summary["error"], None)
        self.assertGreaterEqual(summary["video_frames"], 10)
        self.assertEqual(summary["idr_frames"], 1)
        self.assertEqual(summary["video_lost"], 0)
        self.assertGreaterEqual(summary["audio_frames"], 20)
        self.assertEqual(summary["crypto_failures"], 0)
        with open(os.path.join(out, "video.h264"), "rb") as f:
            video = f.read()
        self.assertTrue(video.startswith(START + nal(0x67, 20, 0x11)), "SPS/PPS/IDR primeiro")
        self.assertEqual(sim.nal_types(video)[:3], [7, 8, 5])
        with open(os.path.join(out, "audio.aac"), "rb") as f:
            audio = f.read()
        self.assertEqual(audio[:2], b"\xff\xf1")
        self.assertEqual(rx.udp_port, phone.ready_port)

    def test_report_feedback_and_pli_reach_the_source(self):
        phone = FakePhone(self.TOKEN, aead=True)
        rx, summary, _ = self._run(phone, pli_at=0.0)
        kinds = {pkt[3] for pkt in phone.feedback if pkt[:2] == b"BF"}
        self.assertIn(1, kinds, "REPORT a cada 250 ms")
        self.assertIn(3, kinds, "PLI pedido por --pli-at")
        pli = next(p for p in phone.feedback if p[3] == 3)
        self.assertEqual(struct.unpack("<I", pli[6:])[0], 1111)

    def test_without_aead_when_the_phone_allows_plain_media(self):
        phone = FakePhone(self.TOKEN, aead=False)
        rx, summary, _ = self._run(phone)
        self.assertGreaterEqual(summary["video_frames"], 10)
        self.assertEqual(rx.decryptors, {})

    def test_wrong_token_is_refused_with_error_auth(self):
        phone = FakePhone(self.TOKEN)
        phone.start()
        rx = sim.Receiver("127.0.0.1", phone.port, "cd" * 32, tempfile.mkdtemp(prefix="bspsim_"), quiet=True)
        with self.assertRaises(PermissionError):
            rx.run()
        self.assertEqual(rx.error[0], "AUTH")

    def test_hello_carries_a_valid_proof_and_never_the_token(self):
        phone = FakePhone(self.TOKEN)
        rx, _, _ = self._run(phone, duration=1.0)
        self.assertNotIn(self.TOKEN, json.dumps(phone.hello))
        self.assertEqual(phone.hello["protocolVersion"], 2)
        self.assertEqual(phone.hello["auth"]["scheme"], "link-token")

    def test_probe_auth_expects_error_auth_and_close(self):
        phone = FakePhone(self.TOKEN)
        phone.start()
        ok, text = sim.probe_auth("127.0.0.1", phone.port)
        self.assertTrue(ok, text)

    def test_real_h264_and_aac_survive_the_packetization_and_mux(self):
        """Gera H.264/AAC reais com o ffmpeg (se existir), empacota como a fonte faz, recebe e confere o mp4."""
        import subprocess
        ffmpeg, ffprobe = sim.find_ffmpeg_tool("ffmpeg"), sim.find_ffmpeg_tool("ffprobe")
        if not ffmpeg or not ffprobe:
            self.skipTest("ffmpeg/ffprobe ausentes")
        src = tempfile.mkdtemp(prefix="bspsrc_")
        v, a = os.path.join(src, "v.h264"), os.path.join(src, "a.aac")
        r1 = subprocess.run([ffmpeg, "-y", "-v", "error", "-f", "lavfi", "-i", "testsrc=size=640x360:rate=30", "-t", "1", "-c:v", "libx264",
                             "-pix_fmt", "yuv420p", "-bf", "0", "-x264-params", "aud=1:keyint=30", "-f", "h264", v], capture_output=True)
        r2 = subprocess.run([ffmpeg, "-y", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000", "-ac", "2", "-t", "1",
                             "-c:a", "aac", "-b:a", "96k", "-f", "adts", a], capture_output=True)
        if r1.returncode or r2.returncode:
            self.skipTest("ffmpeg sem libx264/aac")
        with open(v, "rb") as fv, open(a, "rb") as fa:
            phone = RealMediaPhone(self.TOKEN, fv.read(), fa.read())
        rx, summary, out = self._run(phone, duration=3.0)
        self.assertEqual(summary["video_lost"], 0)
        self.assertGreaterEqual(summary["video_frames"], 28)
        self.assertGreaterEqual(summary["audio_frames"], 40)
        info = sim.make_mp4(out)
        self.assertIn("codec_name=h264", info)
        self.assertIn("width=640", info)
        self.assertIn("codec_name=aac", info)
        decode = subprocess.run([ffmpeg, "-v", "error", "-i", os.path.join(out, "bsp_check.mp4"), "-f", "null", "-"], capture_output=True, text=True)
        self.assertEqual(decode.stderr.strip(), "", "o mp4 remontado precisa decodificar sem erros")

    def test_token_only_comes_from_the_environment(self):
        args = sim.parse_args(["--host", "x"])
        self.assertFalse(any("token" in a.lower() for a in vars(args)), "nao existe argumento de token")


if __name__ == "__main__":
    unittest.main()
