#!/usr/bin/env bash
# Watch an Android folder (through adb) and transcribe every new audio/video file.
# Usage: dropwatch.sh            (default folder: /sdcard/Download/TinyASR)
#        TINYASR_DROP=/sdcard/Other dropwatch.sh
set -uo pipefail
DIR="${TINYASR_DROP:-/sdcard/Download/TinyASR}"
LANGS="${TINYASR_DROP_LANG:-auto}"
SEEN="${TINYASR_DROP_SEEN:-/tmp/tinyasr-drop.seen}"
touch "$SEEN"
echo "dropwatch: watching $DIR (lang=$LANGS)" >&2
while true; do
  for f in $(adb shell "ls -1 '$DIR' 2>/dev/null" | tr -d '\r' | grep -Ei '\.(wav|mp3|ogg|m4a|opus|flac|mp4|mkv|webm|3gp|amr)$'); do
    key="$f"
    grep -qxF "$key" "$SEEN" && continue
    echo "$key" >> "$SEEN"
    echo "dropwatch: transcribing $f" >&2
    if tinyasr -l "$LANGS" -n -c "$DIR/$f"; then
      adb shell "rm -f '$DIR/$f'" >/dev/null 2>&1 || true
    fi
  done
  sleep 3
done
