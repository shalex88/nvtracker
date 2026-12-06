#!/usr/bin/env bash
set -euo pipefail
source "$(dirname -- "${BASH_SOURCE[0]}")/preview-tracker-common.sh"

if [[ $# != 1 || ! -f "$1" || ! -r "$1" ]]; then
  printf 'Usage: %s /path/to/video.mov\n' "$0" >&2
  exit 2
fi
video_uri=$(python3 -c 'import pathlib, sys; print(pathlib.Path(sys.argv[1]).resolve().as_uri())' "$1")
if [[ ! $rtsp_port =~ ^[1-9][0-9]{0,4}$ ]] || ((rtsp_port > 65535)); then
  printf 'Invalid RTSP port: %s\n' "$rtsp_port" >&2
  exit 2
fi
if ! gst-inspect-1.0 --exists rtspclientsink; then
  printf 'Missing rtspclientsink. On Ubuntu, install gstreamer1.0-rtsp.\n' >&2
  exit 1
fi
rtsp_url="rtsp://127.0.0.1:$rtsp_port/tracker"

find_mediamtx() {
  local binary architecture
  if [[ -n ${MEDIAMTX_BIN:-} ]]; then
    binary=$MEDIAMTX_BIN
    if [[ ! -x $binary ]] || ! "$binary" --version >/dev/null 2>&1; then
      printf 'MEDIAMTX_BIN is not runnable on %s: %s\n' "$(uname -m)" "$binary" >&2
      return 1
    fi
    realpath -- "$binary"
    return
  fi
  architecture=$(uname -m)
  case "$architecture" in
    aarch64) architecture=arm64 ;;
    x86_64) architecture=amd64 ;;
  esac
  for binary in "$script_dir"/mediamtx*_linux_"${architecture}"*/mediamtx \
      "$script_dir/mediamtx" "$script_dir"/mediamtx*/mediamtx "$(command -v mediamtx || true)"; do
    if [[ -x $binary ]] && "$binary" --version >/dev/null 2>&1; then
      realpath -- "$binary"
      return
    fi
  done
  printf 'No runnable MediaMTX for %s found. Place the executable in the repo or set MEDIAMTX_BIN.\n' "$architecture" >&2
  return 1
}

relay=$(find_mediamtx)
build_tracker_preview
detector=${DETECTOR_CONFIG:-$script_dir/config_infer_primary.txt}
if [[ -z ${DETECTOR_CONFIG:-} ]]; then
  model_dir="$deepstream_dir/samples/models/Primary_Detector"
  for asset in resnet18_trafficcamnet_pruned.onnx labels.txt; do
    if ! cmp -s "$model_dir/$asset" "$cache_dir/$asset"; then
      temporary=$(mktemp "$cache_dir/model.XXXXXX")
      cp -- "$model_dir/$asset" "$temporary"
      mv -f -- "$temporary" "$cache_dir/$asset"
      if [[ $asset == *.onnx ]]; then
        rm -f -- "$cache_dir/${asset}_b1_gpu0_fp16.engine"
      fi
    fi
  done
fi

work=$(mktemp -d)
relay_pid=
sender_pid=
cleanup() {
  if [[ -n $sender_pid ]]; then kill "$sender_pid" 2>/dev/null || true; wait "$sender_pid" 2>/dev/null || true; fi
  if [[ -n $relay_pid ]]; then kill "$relay_pid" 2>/dev/null || true; wait "$relay_pid" 2>/dev/null || true; fi
  rm -rf -- "$work"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# The tracker loads unversioned CUDA names; some Jetson runtime installs ship only SONAMEs.
for soname in libcufft.so.12 libcublas.so.13; do
  library=$(ldconfig -p | awk -v name="$soname" '$1 == name && !found++ { print $NF }')
  if [[ -n $library ]]; then
    ln -s -- "$library" "$work/${soname%.*}"
  fi
done
export LD_LIBRARY_PATH="$deepstream_dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}:$work"

cat > "$work/mediamtx.yml" <<YAML
rtspAddress: :$rtsp_port
rtspTransports: [udp]
udpReadBufferSize: 1048576
authInternalUsers:
  - user: any
    ips: ["127.0.0.1"]
    permissions:
      - action: publish
        path: tracker
  - user: any
    permissions:
      - action: read
        path: tracker
rtmp: no
hls: no
webrtc: no
srt: no
moq: no
paths:
  tracker:
    source: publisher
YAML

"$relay" "$work/mediamtx.yml" &
relay_pid=$!
for ((attempt = 0; attempt < 50; ++attempt)); do
  if ! kill -0 "$relay_pid" 2>/dev/null; then
    wait "$relay_pid"
    exit 1
  fi
  if (exec 3<>"/dev/tcp/127.0.0.1/$rtsp_port") 2>/dev/null; then
    break
  fi
  sleep 0.1
done
if ((attempt == 50)); then
  printf 'MediaMTX did not open RTSP port %s.\n' "$rtsp_port" >&2
  exit 1
fi

printf 'RTSP preview: %s (use the Jetson IP from another PC)\n' "$rtsp_url"
"$preview_app" sender "$video_uri" "$detector" \
  "$deepstream_dir/lib/libnvds_nvmultiobjecttracker.so" \
  "$deepstream_dir/samples/configs/deepstream-app/config_tracker_NvDCF_perf.yml" \
  "$rtsp_url" "${TRACKER_LOOP:-true}" &
sender_pid=$!
wait -n "$relay_pid" "$sender_pid"
