# Shared by the sender and receiver launchers.
script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
deepstream_dir=${DEEPSTREAM_DIR:-/opt/nvidia/deepstream/deepstream}
cache_dir="$script_dir/.nvtracker-cache"
rtsp_port=${TRACKER_RTSP_PORT:-8554}

build_tracker_preview() {
  local architecture build_dir cmake_bin target
  local -a options
  architecture=$(uname -m)
  build_dir="$cache_dir/build-$architecture"
  target=sei-metadata-injector-extractor
  options=(-DTRACKER_SOFTWARE_ONLY=OFF -DDEEPSTREAM_DIR="$deepstream_dir")
  if [[ ${1:-nvidia} == software ]]; then
    build_dir="$cache_dir/build-software-$architecture"
    target=sei-metadata-receiver-software
    options=(-DTRACKER_SOFTWARE_ONLY=ON)
  fi
  cmake_bin=$(command -v cmake || true)
  if [[ -z $cmake_bin ]]; then
    cmake_bin="$cache_dir/cmake-tool/cmake/data/bin/cmake"
  fi
  if [[ ! -x $cmake_bin ]]; then
    printf 'CMake 3.22 or newer is required to build the tracker preview.\n' >&2
    return 1
  fi

  mkdir -p -- "$cache_dir"
  # Sender and receiver may be launched concurrently from the same checkout.
  (
    flock -x 9 &&
      "$cmake_bin" -S "$script_dir/src" -B "$build_dir" \
        -DCMAKE_BUILD_TYPE=Release "${options[@]}" &&
      "$cmake_bin" --build "$build_dir" --target "$target"
  ) 9>"$build_dir.lock" || {
    return 1
  }
  preview_app="$build_dir/$target-$architecture"
  if [[ ${1:-nvidia} != software ]]; then
    export USE_NEW_NVSTREAMMUX=yes
  fi
}
