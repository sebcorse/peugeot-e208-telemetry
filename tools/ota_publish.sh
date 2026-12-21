#!/usr/bin/env bash
# Offers a firmware to the box (src/ota.h): it installs it after its next report.
#
#   tools/ota_publish.sh [env]     build env (default t-a7670g), copy the image to the server, publish the manifest
#   tools/ota_publish.sh env X.Y.Z bench test: same, under version X.Y.Z instead of FW_VERSION
#   tools/ota_publish.sh --clear   withdraw the offer (the box then keeps its version)
#   tools/ota_publish.sh --status  version of the last report, version on offer
#
# The version is FW_VERSION in include/config.h: bump it first, the box installs only a newer one.
# Needs tools/local.env (the server) and include/secrets.h (the addresses). 4G: the image and manifest.json are
# served by nginx under the secret path of OTA_LTE_URL_PREFIX, never printed here (docs/updates.md). Builds with
# WIFI_ENABLED read the same manifest, retained on cmd/e2008/ota, and fetch the image from OTA_URL_PREFIX.
set -euo pipefail
export LC_ALL=C

cd "$(dirname "$0")/.."
[ -f tools/local.env ] || { echo "tools/local.env missing: copy tools/local.env.example"; exit 1; }
# shellcheck source=/dev/null
. tools/local.env
SSH=(ssh -p "$SSH_PORT" -o ConnectTimeout=5)
SCP=(scp -q -P "$SSH_PORT" -o ConnectTimeout=5)
TOPIC=cmd/e2008/ota
PIO=$(command -v pio || echo ~/.platformio/penv/bin/pio)

secret() { sed -n "s/^#define $1 *\"\([^\"]*\)\".*/\1/p" include/secrets.h 2>/dev/null || true; }
LTE_PREFIX=$(secret OTA_LTE_URL_PREFIX)
WIFI_PREFIX=$(secret OTA_URL_PREFIX)
WIFI=$(sed -n 's/^#define WIFI_ENABLED *\([01]\).*/\1/p' include/config.h)

remote() { "${SSH[@]}" -n "$SSH_HOST" "$@"; }
sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }
masked() { sed 's#"url": *"[^"]*/\([^/"]*\)"#"url":"<secret path>/\1"#'; }

status() {
  echo "box: $(remote "timeout 4 mosquitto_sub $MQTT_OPTS -t tele/e2008/state -C 1 -W 3 || true" \
    | sed -n 's/.*"fw": *"\([^"]*\)".*/version \1 in its last report/p')"
  local m
  m=$(remote "cat $OTA_DIR/manifest.json 2>/dev/null || true" | masked)
  case "$m" in "{"*) echo "on offer (4G): $m" ;; *) echo "on offer (4G): nothing" ;; esac
  m=$(remote "timeout 4 mosquitto_sub $MQTT_OPTS -t $TOPIC -C 1 -W 3 || true")
  case "$m" in "{"*) echo "on offer (Wi-Fi): $m" ;; *) echo "on offer (Wi-Fi): nothing" ;; esac
}

case "${1:-}" in
  --clear)
    remote "rm -f $OTA_DIR/manifest.json; mosquitto_pub $MQTT_OPTS -r -n -t $TOPIC"
    echo "offer withdrawn"
    status
    exit 0 ;;
  --status)
    status
    exit 0 ;;
  -*)
    sed -n '2,12p' "$0"
    exit 1 ;;
esac

ENV=${1:-t-a7670g}
VER=$(sed -n 's/^#define FW_VERSION *"\([0-9]*\.[0-9]*\.[0-9]*\)".*/\1/p' include/config.h)
[ -n "$VER" ] || { echo "FW_VERSION unreadable in include/config.h"; exit 1; }
[ -n "$LTE_PREFIX" ] || { echo "OTA_LTE_URL_PREFIX missing in include/secrets.h"; exit 1; }
if [ -n "${2:-}" ]; then
  [[ "$2" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "version X.Y.Z expected"; exit 1; }
  VER=$2
  export PLATFORMIO_BUILD_FLAGS="-DFW_VERSION=\\\"$VER\\\""
fi

echo "== build $ENV, version $VER"
BIN=.pio/build/$ENV/firmware.bin
rm -f "$BIN"
"$PIO" run -e "$ENV" | grep -E 'Flash:|SUCCESS|FAILED|error' || true
[ -f "$BIN" ] || { echo "no $BIN: build failed"; exit 1; }
tr '\0' '\n' < "$BIN" | grep -axF "$VER" >/dev/null || { echo "version $VER not found in $BIN"; exit 1; }
SIZE=$(wc -c < "$BIN" | tr -d ' ')
SHA=$(sha256 "$BIN")
NAME=e2008-$VER.bin

# One file per version: an image already offered under this version is never replaced by another.
OLD=$(remote "[ ! -f $OTA_DIR/$NAME ] || sha256sum $OTA_DIR/$NAME | cut -d' ' -f1")
if [ -n "$OLD" ] && [ "$OLD" != "$SHA" ]; then
  echo "$NAME already on the server with other content: bump FW_VERSION"
  exit 1
fi

echo "== copy $NAME ($SIZE bytes) to the server"
"${SCP[@]}" "$BIN" "$SSH_HOST:$OTA_DIR/$NAME.part"
remote "mv $OTA_DIR/$NAME.part $OTA_DIR/$NAME && chmod 644 $OTA_DIR/$NAME"
COPIED=$(remote "sha256sum $OTA_DIR/$NAME | cut -d' ' -f1")
[ "$COPIED" = "$SHA" ] || { echo "the copy on the server differs, nothing published"; exit 1; }
# The secret path must serve it, before anything is offered: asked from the server itself, on its own nginx.
CODE=$(printf '%s\n' "$LTE_PREFIX$NAME" | "${SSH[@]}" "$SSH_HOST" \
  'read -r U; H=${U#https://}; H=${H%%/*}; curl -s -o /dev/null -w "%{http_code}" -r 0-15 --resolve "$H:443:127.0.0.1" "$U"' || true)
[ "$CODE" = "206" ] || { echo "the secret path answered ${CODE:-nothing}, 206 expected: check nginx, nothing published"; exit 1; }

manifest() { printf '{"version":"%s","url":"%s","size":%s,"sha256":"%s","env":"%s"}\n' "$VER" "$1$NAME" "$SIZE" "$SHA" "$ENV"; }
# Written under a temporary name, then renamed: the box never reads half a file.
manifest "$LTE_PREFIX" | "${SSH[@]}" "$SSH_HOST" \
  "cat > $OTA_DIR/manifest.json.part && chmod 644 $OTA_DIR/manifest.json.part && mv $OTA_DIR/manifest.json.part $OTA_DIR/manifest.json"
echo "== manifest published (4G)"
if [ "$WIFI" = 1 ]; then
  remote "mosquitto_pub $MQTT_OPTS -r -t $TOPIC -m '$(manifest "$WIFI_PREFIX")'"
  echo "== manifest published (Wi-Fi)"
fi
status
echo "The box installs it after its next report (heartbeat, or sooner when the car wakes up)."
