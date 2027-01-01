# tinyasr — local speech recognition on the phone (Ubuntu chroot under Termux, aarch64)

A self-contained, working setup of Telegram's **tinyasr** speech recognition running entirely
on the phone. **Start with `ANDROID.md`** for everyday usage (live dictation page, file
transcription, drop folder). This file documents what is installed and how it was built.

## What is installed and where

| Path | What it is |
|---|---|
| `/root/tinyasr/native/tinyasr-cli` | **Native build** of tinyasr (from source, aarch64 Linux, C API) — file transcription |
| `/root/tinyasr/native/tinyasr-stream` | Native streaming worker — used for live dictation sessions |
| `/root/tinyasr/native/libtinyasr.a` | The built static library (C API) |
| `/root/tinyasr/native/cli.c`, `stream_cli.c` | Sources of the two small C frontends |
| `/root/tinyasr-src/` | Git clone of the repo + build output (`target/release`) |
| `/root/tinyasr/tinyasr-serve.py` | HTTP service on `127.0.0.1:28300` (serves the web page, file + live transcription) |
| `/root/tinyasr/web.html` | The live dictation web page served at `http://127.0.0.1:28300/` |
| `/root/tinyasr/en-ru-uk.tzf` | **Model**: English + Russian + Ukrainian (uncompressed, ~38 MB) |
| `/root/tinyasr/silero_vad.onnx` | Silero VAD (voice activity detection, required) |
| `/root/tinyasr/tinypar.tpar` | Paragraph/line-break formatter (optional) |
| `/root/tinyasr/tinylid.bin` | Spoken language ID for `auto` mode (optional) |
| `/root/tinyasr/tinyasr.h`, `tinylid.h` | Original C API headers (reference) |
| `/root/tinyasr/run.c`, `stream.c` | Sources of the earlier wasm runners (fallback only) |
| `/root/tinyasr/tinyasr.wasm` | Prebuilt wasm engine (fallback if the native binary is missing) |
| `/root/tinyasr/wasmtime-lib/`, `wasmtime-include/` | wasmtime v52 headers + static lib (only needed to rebuild the wasm runners) |
| `/root/bin/wasmtime` | wasmtime CLI binary (optional tool) |
| `/usr/local/bin/tinyasr` | Chroot CLI wrapper (accepts phone paths via `adb pull`, can also serve/watch) |
| `/root/tinyasr/tinyasr-termux.sh` | Termux-side `tinyasr` command (copied to Termux `~/.local/bin/tinyasr`) |
| `/root/tinyasr/dropwatch.sh` | Drop-folder watcher (polls a phone folder through adb) |
| `/root/tinyasr/sample_en.wav`, `sample_ru.wav` | Test clips |
| `~/.bashrc` (chroot) | Starts the tinyasr service automatically on shell login |
| `/storage/emulated/0/Download/TinyASR/` | Phone drop folder (shared storage) |

The earlier wasm `run`/`stream` binaries were deleted to save space (disk was ~97 % full);
the native binaries are the default and faster.

## Native build (from source) — current default

```bash
# source only (the repo is ~2 GB because of models; use a blobless sparse clone)
git clone --filter=blob:none --no-checkout --depth 1 https://github.com/dkaraush/tinyasr.git /root/tinyasr-src
cd /root/tinyasr-src
git sparse-checkout init --cone && git sparse-checkout set src include web
git read-tree -m -u HEAD
cargo build --release --features c-api      # ~53 s on this phone, zero deps
# target/release/libtinyasr.a  (C API static library, 28 MB)

# small C frontends linking the library (sources are in /root/tinyasr/native/)
gcc -O2 -I include /root/tinyasr/native/cli.c        -o /root/tinyasr/native/tinyasr-cli    target/release/libtinyasr.a -lm -lpthread -ldl
gcc -O2 -I include /root/tinyasr/native/stream_cli.c -o /root/tinyasr/native/tinyasr-stream target/release/libtinyasr.a -lm -lpthread -ldl
```

Measured on this phone: **~6–7× realtime** for file transcription on one thread (the wasm
build was ~3×), and live streaming commits sentences while you speak.

`tinyasr-serve.py` uses `native/tinyasr-cli` and `native/tinyasr-stream` automatically and
falls back to the wasm `run`/`stream` binaries only if the native ones are missing.

## Model + support files (already downloaded)

