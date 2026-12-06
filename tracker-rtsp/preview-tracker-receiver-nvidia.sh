#!/usr/bin/env bash
set -euo pipefail
source "$(dirname -- "${BASH_SOURCE[0]}")/preview-tracker-common.sh"

if (( $# > 1 )); then
  printf 'Usage: %s [rtsp://JETSON_IP:8554/tracker]\n' "$0" >&2
  exit 2
fi
url=${1:-rtsp://${TRACKER_HOST:-127.0.0.1}:$rtsp_port/tracker}
build_tracker_preview
if [[ ${TRACKER_HEADLESS:-0} == 1 ]]; then
  sink='fakesink sync=false'
elif [[ $(uname -m) == aarch64 ]]; then
  sink='nv3dsink sync=false'
else
  sink='nveglglessink sync=false'
fi
exec "$preview_app" receiver "$url" "$sink"
