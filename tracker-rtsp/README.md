# DeepStream RTSP tracker preview

DeepStream detects and tracks objects on the Jetson. **After H.264 encoding**, the sender inserts each picture's boxes, IDs, and labels as SEI metadata. MediaMTX relays the stream over RTSP without burning boxes into the video. Both receivers use GStreamer's `h264parse` to extract SEI before decoding and match metadata to decoded frames by presentation timestamp.

**Choose the software receiver for a PC without DeepStream or an NVIDIA GPU.** It decodes on the CPU with `avdec_h264` and draws boxes and labels with `cairooverlay`. The **NVIDIA receiver** uses DeepStream's `nvv4l2decoder`, `nvstreammux`, and `nvdsosd`. Neither receiver runs inference or tracking. A regular player can play the clean video without interpreting the metadata.

## Requirements

- **Sender:** Jetson with DeepStream, the SDK's TrafficCamNet sample assets, GStreamer's `rtspclientsink` (install `gstreamer1.0-rtsp` on Ubuntu), and a MediaMTX executable built for the Jetson's architecture (ARM64 on AGX Orin). The sender discovers a runnable bundled executable or one on `PATH`; set `MEDIAMTX_BIN` to choose one explicitly.
- **NVIDIA receiver:** Linux with a supported NVIDIA GPU and DeepStream's decoder, stream muxer, and OSD plugins. The Jetson path has been verified; amd64 NVIDIA dGPU playback has not.
- **Software receiver:** Linux with Cairo development headers and the GStreamer base, good, bad, and libav plugins. The default display uses `ximagesink` (X11 or XWayland); use headless mode without a display. On Ubuntu: `sudo apt install libcairo2-dev libgstreamer-plugins-base1.0-dev gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-libav gstreamer1.0-x`.
- **Build on both machines:** CMake 3.22+, a C compiler, Make (or a CMake generator), `pkg-config`, and GStreamer video development headers (1.22+). Set `DEEPSTREAM_DIR` if the SDK isn't installed at `/opt/nvidia/deepstream/deepstream`.

## Run the preview

From the repository root, first enter the demo directory:

```bash
cd tracker-rtsp
```

Start the [sender](preview-tracker-sender.sh) on the Jetson:

```bash
./preview-tracker-sender.sh "/opt/nvidia/deepstream/deepstream-9.2/samples/streams/sample_run.mov"
```

Wait for MediaMTX to report that the sender is publishing to `tracker`. Then run either receiver on the viewing machine. Both take the same optional positional argument: the full RTSP URL. Replace `172.25.125.4` with the Jetson's actual IP address.

[NVIDIA receiver](preview-tracker-receiver-nvidia.sh):

```bash
./preview-tracker-receiver-nvidia.sh rtsp://172.25.125.4:8554/tracker
```

[Software receiver](preview-tracker-receiver-software.sh):

```bash
./preview-tracker-receiver-software.sh rtsp://172.25.125.4:8554/tracker
```

On the **same Jetson**, you can omit the URL. Both receivers default to `rtsp://127.0.0.1:8554/tracker` unless `TRACKER_HOST` or `TRACKER_RTSP_PORT` is set.

The file loops by default. Press **Ctrl+C** in the sender terminal to stop the sender and MediaMTX. Use `TRACKER_LOOP=false` on the sender for a single pass, or `TRACKER_HEADLESS=1` on either receiver to check metadata without opening a window. On shutdown, the receiver prints its counts of matched frames and boxes.

## How the sender and receiver work

```text
Jetson:
  file -> decode -> nvstreammux -> nvinfer -> nvtracker
  -> H.264 encode -> h264parse -> SEI injection -> rtspclientsink -> MediaMTX

Receiver:
  MediaMTX -> RTSP/RTP over UDP -> depayload -> h264parse -> SEI extraction
  NVIDIA:   -> nvv4l2decoder -> nvstreammux -> attach boxes -> nvdsosd -> display
  Software: -> avdec_h264 -> videoconvert -> cairooverlay -> X11 display
```

1. **Capture the overlay data.** The sender's `capture_tracks()` probe runs at `tracker:src`. It reads each object's track ID, class ID, normalized box coordinates, and `text_params.display_text` from `NvDsObjectMeta`, then saves the serialized payload by presentation timestamp (PTS). The text is the label that sender-side `nvdsosd` would draw, including the tracking ID when the tracker includes it. Objects that have no tracking ID are no longer filtered out just for that reason.
2. **Inject after encoding.** At `sei_injection_probe:src`, `insert_sei()` matches the encoded picture's PTS to the saved payload and inserts an H.264 unregistered-user-data SEI message (payload type 5) before the first picture slice. The sender does not rely on the Jetson encoder to preserve GStreamer metadata, and it never draws boxes into the transmitted pixels.
3. **Publish and relay the stream.** `rtspclientsink` publishes to MediaMTX at `rtsp://127.0.0.1:8554/tracker`. MediaMTX accepts publishers only from loopback and serves the same path to receivers. On both legs, RTSP setup uses TCP port `8554`; video and SEI travel as RTP over UDP, with MediaMTX listening on UDP ports `8000` (RTP) and `8001` (RTCP). There is no TCP media fallback. The client must also be able to receive UDP on the ports it negotiates for the session.
4. **Extract and draw.** The receiver's `h264parse` exposes the SEI on the compressed buffer. At `sei_extraction_probe:src`, `read_sei()` filters for this app's UUID and validates the payload. After decoding, the NVIDIA receiver matches it by PTS and attaches `NvDsDisplayMeta` for `nvdsosd`. The software receiver matches it by PTS in the Cairo draw callback and draws the same boxes and labels directly. Both receivers accept SEI versions 1 and 2. Neither receives masks or arbitrary custom display metadata.