```bash
B=https://huggingface.co/TelegramMessenger/TinyASR/resolve/main/models
for f in en-ru-uk.tzf.gz silero_vad.onnx.gz tinypar.tpar.gz tinylid.bin.gz; do
  curl -sL "$B/$f" -o "$f"
  gzip -dc "$f" > "${f%.gz}"
  rm "$f"
done
```

To add another language pack, download `models/<name>.tzf.gz` from the same base URL and
decompress it next to `en-ru-uk.tzf`. The service reads the model name from the `MODEL`
constant in `tinyasr-serve.py`; languages are the `LANGS` list. Available packs include
`fr-de.tzf.gz`, `pl-cs-sk.tzf.gz`, `en-es-it-pt.tzf.gz`, `nl-sv-no-da-is-af.tzf.gz`,
`zh.tzf.gz`, `ja.tzf.gz`, and others.

## Initial install (prebuilt wasm, kept as fallback)

```bash
mkdir -p /root/tinyasr && cd /root/tinyasr

# 1. Prebuilt engine (web/WASM build, SIMD + relaxed-SIMD) and headers
curl -sL https://raw.githubusercontent.com/dkaraush/tinyasr/main/web/tinyasr-relaxed.wasm -o tinyasr.wasm
curl -sL https://raw.githubusercontent.com/dkaraush/tinyasr/main/include/tinyasr.h -o tinyasr.h
curl -sL https://raw.githubusercontent.com/dkaraush/tinyasr/main/include/tinylid.h -o tinylid.h

# 2. Model + support files (see above)

# 3. wasmtime runtime (aarch64 Linux) — CLI + C API
V=v52.0.1
curl -sL https://github.com/bytecodealliance/wasmtime/releases/download/$V/wasmtime-$V-aarch64-linux.tar.xz | tar xJ
cp wasmtime-$V-aarch64-linux/wasmtime /root/bin/wasmtime
curl -sL https://github.com/bytecodealliance/wasmtime/releases/download/$V/wasmtime-$V-aarch64-linux-c-api.tar.xz | tar xJ
cp -r wasmtime-$V-aarch64-linux-c-api/include wasmtime-include
mkdir -p wasmtime-lib && cp wasmtime-$V-aarch64-linux-c-api/lib/libwasmtime.a wasmtime-lib/

# 4. Build the wasm runners (optional fallback)
gcc -O2 -I wasmtime-include run.c -o run wasmtime-lib/libwasmtime.a -lm -lpthread -ldl
gcc -O2 -I wasmtime-include stream.c -o stream wasmtime-lib/libwasmtime.a -lm -lpthread -ldl
```

## Running the pieces by hand (inside the chroot)

```bash
# HTTP service (normally auto-started by ~/.bashrc; see ANDROID.md)
cd /root/tinyasr && setsid nohup python3 tinyasr-serve.py >/tmp/tinyasr-serve.log 2>&1 </dev/null &

# One file, native CLI (needs 16 kHz mono s16 WAV)
ffmpeg -y -i input.mp3 -ar 16000 -ac 1 -sample_fmt s16 /tmp/in.wav
native/tinyasr-cli en-ru-uk.tzf silero_vad.onnx tinylid.bin auto /tmp/in.wav

# Or use the wrapper, which does the ffmpeg conversion and supports any format:
tinyasr -l auto input.mp3
```

Streaming worker protocol (used by the service; not normally run by hand): argv
`tinyasr-stream <model> <vad> <para> <lang>`; stderr prints `ready`, then stdin takes
`[u32 LE byte-len][float32 LE mono 16 kHz PCM]` frames (len 0 = finish); stdout emits one
JSON array of events per frame: `partial` (`open`/`tail` in-progress words), `commit`
(final words), `replace` (paragraph-formatted text, at finish), `eou` (end-of-turn score).

## Verified results

- English clip: transcribed exactly; auto LID detected `en`.
- Russian clip: transcribed exactly; auto LID detected `ru`.
- Native speed on this device: ~6–7× realtime single-threaded.
- Live page: mic audio resampled to 16 kHz → streamed over HTTP → sentences commit while
  speaking.

## Test clips (optional)

```bash
edge-tts --voice en-US-AriaNeural --text "Hello, this is a test." --write-media t.mp3
ffmpeg -y -i t.mp3 -ar 16000 -ac 1 -sample_fmt s16 t.wav
```
