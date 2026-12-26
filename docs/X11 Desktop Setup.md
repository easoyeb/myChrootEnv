# Xfce Desktop in the Ubuntu Sandbox via Termux:X11

> How the Ubuntu sandbox gets a graphical desktop on a phone that has no display
> of its own, using Termux:X11 as the X server — **without** putting the sandbox
> in unrestricted (`-b`) mode.
> Every fact below was checked live on 2026-11-21/22.

---

## 1. Why this is not the documented method

The `ubuntu-sandbox` docs say to run `termux-x11 :0 -ac`, then inside a `-b`
(unrestricted) sandbox:

```bash
mount --bind /host_root/data/data/com.termux/files/usr/tmp/.X11-unix /tmp/.X11-unix
export DISPLAY=:0
```

That works, but it requires `-b`, which maps the real `/sdcard` and `/host_root`
into the sandbox. On this phone the sandbox stays in **safe mode**, so that bind
mount is not available.

Two alternatives were tried. Only the second one works:

| Approach | Result |
| :-- | :-- |
| Unix socket, short name `DISPLAY=:0` | `unable to open display ":0"` |
| Unix socket, full path `DISPLAY=/data/data/com.termux/files/usr/tmp/.X11-unix/X0` | `unable to open display` (clients reject non-`:N` names) |
| **TCP, `DISPLAY=localhost:0` (or LAN IP)** | **works** |

## 2. Why the Unix socket fails

`/proc/net/unix` on this device shows the X server's socket under Termux's own
prefix, not under `/tmp`:

```
@/data/data/com.termux/files/usr/tmp/.X11-unix/X0
 /data/data/com.termux/files/usr/tmp/.X11-unix/X0
```

Inside the sandbox `/tmp/.X11-unix/` is empty and
`/data/data/com.termux/files/usr/tmp` does not exist — the sandbox rootfs has
its own `/tmp`, and Termux's private directory is not part of it. X clients only
accept `/tmp/.X11-unix/X<n>`, so `:0` has nothing to connect to.

Sharing the socket directory therefore requires either `-b` or a manual
`mount --bind` of a path the safe sandbox cannot see. TCP needs neither.

## 3. Why TCP is reachable

The sandbox shares the phone's network namespace. `ip -4 addr` inside the
sandbox shows the phone's own Wi-Fi address (`192.168.0.102`), so an X server
listening on TCP is reachable at that address from inside the sandbox.

Loopback status (re-checked 2026-12-26):

- `127.0.0.1:6000` and `localhost:0` **are** reachable from the Ubuntu chroot
  (`termux-x11` binds `0.0.0.0:6000` and `[::]:6000`; `xdpyinfo` succeeds with
  `DISPLAY=localhost:0`).
- Earlier testing on 2026-11-21/22 recorded `127.0.0.1:6000` failing; using
  static `localhost:0` avoids breakage when the phone changes networks.

## 4. Procedure

**Termux host** — start the X server with TCP enabled:

```bash
termux-x11 :0 -ac -listen tcp &
```

`-ac` disables X authentication; required because the sandbox has no
`~/.Xauthority` matching the host's cookie.

**Sandbox** (normal `ubuntu-sandbox enter`, no `-b`):

```bash
export DISPLAY="${DISPLAY:-localhost:0}"
xdpyinfo | head -3        # must print "name of display" and dimensions
dbus-run-session -- xfce4-session &
```

**Then** open the Termux:X11 app to see the desktop. On first run Xfce asks
"Use default config?" — accept it.

Keep `DISPLAY` set to static `localhost:0` rather than a Wi-Fi/LAN address so
changing networks does not break it. For the on-demand flow (`startlinux --x11`
and `xfce`), see Sections 7 and 8.

## 5. Facts checked

| Claim | Evidence |
| :-- | :-- |
| Xfce 4.18 installed in sandbox | `xfce4` meta-package, `/usr/share/xsessions/xfce.desktop` |
| Nothing running before this | no `xfce4-session`/`xfwm4` procs; `DISPLAY` unset |
| `dbus-x11` present | `dbus-run-session` exists; `xfce4-session` starts under it |
| Server listens on all of `192.168.0.102:0` | `xdpyinfo` → `720x1488 pixels` |
| termux-x11 needs `-listen tcp` | default start has no TCP listener (port 6000 closed) |

## 6. Known snags

- **`server already running` on restart.** Starting a second `termux-x11 :0`
  while the first still lives prints a wall of `_XSERVTransSocketINETCreateListener`
  / `Xserver ... still allocated` text. Harmless. Kill the old one first:
  `pkill -f termux-x11`, wait a second, then start.
- **`Fatal server error: Cannot establish any listening sockets`.** Same cause —
  an existing server owns `:0`. One server per display number.
- **`-h` is not a help flag.** `termux-x11 -h` prints the full Xorg option list
  and then exits with `Unrecognized option: -h`. Use `-help` instead. The output
  includes `-listen string` and `-nolisten string`, which is how the TCP option
  is discoverable.
