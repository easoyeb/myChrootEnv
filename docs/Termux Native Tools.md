# Running trex-guard and clip/clipg Natively in Termux

This guide records, step by step, how the Ubuntu-chroot tools were made
available directly inside Termux (no chroot): `clip`/`clipg` wrappers and a
native Android/ARM64 build of trex-guard (`tgr`, `tgw`, `tcx`, `tg`).

It also documents how the work was done from the **Ubuntu chroot** side with
`adb`, because Termux's shell is not reachable from a chroot session.

---

## 1. How the chroot sees Termux (and what it can't)

| Path | In the chroot | From `adb shell` (uid shell, uid 2000) | From `run-as com.termux` |
| --- | --- | --- | --- |
| `/data/data/com.termux/files/home` | readable (mount) | **Permission denied** | **rw** |
| `/data/user/0/com.termux` | readable (mount) | **Permission denied** | **rw** |
| `/storage/emulated/0/Download/...` | via adb only | readable, files land owned `u0_a175` | readable if mode allows |
| `/data/local/tmp` | no | **rw** (shell-owned staging) | readable (mode 0644 / `cat` works) |

Key facts learned:

- Termux's home on the adb side is `/data/data/com.termux/files/home`
  (symlinked as `/data/user/0/com.termux/files/home`), but `adb shell` (uid
  `shell`) gets `Permission denied`. The app's data dir is not shell-readable.
- Termux is debuggable, so `adb shell run-as com.termux <cmd>` works and runs as
  `u0_a398` (uid 10398) inside Termux's SELinux domain. This is the way to
  read/write Termux's files from the chroot side.
- Files pushed with `adb push` land owned by `u0_a175` (media) in
  `/storage/emulated/0/Download` and were **not readable by Termux**
  (`Permission denied`), because the file modes were `0660 u0_a175:media_rw`
  and the parent dir was not traversable as expected. Writing through `run-as`
  (`cat > files/home/...`) is the reliable path and also sets the owner right.
- Do **not** rely on `~/.config` from `run-as`: `run-as` sets `HOME` to
  `/data/user/0/com.termux`, while a normal Termux login shell has
  `HOME=/data/data/com.termux/files/home` (a symlink to the same directory, but
  the path prefix differs). Write to the `files/home/...` form or test with an
  explicit `HOME=`.
- `adb shell` output has CR — strip with `tr -d '\r'`.
- Never `printf ... | clip` in the chroot after placing a block on the
  clipboard: it overwrites the block (it happened once in this session).

---

## 2. Termux: `clip` and `clipg` in `~/.local/bin`

Inside the chroot, `clip` and `clipg` talk to the Termux socat bridges
(`/usr/local/bin/clip` → `/dev/tcp/127.0.0.1/28282`, `clipg` → `127.0.0.1/28284`).
In Termux itself those bridges are pointless — the real commands are
`termux-clipboard-set` / `termux-clipboard-get` (from `termux-api`). So we add
two short wrappers that match the chroot behaviour (stdin, or args):

### Option A — as done here, via `run-as` from the chroot (no paste needed)

```sh
# write the wrappers straight into Termux's ~/.local/bin
adb shell 'run-as com.termux sh -c "
  mkdir -p files/home/.local/bin
  cat > files/home/.local/bin/clip <<\"EOF\"
#!/data/data/com.termux/files/usr/bin/sh
# clip - copy stdin (or args) to the Android clipboard
if [ \"\$#\" -gt 0 ]; then
  printf \"%s\" \"\$*\" | termux-clipboard-set
else
  termux-clipboard-set
fi
EOF
  cat > files/home/.local/bin/clipg <<\"EOF\"
#!/data/data/com.termux/files/usr/bin/sh
# clipg - print the Android clipboard
exec termux-clipboard-get
EOF
  chmod 755 files/home/.local/bin/clip files/home/.local/bin/clipg
"'
```

`~/.local/bin` was already on `PATH` (see `termux/home/.bashrc`:
`export PATH="$HOME/.local/bin:$PATH"` — added by an earlier paste block; the
line is idempotent, check with `grep local/bin ~/.bashrc`).

### Option B — paste block in Termux (same effect)

```sh
set +H
mkdir -p ~/.local/bin
cat > ~/.local/bin/clip <<'EOF'
#!/data/data/com.termux/files/usr/bin/sh
if [ "$#" -gt 0 ]; then
  printf '%s' "$*" | termux-clipboard-set
else
  termux-clipboard-set
fi
EOF
cat > ~/.local/bin/clipg <<'EOF'
#!/data/data/com.termux/files/usr/bin/sh
exec termux-clipboard-get
EOF
chmod +x ~/.local/bin/clip ~/.local/bin/clipg
printf 'hello' | clip; echo "get=[$(clipg)]"; echo exit=$?
```