The named `identity` elements are probe attachment points. The probes are C callbacks, not GStreamer elements: copying the printed pipeline into `gst-launch-1.0` alone won't reproduce metadata injection or drawing. The receiver uses `h264parse` for SEI extraction, not the NVIDIA decoder's SEI extraction option.

## Builds and run the SEI metadata injector and extractor

**`sei_metadata_injector_extractor` is the CMake project name, not a running process.** [CMakeLists.txt](src/CMakeLists.txt) builds [one C source](src/sei-metadata-injector-extractor.c) in two configurations. The default `sei-metadata-injector-extractor` target links DeepStream metadata libraries and supports sender and NVIDIA receiver modes. `TRACKER_SOFTWARE_ONLY=ON` builds `sei-metadata-receiver-software`, which uses GStreamer and Cairo and does not look for DeepStream.

1. **Each launcher builds on startup.** [preview-tracker-common.sh](preview-tracker-common.sh) configures the NVIDIA build in `.nvtracker-cache/build-<architecture>/` or the software build in `.nvtracker-cache/build-software-<architecture>/`. The first launch compiles and links; later launches reuse the build. A lock serializes concurrent builds of the same variant.
2. **The sender launcher runs the injector.** After building, [preview-tracker-sender.sh](preview-tracker-sender.sh) starts MediaMTX and waits for its RTSP port to open. It then starts the binary in `sender` mode. DeepStream's `nvtracker` element performs the tracking; the C app reads its output and injects it as SEI after encoding. MediaMTX only relays the resulting stream. The launcher shuts down both processes if either exits or you stop the sender.
3. **The receiver launcher runs the extractor.** Once the stream is online, start the NVIDIA or software receiver on the viewing machine. The launcher builds its selected variant locally and replaces itself with the binary in `receiver` mode.

Both modes print the C source path, actual executable command, pipeline, and probe locations at startup. CMake only builds the binary; it never launches a stream. To build without running either launcher (with CMake on `PATH`):

```bash
build_dir=".nvtracker-cache/build-$(uname -m)"
cmake -S src -B "$build_dir" -DCMAKE_BUILD_TYPE=Release
cmake --build "$build_dir" --target sei-metadata-injector-extractor
```

## SEI metadata capabilities and extensions

### What it supports today

- **Object boxes and sender labels.** The injector accepts standard DeepStream `NvDsObjectMeta` from the tracker output, regardless of detector class. It sends normalized axis-aligned boxes, class IDs, track IDs when available, and the sender's OSD label text. The extractor draws the boxes and labels using receiver-side styling.
- **Frame-aligned delivery without drawing on the sender.** The injector matches the metadata to the encoded picture by presentation timestamp (PTS), then inserts it as H.264 unregistered-user-data SEI. The extractor validates the payload and matches it to the decoded frame before drawing. A receiver that ignores the SEI still gets clean video.
- **One source per pipeline.** The current format limits each picture to 512 object records and each label to 1,024 bytes. The extractor accepts both the original version 1 payload and the current version 2 payload with sender labels.

### What could be added

| Extension | What it would enable |
| --- | --- |
| Detection and tracker confidence, plus separate detector and tracker boxes | Let clients distinguish the detector's observation from the tracker's current position and filter on confidence. |
| Raw detections from a probe before `nvtracker` | Export detections the tracker doesn't pass through, separately from the overlay objects. |
| OSD style, text position, and custom display metadata | Reproduce the sender's colors, borders, and text placement, or carry lines, polygons, and other annotations. |
| Structured client output and stream identity | Export per-frame records as JSON Lines or through an API; include source and frame identifiers if adding multi-stream support. |
| Masks, keypoints, and model-specific outputs | Add serializers for metadata the model actually produces. Keep large masks or tensors on a separate timestamped channel rather than inflating every video picture's SEI. |

New wire fields should preserve version 1 and 2 decoding on updated receivers. Small overlay fields fit naturally in SEI; larger payloads increase bandwidth and can span more RTP packets, making the metadata more vulnerable to UDP loss.

## Troubleshooting RTP packet loss

On the Jetson, MediaMTX reported 21 lost RTP packets on the **publisher** session while the Linux UDP `RcvbufErrors` counter increased by exactly 21. The sender launcher now configures MediaMTX with a 1 MiB UDP receive buffer to absorb bursts. Linux caps this request at `net.core.rmem_max`. If the current limit is below 1 MiB, raise it on the **Jetson** before starting the sender:

```bash
sysctl net.core.rmem_max
sudo sysctl -w net.core.rmem_max=1048576
```

The command takes effect immediately and is temporary unless configured in the host's sysctl settings. Restart the sender so MediaMTX opens its sockets with the new limit. To diagnose further warnings, compare `RcvbufErrors` before and after a run (`awk '/^Udp:/ {print}' /proc/net/snmp`) and match the session ID in the warning to MediaMTX's publishing or reading log. The counter is host-wide; a flat counter during a warning points away from Jetson receive-buffer overflow.
