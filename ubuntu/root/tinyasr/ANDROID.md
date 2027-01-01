# Using tinyasr from Android (Termux + Ubuntu chroot)

Everything runs on the phone itself. There are four ways to use it:

1. **Live dictation web page** — open `http://127.0.0.1:28300/` in Chrome, press Start, speak, text appears as you talk.
2. **Transcribe a file from Termux** — `tinyasr /sdcard/Download/voice.m4a`.
3. **Transcribe from inside Ubuntu** — `tinyasr /storage/emulated/0/.../voice.m4a`.
4. **Drop folder** — put an audio file in `Download/TinyASR/`; transcript arrives as a notification.

```
  Android phone (Chrome / Termux)
    │  browser: getUserMedia mic → http://127.0.0.1:28300/session/*
    │  Termux:  tinyasr file  → POST http://127.0.0.1:28300/transcribe
    ▼
  Ubuntu chroot
    │  tinyasr-serve.py  ──►  native/tinyasr-stream (live)  /  native/tinyasr-cli (files)
    ▼
  text  ──►  browser page / clipboard / notification / file
```

## What was installed

| Path | Purpose |
|---|---|
| `/root/tinyasr/tinyasr-serve.py` | HTTP service on `127.0.0.1:28300` |
| `/root/tinyasr/web.html` | Live dictation page served at `GET /` |
| `/root/tinyasr/native/tinyasr-cli` | Native build for file transcription |
| `/root/tinyasr/native/tinyasr-stream` | Native worker for live streaming sessions |
| `/root/tinyasr/tinyasr-termux.sh` | Termux-side `tinyasr` command (copy to Termux `~/.local/bin/tinyasr`) |
| `/usr/local/bin/tinyasr` | Chroot CLI: `tinyasr [-l lang] [-c] [-n] [-j] [-o FILE] file...` |
| `/root/tinyasr/dropwatch.sh` | Drop-folder watcher (adb polling of a phone folder) |
| `~/.bashrc` (chroot) | Starts the service automatically when a shell logs in |
| shared storage `Download/TinyASR/` | Drop folder for auto-transcription; also holds `tinyasr-termux.sh` |

---

## 0) Starting the phone side

Open **Termux** and run:

```bash
startlinux
```

This boots Ubuntu + SSH. The tinyasr service starts automatically from the chroot `~/.bashrc`
(the first login shell inside Ubuntu triggers it) and listens on `127.0.0.1:28300`.

If the service is not running (or to start it by hand), from Termux:

```bash
ssh -p 2222 root@localhost 'cd /root/tinyasr && setsid nohup python3 tinyasr-serve.py >/tmp/tinyasr-serve.log 2>&1 </dev/null &'
```

Check it:

```bash
curl -s http://127.0.0.1:28300/health
# {"ok": true, "langs": ["en","ru","uk"], "model": "en-ru-uk.tzf"}
```

Logs: `/tmp/tinyasr-serve.log` (inside the chroot).

To **stop** it:

```bash
ssh -p 2222 root@localhost 'for p in $(pgrep -f "python3 tinyasr-serve"); do kill $p; done'
```

(Do not run `pkill -f tinyasr-serve` inside the same command that matches itself — it can
kill your own shell. Killing by PID as above is safe.)

Note: there is no systemd in the chroot, so nothing restarts the service on its own if it
is killed; the `.bashrc` snippet only starts it when a new interactive shell logs in.

---

## 1) Live dictation in Chrome (mic → text as you speak)

With the service running:

1. In Chrome on the phone, open **`http://127.0.0.1:28300/`**
   (or from Termux: `am start -a android.intent.action.VIEW -d http://127.0.0.1:28300/ com.android.chrome`).
2. Pick the language (English / Русский / Українська).
3. Tap **Start**. Allow microphone access if Chrome asks (first time only).
4. Speak. Committed words appear in white/normal colour; the sentence still being
   recognised appears in blue.
5. Tap **Stop**. The last partial sentence is finalised and the model is released.
6. **Copy** puts the text on the Android clipboard (the page also works as an editable text
   box — tap the text to fix words before copying). **Clear** empties the text area.

Notes:
- `127.0.0.1` counts as a secure context in Chrome, so the microphone works over plain HTTP.
- The first Start takes a few seconds while the stream worker loads the model.
- Audio never leaves the phone: the page captures the mic at the device's native sample
  rate (usually 48 kHz), resamples to 16 kHz mono float in the page, and POSTs 100 ms chunks
  to the local service.
- If the page was opened before the service restarted, just reload it.

---

## 2) One-time setup in Termux (the `tinyasr` command)

