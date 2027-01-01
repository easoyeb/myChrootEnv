# tinyasr on this phone — what exists, what you actually need, and why `/root/tinyasr` exists

This file answers three questions:

1. What do I actually need to use the model?
2. What does the official GitHub repo offer, and what does our local setup add?
3. Why does `/root/tinyasr` exist if the official repo is on GitHub?

---

## 1. What you actually need to use the model

The model itself is just data. To turn it into working speech recognition you need four things:

| Need | What supplies it |
|---|---|
| The **engine** (code that runs the model) | Official repo → `cargo build --release --features c-api` → `libtinyasr.a` (or the prebuilt `web/*.wasm` for a browser) |
| The **model file** | HuggingFace `TelegramMessenger/TinyASR` → `en-ru-uk.tzf` (~38 MB) |
| The **support files** | `silero_vad.onnx` (VAD, required), `tinypar.tpar` (paragraphs, optional), `tinylid.bin` (language ID for `auto`, optional) |
| A **frontend** that loads the engine + model and gives you input/output | **This is the part the repo does not give you.** We wrote it. |

So the minimum to recognize a file is:

```text
libtinyasr.a  +  tinyasr-cli (our C frontend)  +  en-ru-uk.tzf  +  silero_vad.onnx  [+ tinylid.bin]
```

Everything else in `/root/tinyasr` (HTTP service, web page, wrappers, watcher, docs) is
convenience on top of that.

### Why a frontend was needed

The repo builds a **library**, not a program. There is no `tinyasr` executable in the repo.
With `--features c-api` you get `include/tinyasr.h` + `libtinyasr.a` and must write the
~50–100 lines of C that call `tinyasr_load_file()` and feed it audio. The repo's web demo
(`web/index.html` + `web/tinyasr.wasm`) is a browser app, not a CLI. So we wrote:

- `native/cli.c` → `native/tinyasr-cli` — file transcription (TinyLID auto language, TinyPAR formatting).
- `native/stream_cli.c` → `native/tinyasr-stream` — stdin/stdout streaming worker for live dictation.
- `tinyasr-serve.py` — HTTP service that exposes both over `127.0.0.1:28300`.
- `web.html` — browser page (mic → text) served by that service.

---

## 2. Official repo vs. our local setup

### Official: `github.com/dkaraush/tinyasr` (cloned at `/root/tinyasr-src`)

| Offers | Notes |
|---|---|
| Rust library source (`src/`, ~20 files) | Zipformer model, fbank, VAD, TinyPAR, TinyLID, SIMD kernels, session/streaming code |
| `cargo build --release --features c-api` | Builds `target/release/libtinyasr.a` + headers in `include/` |
| C headers `include/tinyasr.h`, `include/tinylid.h` | The C API you link against |
| Prebuilt browser engine `web/*.wasm` + demo `web/index.html` | Wasm build of the same engine; runs in a browser |
| README with benchmarks, 75-language model table, license | Documentation only |
| `models/` folder mentioned in README | **Not** in the repo; models live on HuggingFace |

What the repo does **not** give you:

- No CLI / executable (neither native nor wasm).
- No HTTP server.
- No Android / Termux / chroot integration.
- No ffmpeg input conversion.
- No model files (they are downloaded separately from HuggingFace).

Note: the full repo is ~2 GB because of model files in git history; the clone here is a
blobless sparse clone of `src include web` only (takes ~7 MB of source, 40 MB after build).

### Ours: `/root/tinyasr`