- **Closing the Termux session stops the desktop.** The X server is a child of
  that shell; run it in the background and keep the session (or tmux) alive.
- **Rendering is CPU-only** (`llvmpipe`) — fine for editors and terminals, slow
  for anything GPU-heavy. The app also renders at the phone's native
  `720x1488`.
- **Everything runs as root.** The Xfce session is the sandbox's root user, so
  GUI apps inherit root. Acceptable in a throwaway sandbox, not for daily use.
- **Unauthenticated listener on all interfaces.** With `-ac -listen tcp`,
  `termux-x11` binds `0.0.0.0:6000` and `[::]:6000` without X authentication,
  so other reachable devices on the same network could connect to port 6000.
- **Clipboard bridges are unrelated.** The existing 28282/28283/28284 socat
  bridges are plain TCP on loopback and keep working; X11 clipboard integration
  is separate and is not provided by this setup.

## 7. Quick reference

```bash
# Termux (plain startlinux skips X11 and leaves port 6000 closed)
startlinux --x11

# Ubuntu (tmux pane: logs print in this shell; Ctrl+C to stop)
xfce
```

Then open the **Termux:X11** app on Android. (Manual commands without the
helpers are in Section 4.)

## 8. On-demand start with `startlinux --x11` and `/root/.bashrc`

As of 2026-12-26, live `~/.local/bin/startlinux` on Termux (mirrored at
`termux/home/.local/bin/startlinux`) leaves Termux:X11 off by default so port
6000 stays closed. Pass `--x11` to start Termux:X11 with TCP enabled before
`ssh -p 2222 root@localhost` (`-h`/`--help` prints usage; unknown flags exit
with status `2`):

```bash
# Start Termux:X11 with TCP enabled only when requested via --x11
if [ "$start_x11" -eq 1 ]; then
    if ! pgrep -f 'termux-x11.*:0|com\.termux\.x11.*:0' >/dev/null; then
        if command -v termux-x11 >/dev/null 2>&1; then
            echo "Starting Termux:X11 on :0 (TCP enabled)..."
            termux-x11 :0 -ac -listen tcp </dev/null >/dev/null 2>&1 &
        else
            echo "termux-x11 not installed; skipping X server (pkg install x11-repo termux-x11-nightly)"
        fi
    elif command -v nc >/dev/null 2>&1 && ! nc -z 127.0.0.1 6000 >/dev/null 2>&1; then
        echo "Warning: Termux:X11 :0 is running, but TCP port 6000 is not open."
    fi
fi
```

### Why each part is there

| Part | Reason |
| :-- | :-- |
| `--x11` | Opt-in flag; plain `startlinux` skips Termux:X11 so unauthenticated port 6000 stays closed when no desktop is needed. |
| `pgrep -f 'termux-x11.*:0\|com\.termux\.x11.*:0'` | `termux-x11` execs `app_process` with `--nice-name="termux-x11 com.termux.x11 :0 -ac -listen tcp"`, so `pgrep -f "termux-x11 :0"` fails to match and spawns duplicates. |
| `command -v termux-x11` | Termux:X11 lives in `x11-repo`; warns cleanly if missing. |
| `-ac` | No X cookie exists inside the sandbox, so access control must be off. |
| `-listen tcp` | Enables TCP port 6000. Without it port 6000 stays closed. |
| `</dev/null >/dev/null 2>&1 &` | Detaches stdin and keeps Xorg startup logs from cluttering `startlinux`. |
| `nc -z 127.0.0.1 6000` warning | Flags an existing `:0` server that was started without TCP. |

### Inside Ubuntu (`/root/.bashrc`)

`startlinux` ends in an SSH session, so `/root/.bashrc` (mirrored at
`ubuntu/root/.bashrc`) sets `DISPLAY` right before the `tmux` auto-attach:

```bash
# Default Termux:X11 display over TCP on localhost
export DISPLAY="${DISPLAY:-localhost:0}"
```

New shells and tmux panes pick up `DISPLAY=localhost:0` automatically; panes
already open before adding this line need `source ~/.bashrc` once (or a new
pane).

### One-word launcher (`/root/bin/xfce`)

`/root/bin/xfce` (mirrored at `ubuntu/root/bin/xfce`) runs Xfce in the
foreground so its logs stay visible in your tmux pane:

```bash
xfce
```

It defaults `DISPLAY` to `localhost:0`, exits with an error if `xfce4-session`
is already running or `timeout 3 xdpyinfo` cannot reach `$DISPLAY`, and runs
`exec dbus-run-session -- xfce4-session` (`Ctrl+C` stops it). Open the
**Termux:X11** app to view the desktop.

### Keeping backups in sync

Per `termux/README.md`, refresh `termux/home/.local/bin/startlinux` wholesale
from live `~/.local/bin/startlinux` and verify with `cmp` or `sha256sum`.