### Using it from the chroot

The chroot cannot execute Termux binaries (bionic linker vs glibc, no
`/system`), so from the chroot `clip`/`clipg` still go through the localhost
socat bridges on 28282/28284 (see [Clipboard Integration](./Clipboard%20Integration.md)):

```sh
cat > /tmp/opencode/setup.sh <<'EOF'
... block ...
EOF
clip < /tmp/opencode/setup.sh
```

Verify by reading back with `clipg`. Note: `clip` needs a running Termux
(`startlinux`) and an active `socat` listener; it returned empty once when the
listener was missing.

---

## 3. Building trex-guard for Termux (aarch64-linux-android)

`scripts/install.sh` only ships `linux-aarch64` (musl) and `linux-x86_64`
(musl). Musl binaries use the Linux dynamic loader paths and won't run under
Android bionic. The repo's `scripts/install.sh` even chooses `$PREFIX/bin` when
Termux's `$PREFIX` is detected, but the release asset for Android doesn't
exist, so a **native Android build** is the right answer.

Everything needed is already on this phone:

- rustc + `aarch64-linux-android` std target (rustup, preinstalled)
- NDK r27 at `/opt/android-sdk-custom/android-sdk/ndk/27.0.12077973`
- `aarch64-linux-android33-clang` (API 33 matches the phone's `ro.build.version.sdk`)

### 3.1 The `-lunwind` trap

The NDK sysroot has no `libunwind.a`, but rustc links the `aarch64-linux-android`
target with `-lunwind` (for backtraces). The standard library ships its own
`libunwind-<hash>.rlib` and `libpanic_unwind-<hash>.rlib`; exposing a copy as
`libunwind.a` in a directory on the linker path fixes the link. This does
**not** modify the toolchain — a copy is staged in `/tmp`.

```sh
# stage a libunwind.a for the linker
L=/tmp/opencode/rustlib-aarch64-android/lib/rustlib/aarch64-linux-android/lib
mkdir -p "$L"
cp ~/.rustup/toolchains/1.95.0-aarch64-unknown-linux-gnu/lib/rustlib/aarch64-linux-android/lib/libunwind-e0c9477388fed9d7.rlib "$L/libunwind.a"
```

Cargo config passed on the command line (no file written into the repo):

```sh
export CARGO_TARGET_DIR=/tmp/opencode/tg-android
export RUSTFLAGS="-L native=$L"
cargo build --release --workspace --target aarch64-linux-android \
  --config 'target.aarch64-linux-android.linker="/opt/android-sdk-custom/android-sdk/ndk/27.0.12077973/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android33-clang"'
```

Notes:

- `cargo` resolves `aarch64-unknown-linux-gnu` as the default toolchain here;
  `RUSTFLAGS` + `--config` are the only overrides.
- First attempt put `-L` into `RUSTFLAGS` with a symlink named `libunwind.rlib`;
  that failed because Cargo forwards only `-l` names it knows. The copy named
  `libunwind.a` **plus** `-L native=...` worked.
- Result: `tgr` (3.4 MB), `tgw` (0.96 MB), `tcx` (1.1 MB), ELF aarch64 PIE,
  linking only `libdl.so` and `libc.so` — both exist on Android.

No source changes were made to the repo.

### 3.2 Installing into Termux

Tried first via `/storage/emulated/0/Download` + paste block — failed with
`Permission denied` for Termux (files owned by `u0_a175`). Moved to the
reliable path: `adb push` to `/data/local/tmp`, then `run-as` copies them as
Termux's uid:

```sh
cd /tmp/opencode/tgpush                 # copies of the 3 binaries
adb push tgr /data/local/tmp/tgr
adb push tgw /data/local/tmp/tgw
adb push tcx /data/local/tmp/tcx
adb shell 'run-as com.termux sh -c "
  mkdir -p files/home/.local/bin
  for f in tgr tgw tcx; do
    cat /data/local/tmp/\$f > files/home/.local/bin/\$f
    chmod 755 files/home/.local/bin/\$f
  done
  ls -la files/home/.local/bin
"'
```

`tg` is a plain `/bin/sh` script (`scripts/tg` in trex-guard), copied the same way:

```sh
adb push /root/Projects/trex-guard/scripts/tg /data/local/tmp/tg
adb shell 'run-as com.termux sh -c "
  cat /data/local/tmp/tg > files/home/.local/bin/tg && chmod 755 files/home/.local/bin/tg"'
```

Verify from Termux (via `run-as`):

```sh
adb shell 'run-as com.termux sh -c "
  cd /data/data/com.termux/files/home
  ./.local/bin/tgr --version; ./.local/bin/tgw --version; ./.local/bin/tcx --version
"' | tr -d '\r'
# tgr version 0.4.0 / tgw version 0.4.0 / tcx 0.4.0
```

Final check that the guard actually works (run inside Termux, where `/tmp`
does not exist — use `$HOME`):

```sh
set +H
printf 'rm -rf /tmp/x\n' > "$HOME/block.txt"
"$HOME/.local/bin/tgr" --check "$HOME/block.txt"
code=$?
echo "check exit=$code (expect 1)"
rm -f "$HOME/block.txt"
# rule=rm -rf risk=danger / watch=rm / check exit=1
```

### 3.3 Config files (first-run defaults)

`tg new` failed with *no prompt template found*: the config dir did not exist
yet in Termux. Seed defaults from the trex-guard repo (never overwrite):

| Termux path (real) | Repo source |
| --- | --- |
| `~/.config/tcx/prompt.md` | `examples/prompt.md` |
| `~/.config/tcx/watch.ini` | `examples/watch.ini` |
| `~/.config/trex-guard/config.ini` | `examples/config.ini` |

```sh
cd /root/Projects/trex-guard
for f in prompt.md watch.ini config.ini; do adb push examples/$f /data/local/tmp/$f; done
adb shell 'run-as com.termux sh -c "
  mkdir -p files/home/.config/tcx files/home/.config/trex-guard /data/user/0/com.termux/.config/tcx /data/user/0/com.termux/.config/trex-guard
  cat /data/local/tmp/prompt.md > files/home/.config/tcx/prompt.md
  cat /data/local/tmp/watch.ini > files/home/.config/tcx/watch.ini
  cat /data/local/tmp/config.ini > files/home/.config/trex-guard/config.ini
"'
```

**Important — two `HOME` prefixes.** `tg` reads `$HOME/.config`, and a normal
Termux shell has `HOME=/data/data/com.termux/files/home`. But `run-as`-run
processes see `HOME=/data/user/0/com.termux`, which is the same directory
through a different path and did **not** resolve `prompt.md` reliably while
testing. Keep the files at both (they are the same inode via the symlink, but
creating them via `files/home/...` and also copying to `/data/user/0/...`
removed a stale-directory mismatch).

Also verified `tgw check-config` (it lazily creates `watch.ini` too):
`ok: mode=confirm cwd_mode=inherit`.

### 3.4 Using `tg`

```sh
tg new | clip        # start a session with the workflow prompt
tg resume | clip     # prompt + active session notes
tg session           # list/switch sessions
tgw check-config     # watchdog config check
tg                   # guarded shell — needs a real TTY and $SHELL set
```

- `tg` itself is a shell script that calls `tgr` (or `tcx` for fresh/resume).
- `tgr` starts `$SHELL` (default `/bin/bash`). In Termux there is no
  `/bin/bash`; make sure `SHELL=$PREFIX/bin/bash` (Termux sets this in a real
  login; when testing through `run-as` it was empty and `tgr` aborted with
  `tcgetattr: ENOTTY` only because there was no TTY).
- `tgw` / `tg paste` read the clipboard with `clipg` (`watch.ini`),
  which now exists in `~/.local/bin` (section 2).

---

## 4. What was doubled up / cleanup

- `~/.local/bin` in Termux now holds: `clip`, `clipg`, `tgr`, `tgw`, `tcx`,
  `tg`, plus the pre-existing `startlinux`, `termux-notify-server.sh`,
  `bashmarks.sh`.
- `/storage/emulated/0/Download/tgbin/` and
  `/storage/emulated/0/Download/{tgr,tgw,tcx}` were staged during the failed
  attempts and can be removed.
- `/data/local/tmp/{tgr,tgw,tcx,tg,prompt.md,watch.ini,config.ini}` are
  transient staging copies.
- The chroot's `/tmp/opencode/tg-android*`, `ndkwrap/`, `rustlib-aarch64-android/`
  are temp build files.
- Rust toolchain was **not** modified; `git status` in `trex-guard` is clean.

## 5. Repo backup of the Termux-side files

The new Termux-side files are mirrored into this repo:

| Backup path | Device path |
| --- | --- |
| `termux/home/.local/bin/clip` | `~/.local/bin/clip` |
| `termux/home/.local/bin/clipg` | `~/.local/bin/clipg` |
| `termux/home/.config/tcx/prompt.md` | `~/.config/tcx/prompt.md` |
| `termux/home/.config/tcx/watch.ini` | `~/.config/tcx/watch.ini` |
| `termux/home/.config/trex-guard/config.ini` | `~/.config/trex-guard/config.ini` |
| (not committed) `tgr`, `tgw`, `tcx`, `tg` | `~/.local/bin/...` |

The config files are byte-identical to `trex-guard/examples/`. The binaries
(`tgr`, `tgw`, `tcx`) are installed on the device but not committed here;
rebuild them per section 3, and copy `scripts/tg` from trex-guard for `tg`.
