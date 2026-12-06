#!/usr/bin/env bash
set -euo pipefail
source "$(dirname -- "${BASH_SOURCE[0]}")/preview-tracker-common.sh"

if (( $# > 1 )); then
  printf 'Usage: %s [rtsp://JETSON_IP:8554/tracker]\n' "$0" >&2
  exit 2
fi
url=${1:-rtsp://${TRACKER_HOST:-127.0.0.1}:$rtsp_port/tracker}
if [[ ${TRACKER_HEADLESS:-0} == 1 ]]; then
  sink=fakesink
else
  sink=ximagesink
fi
for element in rtspsrc rtph264depay h264parse avdec_h264 videoconvert cairooverlay "$sink"; do
  if ! gst-inspect-1.0 --exists "$element"; then
    printf 'Missing GStreamer element for software receiving: %s\n' "$element" >&2
    exit 1
  fi
done
build_tracker_preview software
exec "$preview_app" receiver "$url" "$sink sync=false"
