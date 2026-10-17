#!/usr/bin/env python3
"""Baixa SOMENTE os headers necessarios para tools/syntax-check.sh (sem baixar os zips inteiros):
  - OBS 32.2.2: libobs/*.h(pp) + frontend/api/obs-frontend-api.h  (raw.githubusercontent.com)
  - FFmpeg n8.1.2 (obs-deps 2026-07-15): include/libav{codec,util,format}, libswscale, libswresample
  - Qt 6.11.1 (obs-deps-qt6 2026-07-15): include/QtCore, QtGui, QtWidgets, QtNetwork, QtConcurrent
  - fake/obsconfig.h (obsconfig.h de mentira)
Os .zip sao lidos por HTTP Range (so o diretorio central + os arquivos pedidos).
Uso: python tools/fetch-syntax-headers.py [DESTINO]   (padrao: $BDSM_HDR_CACHE ou ~/.cache/bdsm-link-headers)
"""
import io, json, os, queue, sys, threading, urllib.request, zipfile

OBS_TAG = "32.2.2"
DEPS = "https://github.com/obsproject/obs-deps/releases/download/2026-07-15/windows-deps-2026-07-15-x64.zip"
QT = "https://github.com/obsproject/obs-deps/releases/download/2026-07-15/windows-deps-qt6-2026-07-15-x64.zip"
FFMPEG_DIRS = ("include/libavcodec/", "include/libavutil/", "include/libavformat/", "include/libswscale/", "include/libswresample/")
QT_DIRS = tuple(f"include/{m}/" for m in ("QtCore", "QtGui", "QtWidgets", "QtNetwork", "QtConcurrent"))

FAKE_OBSCONFIG = """/* obsconfig.h de mentira, SO para verificar sintaxe (g++ -fsyntax-only). */
#pragma once
#define OBS_DATA_PATH "data"
#define OBS_INSTALL_PREFIX ""
#define OBS_PLUGIN_DESTINATION "obs-plugins"
#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
#define OBS_COMMIT "0000000"
#define OBS_VERSION "32.2.2"
#define OBS_QT_VERSION 6
#define ENABLE_HEVC 1
#define ENABLE_NEW_MPEGTS_OUTPUT 1
#define ENABLE_FFMPEG_MUX_DEBUG 0
#define ENABLE_UPDATER 1
"""


class HttpFile(io.RawIOBase):
    """Arquivo remoto somente-leitura via HTTP Range (segue o redirect do GitHub uma vez)."""

    def __init__(self, url):
        class NoRedir(urllib.request.HTTPRedirectHandler):
            def redirect_request(self, *a, **k):
                return None
        try:
            urllib.request.build_opener(NoRedir).open(urllib.request.Request(url, headers={"Range": "bytes=0-0"}))
        except urllib.error.HTTPError as e:
            if e.code in (301, 302, 303, 307, 308):
                url = e.headers["Location"]
            else:
                raise
        self.url = url
        r = urllib.request.urlopen(urllib.request.Request(url, headers={"Range": "bytes=0-0"}))
        self.size = int(r.headers["Content-Range"].split("/")[1])
        self.pos = 0

    def seekable(self): return True
    def readable(self): return True
    def tell(self): return self.pos

    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else (self.pos + off if whence == 1 else self.size + off)
        return self.pos

    def read(self, n=-1):
        n = self.size - self.pos if n < 0 else min(n, self.size - self.pos)
        if n <= 0:
            return b""
        req = urllib.request.Request(self.url, headers={"Range": f"bytes={self.pos}-{self.pos + n - 1}"})
        data = urllib.request.urlopen(req).read()
        self.pos += len(data)
        return data

    def readinto(self, b):
        d = self.read(len(b)); b[:len(d)] = d
        return len(d)


def open_zip(url):
    return zipfile.ZipFile(io.BufferedReader(HttpFile(url), 1 << 16))


def parallel(items, fn, threads=8):
    q = queue.Queue()
    for i in items:
        q.put(i)
    errs = []

    def w():
        ctx = None
        while True:
            try:
                i = q.get_nowait()
            except queue.Empty:
                return
            try:
                ctx = fn(i, ctx)
            except Exception as e:  # noqa
                errs.append((i, str(e)))
    ts = [threading.Thread(target=w) for _ in range(threads)]
    [t.start() for t in ts]
    [t.join() for t in ts]
    return errs


def fetch_zip(url, out, prefixes):
    names = [n for n in open_zip(url).namelist() if n.startswith(prefixes) and not n.endswith("/")]
    print(f"{len(names)} arquivos de {url.rsplit('/', 1)[1]}")

    def one(name, z):
        dest = os.path.join(out, name)
        if os.path.exists(dest):
            return z
        z = z or open_zip(url)
        data = z.read(name)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "wb") as f:
            f.write(data)
        return z
    return parallel(names, one)


def fetch_obs(out):
    tree = json.load(urllib.request.urlopen(f"https://api.github.com/repos/obsproject/obs-studio/git/trees/{OBS_TAG}?recursive=1"))
    files = [x["path"] for x in tree["tree"] if x["type"] == "blob" and (
        (x["path"].startswith("libobs/") and x["path"].endswith((".h", ".hpp"))) or x["path"] == "frontend/api/obs-frontend-api.h")]
    print(f"{len(files)} arquivos do OBS {OBS_TAG}")

    def one(f, ctx):
        d = os.path.join(out, "obs", f)
        if os.path.exists(d):
            return ctx
        data = urllib.request.urlopen(f"https://raw.githubusercontent.com/obsproject/obs-studio/{OBS_TAG}/{f}", timeout=60).read()
        os.makedirs(os.path.dirname(d), exist_ok=True)
        with open(d, "wb") as fh:
            fh.write(data)
        return ctx
    return parallel(files, one)


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("BDSM_HDR_CACHE") or os.path.expanduser("~/.cache/bdsm-link-headers")
    os.makedirs(os.path.join(out, "fake"), exist_ok=True)
    with open(os.path.join(out, "fake", "obsconfig.h"), "w") as f:
        f.write(FAKE_OBSCONFIG)
    errs = fetch_obs(out) + fetch_zip(DEPS, os.path.join(out, "deps"), FFMPEG_DIRS) + fetch_zip(QT, os.path.join(out, "qt"), QT_DIRS)
    print("erros:", errs or "nenhum")
    sys.exit(1 if errs else 0)


if __name__ == "__main__":
    main()
