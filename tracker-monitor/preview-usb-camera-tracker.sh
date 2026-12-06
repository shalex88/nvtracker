#!/usr/bin/env bash
set -euo pipefail

deepstream_dir=${DEEPSTREAM_DIR:-/opt/nvidia/deepstream/deepstream}
sample_configs="$deepstream_dir/samples/configs/deepstream-app"
script_dir=$(dirname -- "$(realpath -- "${BASH_SOURCE[0]}")")
cache_dir="$script_dir/.nvtracker-cache"
detector_config=${DETECTOR_CONFIG:-$script_dir/config_infer_primary.txt}
tracker_config="$sample_configs/config_tracker_NvDCF_perf.yml"
tracker_library="$deepstream_dir/lib/libnvds_nvmultiobjecttracker.so"
if [[ ${1:-} == --file ]]; then
  video_file=${2:-}
  if [[ ! -f "$video_file" || ! -r "$video_file" ]]; then
    printf 'Cannot read video file: %s\n' "$video_file" >&2
    exit 2
  fi
  video_uri=$(python3 -c 'import pathlib, sys; print(pathlib.Path(sys.argv[1]).resolve().as_uri())' "$video_file")
  source_elements=(nvurisrcbin nvvideoconvert)
  source=(nvurisrcbin uri="$video_uri" disable-audio=true '!' nvvideoconvert)
  sync=true
else
  camera=${1:-/dev/video0}
  source_elements=(v4l2src nvvidconv)
  source=(v4l2src device="$camera" '!'
    'video/x-raw,format=YUY2,width=640,height=480,framerate=30/1' '!'
    nvvidconv compute-hw=VIC)
  sync=false
fi

# Each preview has one source, so the mux need not scale it.
export USE_NEW_NVSTREAMMUX=yes

for element in "${source_elements[@]}" nvstreammux nvinfer nvtracker nvvideoconvert nvdsosd nveglglessink; do
  if ! gst-inspect-1.0 "$element" >/dev/null 2>&1; then
    printf 'Missing GStreamer element: %s. Run this in a Jetson environment with DeepStream installed.\n' "$element" >&2
    exit 1
  fi
done

for asset in "$detector_config" "$tracker_config" "$tracker_library"; do
  if [[ ! -r "$asset" ]]; then
    printf 'Cannot read %s. Check DEEPSTREAM_DIR and the DeepStream sample assets.\n' "$asset" >&2
    exit 1
  fi
done

# Some Jetson CUDA runtime installs only provide versioned library names.
# Keep fallback aliases local to this demo and prefer libraries already on the path.
cuda_alias_dir="$cache_dir/cuda-libs"
for soname in libcufft.so.12 libcublas.so.13; do
  library=$(ldconfig -p | awk -v name="$soname" '$1 == name && !found++ { print $NF }')
  if [[ -n $library && -r $library ]]; then
    mkdir -p -- "$cuda_alias_dir"
    ln -sfn -- "$library" "$cuda_alias_dir/${soname%.*}"
  fi
done
export LD_LIBRARY_PATH="$deepstream_dir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}:$cuda_alias_dir"

if [[ -z "${DETECTOR_CONFIG:-}" ]]; then
  sample_models="$deepstream_dir/samples/models/Primary_Detector"
  sample_model="$sample_models/resnet18_trafficcamnet_pruned.onnx"
  mkdir -p -- "$cache_dir"

  # TensorRT saves rebuilt engines next to the ONNX file.
  for asset in "$sample_model" "$sample_models/labels.txt"; do
    cached_asset="$cache_dir/${asset##*/}"
    if ! cmp -s -- "$asset" "$cached_asset"; then
      asset_tmp=$(mktemp "$cache_dir/asset.XXXXXX")
      cp -- "$asset" "$asset_tmp"
      if [[ "$asset" == "$sample_model" ]]; then
        rm -f -- "$cached_asset"_b1_gpu0_fp16.engine
      fi
      mv -f -- "$asset_tmp" "$cached_asset"
    fi
  done
fi

pipeline=(gst-launch-1.0 -e
  "${source[@]}"
  ! 'video/x-raw(memory:NVMM),format=NV12'
  ! mux.sink_0
  nvstreammux name=mux batch-size=1
  ! nvinfer config-file-path="$detector_config" batch-size=1
  ! nvtracker ll-lib-file="$tracker_library" ll-config-file="$tracker_config"
      tracker-width=640 tracker-height=480
  ! nvvideoconvert
  ! 'video/x-raw(memory:NVMM),format=RGBA'
  ! nvdsosd
  ! nveglglessink window-width=640 window-height=480 sync="$sync"
)

printf 'USE_NEW_NVSTREAMMUX=%q LD_LIBRARY_PATH=%q' "$USE_NEW_NVSTREAMMUX" "$LD_LIBRARY_PATH"
for argument in "${pipeline[@]}"; do
  if [[ $argument == '!' || $argument =~ ^[a-zA-Z0-9_./,:=%+-]+$ ]]; then
    printf ' %s' "$argument"
  else
    # Close and reopen the single-quoted string around any literal apostrophe.
    printf " '%s'" "${argument//\'/\'\"\'\"\'}"
  fi
done
printf '\n'
exec "${pipeline[@]}"
