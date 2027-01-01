#!/data/data/com.termux/files/usr/bin/bash
# tinyasr — transcribe an audio/video file from Termux (Android), using the
# TinyASR service running inside the Ubuntu chroot on 127.0.0.1:28300.
#
# Install (in Termux):
#   mkdir -p ~/.local/bin && cp .../tinyasr-termux.sh ~/.local/bin/tinyasr
#   chmod +x ~/.local/bin/tinyasr
#   # then from anywhere:  tinyasr /sdcard/Download/voice.m4a
#
# Options:
#   -l, --lang en|ru|uk|auto   language (default auto)
#   -c, --clip                 copy transcript to Android clipboard (default on)
#   -n, --notify               show notification (default on)
#   -j, --json                 print raw JSON (text + word timestamps)
#   -o, --out FILE             append transcript to FILE
#   -s, --share                open the transcript with Android share sheet
#   -h, --help
#
# Requires: curl (pkg install curl), termux-api for clipboard/notification/share.

PORT="${TINYASR_PORT:-28300}"
URL="http://127.0.0.1:$PORT"
lang="auto"; clip=1; ntfy=1; json=0; out=""; share=0; files=()

usage() { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0; }

while [ $# -gt 0 ]; do
  case "$1" in
    -l|--lang) lang="${2:-auto}"; shift 2 ;;
    -c|--clip) clip=1; shift ;;
    -n|--notify) ntfy=1; shift ;;
    -j|--json) json=1; shift ;;
    -o|--out) out="${2:-}"; shift 2 ;;
    -s|--share) share=1; shift ;;
    -h|--help) usage ;;
    --) shift; files+=("$@"); break ;;
    -*) echo "tinyasr: unknown option $1" >&2; exit 2 ;;
    *) files+=("$1"); shift ;;
  esac
done

health() { curl -fsS --max-time 3 "$URL/health" >/dev/null 2>&1; }

if ! health; then
  echo "tinyasr: service not reachable at $URL" >&2
  echo "Start it inside Ubuntu:  tinyasr --serve   (or: nohup python3 /root/tinyasr/tinyasr-serve.py &)" >&2
  echo "The Ubuntu chroot must be running (startlinux / ssh -p 2222 root@localhost)." >&2
  exit 1
fi

if [ ${#files[@]} -eq 0 ]; then
  echo "tinyasr: give a file path (or - to read audio from stdin)" >&2; exit 2
fi

with_stdin=0
[ "${files[0]}" = "-" ] && with_stdin=1

# Extract the "text" string from the service JSON without requiring python3.
json_text() { # json
  local s="$1"
  s="${s#*\"text\": \"}"
  s="${s%%\", \"segments\":*}"
  s="${s//\\\"/\"}"
  s="${s//\\\\/\\}"
  printf '%s' "$s"
}
json_lang() { # json
  local s="${1#*\"lang\": \"}"; printf '%s' "${s%%\"*}"
}

transcribe_one() { # path
  local f="$1" resp text used
  if [ "$f" = "-" ]; then
    resp="$(curl -fsS --max-time 900 -X POST --data-binary @- "$URL/transcribe?lang=$lang&notify=0&clip=0&quiet=1")" || return 1
  else
    resp="$(curl -fsS --max-time 900 -X POST --data-binary @"$f" "$URL/transcribe?lang=$lang&notify=0&clip=0&quiet=1")" || return 1
  fi
  text="$(json_text "$resp")"
  used="$(json_lang "$resp")"
  if [ "$json" = 1 ]; then printf '%s\n' "$resp"; else printf '%s\n' "$text"; fi
  [ -n "$out" ] && printf '%s\n' "$text" >> "$out"
  [ "$clip" = 1 ] && command -v termux-clipboard-set >/dev/null 2>&1 && printf '%s' "$text" | termux-clipboard-set
  [ "$ntfy" = 1 ] && command -v termux-notification >/dev/null 2>&1 && \
    termux-notification --id tinyasr-done --title "tinyasr (${used:-$lang})" --content "${text:-[no speech]}" --priority high >/dev/null 2>&1
  [ "$share" = 1 ] && command -v termux-share >/dev/null 2>&1 && printf '%s' "$text" | termux-share -a send >/dev/null 2>&1
  return 0
}

if [ "$with_stdin" = 1 ]; then
  transcribe_one - || { echo "tinyasr: request failed" >&2; exit 1; }
  exit 0
fi

for f in "${files[@]}"; do
  if [ ! -f "$f" ]; then echo "tinyasr: no such file: $f" >&2; continue; fi
  transcribe_one "$f" || echo "tinyasr: request failed for $f" >&2
done
