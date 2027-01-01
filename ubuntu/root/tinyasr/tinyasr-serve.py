#!/usr/bin/env python3
"""tinyasr HTTP service (runs inside the Ubuntu chroot, bound to 127.0.0.1:28300).

Endpoints:
  GET  /                       -> live dictation web page (mic -> text), open http://127.0.0.1:28300/
  GET  /health                 -> {"ok":true,"langs":["en","ru","uk"]}
  POST /transcribe?lang=en     body = audio bytes (wav/mp3/ogg/m4a/... anything ffmpeg reads)
                               -> {"ok":true,"lang":"en","text":"...","segments":[{"text","start","end"}],"words":[[...]]}
  POST /transcribe             lang omitted/auto -> tinylid picks en/ru/uk
  GET  /langs                  -> list of model languages
  POST /notify                 body = text -> shows phone notification via Termux bridge (port 28283)

Query params:
  lang=en|ru|uk|auto   (default auto)
  text=1               include plain text in response (default 1)
  words=1              include word timestamps (default 1)
  notify=1             pop a phone notification with the transcript (default 1)
  clip=1               copy transcript to Android clipboard via Termux bridge (default 0)
  quiet=1              suppress stderr logs
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import struct
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.abspath(__file__))
RUN_WASM = os.path.join(ROOT, "run")
CLI_NATIVE = os.path.join(ROOT, "native", "tinyasr-cli")
RUN = CLI_NATIVE if os.path.exists(CLI_NATIVE) else RUN_WASM
MODEL = os.path.join(ROOT, "en-ru-uk.tzf")
VAD = os.path.join(ROOT, "silero_vad.onnx")
PARA = os.path.join(ROOT, "tinypar.tpar")
LID = os.path.join(ROOT, "tinylid.bin")
LANGS = ["en", "ru", "uk"]
STREAM_WASM = os.path.join(ROOT, "stream")
STREAM_NATIVE = os.path.join(ROOT, "native", "tinyasr-stream")
STREAM = STREAM_NATIVE if os.path.exists(STREAM_NATIVE) else STREAM_WASM
NATIVE = STREAM == STREAM_NATIVE
SESSIONS = {}          # sid -> dict(proc, lock)
SESSIONS_LOCK = threading.Lock()

NOTIFY_PORT = 28283
CLIP_PORT = 28282

try:
    import ctypes
    # restore SIGCHLD default so subprocess works normally
except Exception:
    pass


def _send(port: int, data: str) -> bool:
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=5)
        s.sendall(data.encode("utf-8", "replace"))
        s.close()
        return True
    except OSError:
        return False


def notify(title: str, body: str) -> None:
    # Termux bridge reads title on line 1, content on line 2
    line = (title.replace("\n", " ") + "\n" + body.replace("\n", " ") + "\n")
    _send(NOTIFY_PORT, line)


def transcribe(audio_path: str, lang: str, timeout: int = 600):
    """Run tinyasr on an arbitrary audio file. Returns (lang, text, segments)."""
    tmpdir = tempfile.mkdtemp(prefix="tinyasr-")
    wav = os.path.join(tmpdir, "a.wav")
    try:
        subprocess.run(
            ["ffmpeg", "-y", "-loglevel", "error", "-i", audio_path,
             "-ar", "16000", "-ac", "1", "-sample_fmt", "s16", wav],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=120,
        )
        if NATIVE:
            cmd = [RUN, MODEL, VAD, LID, lang, wav]
        else:
            cmd = [RUN, MODEL, VAD, PARA, LID, lang, wav]
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        segments = []
        for line in p.stdout.splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                segments.extend(json.loads(line))
            except json.JSONDecodeError:
                pass
        used_lang = lang
        for line in p.stderr.splitlines():
            if line.startswith("tinylid:"):
                parts = line.split()
                if len(parts) >= 2:
                    used_lang = parts[1]
        text = " ".join(seg["text"] for seg in segments).strip()
        text = " ".join(text.split())
        if p.returncode != 0 and not segments:
            raise RuntimeError(p.stderr.strip()[-500:] or "tinyasr failed")
        return used_lang, text, segments
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        if not getattr(self.server, "quiet", False):
            sys.stderr.write("[tinyasr-serve] " + (fmt % args) + "\n")

    def _raw(self, code: int, body: bytes, ctype="application/json; charset=utf-8"):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        if ctype.startswith("text/html") or ctype.startswith("application/json"):
            self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def session_post(self, u, q):
        if u.path == "/session":
            lang = q.get("lang", ["auto"])[0].lower() or "auto"
            if lang not in LANGS:
                return self._json(400, {"ok": False, "error": f"lang must be one of {LANGS}"})
            try:
                s = Session(lang)
            except Exception as ex:
                return self._json(500, {"ok": False, "error": str(ex)})
            sid = _sid()
            with SESSIONS_LOCK:
                SESSIONS[sid] = s
            return self._json(200, {"ok": True, "id": sid, "lang": lang})
        sid = q.get("id", [""])[0]
        if u.path == "/session/finish":
            with SESSIONS_LOCK:
                s = SESSIONS.get(sid)
            if not s:
                return self._json(404, {"ok": False, "error": "no such session"})
            out = s.finish()
            s.close()
            with SESSIONS_LOCK:
                SESSIONS.pop(sid, None)
            return self._json(200, {"ok": True, "events": json.loads(out) if out.startswith("[") else []})
        if u.path == "/session/close":
            with SESSIONS_LOCK:
                s = SESSIONS.pop(sid, None)
            if s:
                s.close()
            return self._json(200, {"ok": True})
        return self._json(404, {"ok": False, "error": "not found"})

    def session_audio(self, u, q, data):
        # POST /session/<sid>/audio  body = float32 LE mono 16 kHz PCM
        parts = u.path.strip("/").split("/")
        if len(parts) != 3 or parts[0] != "session" or parts[2] != "audio":
            return self._json(404, {"ok": False, "error": "not found"})
        sid = parts[1]
        with SESSIONS_LOCK:
            s = SESSIONS.get(sid)
        if not s:
            return self._json(404, {"ok": False, "error": "no such session"})
        if not data:
            return self._json(200, {"ok": True, "events": []})
        out = s.push(data)
        try:
            ev = json.loads(out)
        except (ValueError, TypeError):
            ev = []
        return self._json(200, {"ok": True, "events": ev})

    def _json(self, code: int, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        u = urllib.parse.urlparse(self.path)
        if u.path in ("/", "/index.html"):
            page = os.path.join(ROOT, "web.html")
            try:
                with open(page, "rb") as f:
                    body = f.read()
            except OSError:
                return self._json(404, {"ok": False, "error": "web.html missing"})
            self._raw(200, body, "text/html; charset=utf-8")
        elif u.path == "/health":
            self._json(200, {"ok": True, "langs": LANGS, "model": os.path.basename(MODEL)})
        elif u.path == "/langs":
            self._json(200, {"langs": LANGS})
        else:
            self._json(404, {"ok": False, "error": "not found"})

    def do_OPTIONS(self):
        # loopback-only service; allow the web UI to be served from any local origin too
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.send_header("Access-Control-Allow-Private-Network", "true")
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_POST(self):
        u = urllib.parse.urlparse(self.path)
        q = urllib.parse.parse_qs(u.query)
        # streaming session endpoints do not use JSON request bodies
        if u.path in ("/session", "/session/finish", "/session/close"):
            return self.session_post(u, q)
        length = int(self.headers.get("Content-Length") or 0)
        data = self.rfile.read(length) if length else b""
        if u.path.startswith("/session/"):
            return self.session_audio(u, q, data)
        quiet = q.get("quiet", ["0"])[0] == "1"
        if u.path == "/notify":
            notify(q.get("title", ["tinyasr"])[0], data.decode("utf-8", "replace")[:2000])
            self._json(200, {"ok": True})
            return
        if u.path != "/transcribe":
            self._json(404, {"ok": False, "error": "not found"})
            return
        if not data:
            self._json(400, {"ok": False, "error": "empty body"})
            return
        lang = q.get("lang", ["auto"])[0].lower() or "auto"
        if lang not in LANGS + ["auto"]:
            self._json(400, {"ok": False, "error": f"lang must be one of {LANGS} or auto"})
            return
        tmp = tempfile.NamedTemporaryFile(prefix="tinyasr-in-", delete=False)
        try:
            tmp.write(data)
            tmp.close()
            used, text, segs = transcribe(tmp.name, lang)
        except Exception as e:
            self._json(500, {"ok": False, "error": str(e)})
            return
        finally:
            try:
                os.unlink(tmp.name)
            except OSError:
                pass
        if q.get("notify", ["1"])[0] == "1":
            notify(f"tinyasr ({used})", text or "[no speech]")
        if q.get("clip", ["0"])[0] == "1":
            _send(CLIP_PORT, text)
        self._json(200, {"ok": True, "lang": used, "text": text,
                         "segments": segs, "chars": len(text)})


def _sid() -> str:
    import secrets
    return secrets.token_urlsafe(9)


class Session:
    def __init__(self, lang: str):
        self.lang = lang
        self.proc = subprocess.Popen(
            [STREAM, MODEL, VAD, PARA, lang],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            bufsize=0,
        )
        self.lock = threading.Lock()
        # wait for "ready"
        line = self.proc.stderr.readline()
        if line.strip() != b"ready":
            err = self.proc.stderr.read().decode("utf-8", "replace")[:300]
            raise RuntimeError(err or "stream did not start")

    def push(self, pcm: bytes) -> str:
        # pcm: float32 LE mono 16k
        with self.lock:
            if self.proc.poll() is not None:
                return "[]"
            try:
                self.proc.stdin.write(struct.pack("<I", len(pcm)))
                self.proc.stdin.write(pcm)
                self.proc.stdin.flush()
            except (BrokenPipeError, OSError):
                return "[]"
            n = len(pcm) // 1600  # 100 ms chunks; worker answers one line per push
            out = []
            # we get exactly one JSON line per push
            line = self.proc.stdout.readline()
            return line.decode("utf-8", "replace").strip() or "[]"

    def finish(self) -> str:
        with self.lock:
            out = []
            if self.proc.poll() is None:
                try:
                    self.proc.stdin.write(struct.pack("<I", 0))
                    self.proc.stdin.flush()
                except (BrokenPipeError, OSError):
                    pass
                try:
                    self.proc.stdin.close()
                except OSError:
                    pass
                # worker prints remaining event lines and exits
                for line in self.proc.stdout.read().splitlines():
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        ev = json.loads(line)
                    except ValueError:
                        continue
                    if isinstance(ev, list):
                        out.extend(ev)
            return json.dumps(out, ensure_ascii=False)

    def close(self):
        try:
            if self.proc.poll() is None:
                self.proc.terminate()
        except OSError:
            pass


def main():
    port = int(os.environ.get("TINYASR_PORT", "28300"))
    quiet = os.environ.get("TINYASR_QUIET", "0") == "1"
    srv = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    srv.quiet = quiet
    srv.daemon_threads = True
    if not quiet:
        sys.stderr.write(f"[tinyasr-serve] listening on 127.0.0.1:{port}\n")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