Do this once in Termux. (Out of necessity — the chroot cannot write Termux's app data.)

```bash
mkdir -p ~/.local/bin
cp /storage/emulated/0/Download/TinyASR/tinyasr-termux.sh ~/.local/bin/tinyasr
chmod +x ~/.local/bin/tinyasr
```

`curl` in Termux: `pkg install curl` (already present if you use startlinux/TSH).
Clipboard / notifications / share need the Termux:API app and `pkg install termux-api`.

Optionally, so the service is started by `startlinux` itself, add inside the `tsu` heredoc
in `~/.local/bin/startlinux`:

```sh
if [ -f /root/tinyasr/tinyasr-serve.py ] && ! pgrep -f tinyasr-serve.py >/dev/null; then
  ssh -p 2222 root@localhost 'cd /root/tinyasr && setsid nohup python3 tinyasr-serve.py >/tmp/tinyasr-serve.log 2>&1 </dev/null &'
fi
```

(Or rely on the chroot `.bashrc` block, which already does this on login.)

---

## 3) Transcribe a file from Termux

```bash
tinyasr /sdcard/Download/voice.m4a          # auto language, prints text, copies to clipboard, notifies
tinyasr -l ru /sdcard/Music/meeting.ogg     # force Russian
tinyasr -l en -j recording.wav              # raw JSON with word timestamps
tinyasr -o notes.txt /sdcard/Download/a.mp3 # also append transcript to notes.txt
tinyasr -s /sdcard/Download/a.mp3           # also open Android share sheet
cat audio.opus | tinyasr -                  # audio bytes on stdin
```

Options: `-l en|ru|uk|auto` (default `auto`), `-c` copy to clipboard (default on), `-n`
notify (default on), `-j` raw JSON, `-o FILE` append text, `-s` share, `-h` help.

Any format ffmpeg can read works: wav, mp3, m4a/aac, ogg/opus, flac, mp4/mkv/webm video, etc.
The service converts to 16 kHz mono WAV internally.

---

## 4) Transcribe from inside Ubuntu (chroot terminal or SSH)

`tinyasr` also works there, and **accepts phone paths** (`/sdcard/...`,
`/storage/emulated/0/...`) by pulling them through `adb` automatically:

```bash
tinyasr /storage/emulated/0/Download/TinyASR/voice_ru.wav
tinyasr -l en -n -c -o out.txt ./local.wav
cat audio.wav | tinyasr -
```

Options: `-l lang`, `-c` clipboard, `-n` notify, `-j` JSON, `-o FILE`, `-w DIR` watch a
directory, `--serve` start the HTTP service if it is not running. Phone paths
(`/sdcard/...`, `/storage/emulated/0/...`) are pulled with `adb pull` into a temp file
before being sent to the service. The wrapper is `/usr/local/bin/tinyasr`.

---

## 5) Drop-folder workflow (no terminal)

Any audio/video you drop into `Download/TinyASR/` on the phone gets transcribed, the text
arrives as a notification and lands in the clipboard, and the file is removed from the
phone after success. Start the watcher once in the chroot (tmux/nohup):

```bash
nohup /root/tinyasr/dropwatch.sh >/tmp/tinyasr-drop.log 2>&1 &
```

How it works: it lists `/sdcard/Download/TinyASR` through `adb`, calls `tinyasr` (which pulls
the file with `adb pull`), deletes the file from the phone after success, and notifies you.
Different folder / language: `TINYASR_DROP=/sdcard/MyFolder TINYASR_DROP_LANG=ru /root/tinyasr/dropwatch.sh`.
Log: `/tmp/tinyasr-drop.log`.

---

## 6) Service reference (HTTP API)

Base: `http://127.0.0.1:28300`

| Method & path | Body | Returns |
|---|---|---|
| `GET /` | — | live dictation web page (`web.html`) |
| `GET /health` | — | `{"ok":true,"langs":["en","ru","uk"],"model":"en-ru-uk.tzf"}` |
| `GET /langs` | — | `{"langs":[...]}` |
| `POST /transcribe?lang=auto` | audio file bytes | `{"ok":true,"lang":"en","text":"...","segments":[...],"words":[...]}` |
| `POST /notify` | text | show a phone notification |
| `POST /session?lang=en` | empty | `{"ok":true,"id":"...","lang":"en"}` — starts a live worker |
| `POST /session/<id>/audio` | float32 LE mono 16 kHz PCM | `{"ok":true,"events":[...]}` |
| `POST /session/finish?id=<id>` | empty | `{"ok":true,"events":[...]}` — final events, ends the session |
| `POST /session/close?id=<id>` | empty | `{"ok":true}` — abort a session |

`/transcribe` query params: `lang` (`en|ru|uk|auto`, default `auto`), `clip=1` copy to
clipboard, `notify=1` notification (default on), `quiet=1`, `text=1`, `words=1`.

```bash
curl -s -X POST --data-binary @voice.wav \
  'http://127.0.0.1:28300/transcribe?lang=auto&clip=1&notify=1'
```

Session event types: `partial` (`open`/`tail` = in-progress words), `commit` (`words` =
finalised words), `replace` (paragraph-formatted words at finish), `eou` (end-of-turn score).

CORS: the service answers `OPTIONS` and allows any origin (it is bound to `127.0.0.1` only).

---

## 7) Limits / notes

- **Offline / local only**: the service binds `127.0.0.1`; nothing is sent to the internet.
- **Performance**: ~6–7× realtime for files on one CPU thread (a 1-minute clip ≈ 10 s);
  live dictation commits sentences with ~1–2 s latency.
- **Model**: `en-ru-uk` (English, Russian, Ukrainian). See `README.md` for adding packs.
- **Phone paths from the chroot**: the chroot cannot see `/sdcard` directly; Termux sends
  bytes over localhost, and the chroot CLI pulls phone paths with `adb`.
- **Termux script**: the chroot cannot write Termux app data, so the one-time
  `cp .../tinyasr-termux.sh ~/.local/bin/tinyasr` must be run in Termux once.
- **Auto-start**: no systemd; `.bashrc` starts the service on login. After the service is
  killed, run the manual start command from section 0.
- **Backup repo**: `/root/Projects/myChrootEnv` holds copies of the scripts,
  `.bashrc` block, and docs (sync `tinyasr-serve.py`, `README.md`, `ANDROID.md` there if you
  change them).
