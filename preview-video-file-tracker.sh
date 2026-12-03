#!/usr/bin/env bash
set -euo pipefail

if [[ $# -eq 1 && ( $1 == -h || $1 == --help ) ]]; then
  printf 'Usage: %s /path/to/video.mp4\n' "${0##*/}"
  exit 0
fi
if [[ $# -ne 1 ]]; then
  printf 'Usage: %s /path/to/video.mp4\n' "${0##*/}" >&2
  exit 2
fi

script_dir=$(dirname -- "$(realpath -- "${BASH_SOURCE[0]}")")
exec "$script_dir/preview-usb-camera-tracker.sh" --file "$1"