| Added piece | What it does | Size / lines |
|---|---|---|
| `native/tinyasr-cli` | File transcription from the command line, outputs JSON word events | 97 lines C |
| `native/tinyasr-stream` | Streaming worker (per 100 ms chunk → partial/commit/eou events) | 51 lines C |
| `native/libtinyasr.a` | The official library, built from source on this phone (a copy of `/root/tinyasr-src/target/release/libtinyasr.a`) | 28 MB static lib |
| `en-ru-uk.tzf`, `silero_vad.onnx`, `tinypar.tpar`, `tinylid.bin` | Model + support files fetched from HuggingFace | ~45 MB |
| `tinyasr-serve.py` | HTTP service on `127.0.0.1:28300`: file `/transcribe`, live `/session/*`, `/health` | 349 lines Python |
| `web.html` | Live dictation page at `http://127.0.0.1:28300/` (mic → resample 16 kHz → text) | 340 lines |
| `/usr/local/bin/tinyasr` | Chroot CLI wrapper: handles any ffmpeg format, phone paths via `adb pull`, `-c` clipboard, `-n` notify | bash |
| `dropwatch.sh` | Watches a phone folder through adb and transcribes new audio | bash |
| `tinyasr-termux.sh` | (Unused now — was the Termux-side command; safe to delete) | bash |
| `run.c`, `stream.c`, `tinyasr.wasm`, `wasmtime-lib/` | Earlier wasm-based runners, kept only as fallback | — |
| `sample_en.wav`, `sample_ru.wav` | Test clips | — |
| `README.md`, `ANDROID.md`, `WHAT_AND_WHY.md` | Docs | — |

The source of the two C frontends was also copied into the repo clone
(`/root/tinyasr-src/cli.c`, `stream_cli.c`) and the build products are in
`/root/tinyasr-src/target/release/`.

### Summary of the difference

- **Official repo** = the engine (library + wasm + headers) and docs. You cannot "run" the
  model from it without writing your own program.
- **Ours** = engine built on this phone, model files downloaded, and a thin application
  layer: CLI, streaming worker, HTTP service, web dictation page, chroot wrapper, watcher.

---

## 3. Why `/root/tinyasr` exists

`/root/tinyasr` is the **application directory** — the things that are not in GitHub:

1. **Build outputs and data that shouldn't live in a git repo**
   - `native/libtinyasr.a` + compiled binaries (built from `/root/tinyasr-src`).
   - `en-ru-uk.tzf`, `silero_vad.onnx`, `tinypar.tpar`, `tinylid.bin` (downloaded from
     HuggingFace; 45 MB of binaries).
   - wasm fallback files.
2. **The frontends we wrote** (CLI, streaming worker, HTTP service, web page, wrappers,
   watcher) — the glue between the engine and how you use it on the phone.
3. **A stable location on `PATH`-adjacent paths**: `/usr/local/bin/tinyasr` calls into it,
   the service is started from it, and the docs live here.
4. **Separation of concerns**: `/root/tinyasr-src` is the upstream clone (can be updated with
   `git pull` / rebuilt); `/root/tinyasr` is the deploy directory (you don't touch it when
   updating the source).

In short: GitHub has the engine; `/root/tinyasr` has the program that runs it, the model
data, and the phone-specific glue.

---

## 4. What is essential vs. optional (what to delete if you want less)

Essential to transcribe a file from the chroot:

```text
/root/tinyasr-src/target/release/libtinyasr.a   (or copy into native/)
/root/tinyasr/native/cli.c → native/tinyasr-cli
/root/tinyasr/en-ru-uk.tzf
/root/tinyasr/silero_vad.onnx
```

Needed for the live web page / HTTP service:

```text
/root/tinyasr/native/tinyasr-stream
/root/tinyasr/tinyasr-serve.py
/root/tinyasr/web.html
```

Optional / convenience only:

```text
/usr/local/bin/tinyasr         (chroot wrapper)
/root/tinyasr/run.c, stream.c, tinyasr.wasm, wasmtime-lib/, wasmtime-include/   (wasm fallback)
/root/tinyasr/tinyasr-termux.sh   (unused Termux script)
/root/tinyasr/dropwatch.sh      (drop-folder watcher)
/root/tinyasr/sample_*.wav      (test clips)
```

To use the official repo alone (without `/root/tinyasr` at all) you would have to write
your own C or Rust program against `include/tinyasr.h` and pass the model files yourself —
which is exactly what `native/cli.c` + the rest of `/root/tinyasr` already do for you.
