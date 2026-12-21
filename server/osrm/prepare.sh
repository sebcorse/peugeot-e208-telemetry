#!/usr/bin/env bash
# Prepares the roads for OSRM, then starts the server: downloads an OpenStreetMap extract and turns it into ./data.
#
#   ./prepare.sh https://download.geofabrik.de/europe/monaco-latest.osm.pbf   first time, with the extract of your
#                                                                             region (list: download.geofabrik.de)
#   ./prepare.sh                                                              refresh: same address (data/source)
#
# Everything is done in ./data.new, which takes the place of ./data at the end only: after a failure the server
# goes on with the roads it had. A small region takes under a minute. A whole country needs far more memory and
# time: MEMORY=16g THREADS=8 ./prepare.sh <address>. Docker with sudo: DOCKER="sudo docker" ./prepare.sh <address>
set -euo pipefail
cd "$(dirname "$0")"

DOCKER=${DOCKER:-docker}
MEMORY=${MEMORY:-3g}
THREADS=${THREADS:-4}
URL=${1:-$(cat data/source 2>/dev/null || true)}
[ -n "$URL" ] || { sed -n '2,10p' "$0"; exit 1; }
IMAGE=$(sed -n 's/^ *image: *//p' compose.yaml)

rm -rf data.new
mkdir data.new
curl -fsSL --retry 3 -o data.new/routes.osm.pbf "$URL"
echo "$URL" > data.new/source

osrm() {
  $DOCKER run --rm --network none --user "$(id -u):$(id -g)" --memory "$MEMORY" --cpus "$THREADS" \
    -v "$PWD/data.new:/data" "$IMAGE" "$@"
}
osrm osrm-extract -p /opt/car.lua --threads "$THREADS" /data/routes.osm.pbf
osrm osrm-partition --threads "$THREADS" /data/routes.osrm
osrm osrm-customize --threads "$THREADS" /data/routes.osrm
rm data.new/routes.osm.pbf

rm -rf data.old
if [ -d data ]; then mv data data.old; fi
mv data.new data
rm -rf data.old
$DOCKER compose up -d --force-recreate
echo "roads ready: $(du -sh data | cut -f1)"
