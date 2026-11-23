#!/bin/sh
# Upload a firmware image to a running board over Wi-Fi and poll until it has restarted (at most 60 s).
#   tools/ota.sh <host> <image>      e.g. tools/ota.sh hdmilight.local firmware/build-oneboard/hdmilight_v3.bin
# No default host: every board answers to "hdmilight" until it is renamed. With no host on the command line it asks.
# The ELF next to the image is copied to firmware/.elf-archive/<first 8 of its SHA-256>.elf first, so
# tools/crash_decode.py can decode a crash of this image after the next build has replaced it.
set -e
HOST=$1
if [ -z "$HOST" ]; then
  [ -t 0 ] || { echo "usage: tools/ota.sh <host> <image>"; exit 2; }
  printf "Board to update (hostname or IP): "; read -r HOST
  [ -n "$HOST" ] || { echo "no host given"; exit 2; }
fi
IMG=$2
if [ -z "$IMG" ] || [ ! -f "$IMG" ]; then
  echo "usage: tools/ota.sh <host> <image>     the image must be named; built ones:"
  ls "$(dirname "$0")"/../firmware/build-*/hdmilight_v3.bin 2>/dev/null | sed 's/^/  /'
  exit 2
fi
ELF="$(dirname "$IMG")/hdmilight_v3.elf"
if [ -f "$ELF" ]; then
  ARCH="$(dirname "$0")/../firmware/.elf-archive"
  SHA=$(shasum -a 256 "$ELF" | cut -c1-8)
  mkdir -p "$ARCH" && cp -p "$ELF" "$ARCH/$SHA.elf" && echo "archived ELF $SHA"
fi
WAIT=60     # seconds the board gets to come back after its reply
# "uptime|build, slot" from the board, or failure when it does not answer
status() { curl -s -m 3 "http://$HOST/api/status" | python3 -c 'import sys,json; d=json.load(sys.stdin); print(int(d["uptime_s"]), "%s, slot %s" % (d.get("build"), d.get("slot")), sep="|")' 2>/dev/null; }
B=$(status) || { echo "no board answers at $HOST"; exit 1; }
T0=$(date +%s); UP0=${B%%|*}
echo "before: ${B#*|}"
REPLY=$(curl -s -m 120 --data-binary "@$IMG" -H 'Content-Type: application/octet-stream' "http://$HOST/api/update") ||
  { echo "upload failed (curl exit $?)"; exit 1; }
echo "$REPLY"
case "$REPLY" in *'"ok":true'*) ;; *) echo "upload rejected"; exit 1 ;; esac
# The board restarts 0.3 s after that reply. It is back once it answers with less uptime than the old boot would
# have by now, so an answer from the old boot is never taken for the new one.
T1=$(date +%s)
while NOW=$(date +%s) && [ $((NOW - T1)) -lt "$WAIT" ]; do
  if A=$(status) && [ $((${A%%|*} + 3)) -lt $((UP0 + NOW - T0)) ]; then
    echo "after:  ${A#*|}  (back $((NOW - T1)) s after the reply)"; exit 0
  fi
  sleep 1
done
echo "the board did not come back within $WAIT s"; exit 1
