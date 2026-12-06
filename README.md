# DeepStream tracker previews

These previews use TrafficCamNet to detect objects and NvDCF to track them. To use your own **object detector**, replace TrafficCamNet in `nvinfer` and leave `nvtracker` unchanged. The local preview and the RTSP sender both accept a custom inference config through `DETECTOR_CONFIG`; the RTSP receiver does not run the detector.

## Use your own detector

1. **Export your detector to ONNX.** Use an export that supports batch size 1, which both launchers use. If you already have a compatible ONNX model, use it directly. Let DeepStream build the TensorRT engine on the target Jetson rather than reusing an engine built on another machine.
2. **Create a separate inference config.** Use the [TrafficCamNet config](tracker-monitor/config_infer_primary.txt) as a starting point. Set `onnx-file` and `labelfile-path` to your model and labels, and give `model-engine-file` a new, writable path. Match the model's class count, label order, input color format, scaling, normalization, and resize/padding behavior. Remove or adjust any TrafficCamNet-specific thresholds or class overrides.
3. **Match the bounding-box parser to your model's outputs.** If DeepStream's built-in parser doesn't understand the output tensors, use a compatible parser built for your Jetson and DeepStream version. Set `custom-lib-path` to the parser library and `parse-bbox-func-name` to its exported function. Set `cluster-mode` to match where non-maximum suppression (NMS) is performed. Changing only the ONNX filename is not enough if the output format differs from TrafficCamNet's.
4. **Test a short clip locally first.** Check that boxes line up with objects, class names are correct, and track IDs persist across frames. Then use the same config with the RTSP sender.

From the repository root, run the [local file preview](tracker-monitor/preview-video-file-tracker.sh) on the Jetson:

```bash
DETECTOR_CONFIG=/absolute/path/to/my_detector.txt \
  ./tracker-monitor/preview-video-file-tracker.sh /absolute/path/to/clip.mp4
```

To stream the result, use the [RTSP sender](tracker-rtsp/preview-tracker-sender.sh):

```bash
DETECTOR_CONFIG=/absolute/path/to/my_detector.txt \
  ./tracker-rtsp/preview-tracker-sender.sh /absolute/path/to/clip.mp4
```

See the [RTSP preview guide](tracker-rtsp/README.md) for receiver setup. Leave `DETECTOR_CONFIG` unset to use the default TrafficCamNet model.

If your network is a **classifier** or a **re-identification (Re-ID)** model, it is not a drop-in replacement for the detector. A classifier that labels detected objects runs as a secondary inference stage; a Re-ID model used for track association is configured through a tracker that supports it.
