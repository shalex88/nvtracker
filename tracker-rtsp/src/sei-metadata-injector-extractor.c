/* Native GStreamer probes for frame-aligned track metadata in H.264 SEI. */
#include <glib-unix.h>
#include <gst/gst.h>
#include <gst/video/video-sei.h>
#include <math.h>
#include <string.h>

#ifdef TRACKER_SOFTWARE
#include <cairo.h>
#include <gst/video/video.h>
#else
#include "gstnvdsmeta.h"
#endif

static const guint8 TRACK_UUID[16] = {
    0xa2, 0xf0, 0x1c, 0x97, 0x36, 0x75, 0x44, 0x0e,
    0x91, 0x93, 0x5e, 0x44, 0x6c, 0x55, 0x1a, 0x09
};
enum {
    WIRE_VERSION = 2, LEGACY_VERSION = 1, RECORD_SIZE = 18,
    TEXT_HEADER_SIZE = 2, MAX_LABEL_BYTES = 1024, MAX_TRACKS = 512
};

typedef struct {
    GHashTable *pending;
    GMutex lock;
    guint frames;
    guint boxes;
#ifdef TRACKER_SOFTWARE
    GstVideoInfo video;
#endif
} Tracks;

static void remember(Tracks *tracks, GstClockTime pts, GBytes *data)
{
    if (!GST_CLOCK_TIME_IS_VALID(pts)) {
        g_bytes_unref(data);
        return;
    }
    guint64 *key = g_new(guint64, 1);
    *key = pts;
    g_mutex_lock(&tracks->lock);
    if (g_hash_table_size(tracks->pending) >= 512)
        g_hash_table_remove_all(tracks->pending);
    g_hash_table_replace(tracks->pending, key, data);
    g_mutex_unlock(&tracks->lock);
}

static GBytes *take(Tracks *tracks, GstClockTime pts)
{
    gpointer key = NULL;
    gpointer value = NULL;
    g_mutex_lock(&tracks->lock);
    g_hash_table_steal_extended(tracks->pending, &pts, &key, &value);
    g_mutex_unlock(&tracks->lock);
    g_free(key);
    return value;
}

#ifndef TRACKER_SOFTWARE
static guint16 coordinate(float value, guint extent)
{
    return (guint16)(CLAMP(value / extent, 0.0f, 1.0f) * 65535.0f);
}

static GstPadProbeReturn capture_tracks(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buffer);
    if (!batch || !batch->frame_meta_list)
        return GST_PAD_PROBE_OK;

    NvDsFrameMeta *frame = batch->frame_meta_list->data;
    guint width = frame->source_frame_width;
    guint height = frame->source_frame_height;
    GByteArray *data = g_byte_array_new();
    const guint8 version = WIRE_VERSION;
    g_byte_array_append(data, &version, 1);

    guint count = 0;
    for (GList *item = frame->obj_meta_list;
         width && height && item && count < MAX_TRACKS;
         item = item->next) {
        const NvDsObjectMeta *object = item->data;
        const NvOSD_RectParams *rect = &object->rect_params;
        if (!isfinite(rect->left) || !isfinite(rect->top) ||
            !isfinite(rect->width) || !isfinite(rect->height))
            continue;

        guint8 record[RECORD_SIZE];
        GST_WRITE_UINT64_BE(record, object->object_id);
        GST_WRITE_UINT16_BE(record + 8, object->class_id);
        GST_WRITE_UINT16_BE(record + 10, coordinate(rect->left, width));
        GST_WRITE_UINT16_BE(record + 12, coordinate(rect->top, height));
        GST_WRITE_UINT16_BE(record + 14, coordinate(rect->left + rect->width, width));
        GST_WRITE_UINT16_BE(record + 16, coordinate(rect->top + rect->height, height));
        g_byte_array_append(data, record, sizeof record);
        const gchar *text = object->text_params.display_text;
        guint8 length[TEXT_HEADER_SIZE];
        gsize text_size = text ? MIN(strlen(text), MAX_LABEL_BYTES) : 0;
        GST_WRITE_UINT16_BE(length, text_size);
        g_byte_array_append(data, length, sizeof length);
        if (text_size)
            g_byte_array_append(data, (const guint8 *)text, text_size);
        count++;
    }
    remember(user, GST_BUFFER_PTS(buffer), g_byte_array_free_to_bytes(data));
    return GST_PAD_PROBE_OK;
}

/* Insert the SEI before the first picture slice, after any leading AUD/SPS/PPS. */
static gsize first_slice(const guint8 *data, gsize size)
{
    for (gsize i = 0; i + 3 < size; ++i) {
        if (data[i] || data[i + 1])
            continue;
        gsize start = i + 2;
        if (!data[start] && start + 2 < size)
            ++start;
        if (data[start] != 1)
            continue;
        guint type = data[start + 1] & 31;
        if (type == 1 || type == 5)
            return i;
    }
    return size;
}

static GByteArray *make_sei(const guint8 *payload, gsize size)
{
    GByteArray *rbsp = g_byte_array_new();
    const guint8 type = 5;
    g_byte_array_append(rbsp, &type, 1);
    for (gsize remaining = sizeof TRACK_UUID + size; ; remaining -= 255) {
        guint8 part = MIN(remaining, 255);
        g_byte_array_append(rbsp, &part, 1);
        if (remaining < 255)
            break;
    }
    g_byte_array_append(rbsp, TRACK_UUID, sizeof TRACK_UUID);
    g_byte_array_append(rbsp, payload, size);
    const guint8 stop_bit = 0x80;
    g_byte_array_append(rbsp, &stop_bit, 1);

    GByteArray *nal = g_byte_array_new();
    const guint8 header[] = {0, 0, 0, 1, 6};
    g_byte_array_append(nal, header, sizeof header);
    guint zeros = 0;
    for (guint i = 0; i < rbsp->len; ++i) {
        guint8 byte = rbsp->data[i];
        if (zeros == 2 && byte <= 3) {
            const guint8 escape = 3;
            g_byte_array_append(nal, &escape, 1);
            zeros = 0;
        }
        g_byte_array_append(nal, &byte, 1);
        zeros = byte ? 0 : zeros + 1;
    }
    g_byte_array_unref(rbsp);
    return nal;
}
#endif

/* Return zero for a truncated or invalid record. */
static gsize record_span(const guint8 *record, gsize remaining, guint8 version)
{
    if (version == LEGACY_VERSION)
        return remaining >= RECORD_SIZE ? RECORD_SIZE : 0;

    const gsize header = RECORD_SIZE + TEXT_HEADER_SIZE;
    if (remaining < header)
        return 0;
    guint text_size = GST_READ_UINT16_BE(record + RECORD_SIZE);
    return text_size <= MAX_LABEL_BYTES && text_size <= remaining - header
        ? header + text_size : 0;
}

static gint count_records(const guint8 *payload, gsize size)
{
    if (!size || (payload[0] != WIRE_VERSION && payload[0] != LEGACY_VERSION))
        return -1;
    gint count = 0;
    for (gsize offset = 1; offset < size;) {
        gsize span = record_span(payload + offset, size - offset, payload[0]);
        if (!span || ++count > MAX_TRACKS)
            return -1;
        offset += span;
    }
    return count;
}

#ifndef TRACKER_SOFTWARE
static GstPadProbeReturn insert_sei(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Tracks *tracks = user;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    GstMapInfo map;
    if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
        return GST_PAD_PROBE_OK;

    gsize offset = first_slice(map.data, map.size);
    GBytes *data = offset < map.size ? take(tracks, GST_BUFFER_PTS(buffer)) : NULL;
    if (data) {
        gsize size;
        const guint8 *payload = g_bytes_get_data(data, &size);
        GByteArray *sei = make_sei(payload, size);
        GstBuffer *output = gst_buffer_new_allocate(NULL, map.size + sei->len, NULL);
        gst_buffer_fill(output, 0, map.data, offset);
        gst_buffer_fill(output, offset, sei->data, sei->len);
        gst_buffer_fill(output, offset + sei->len, map.data + offset, map.size - offset);
        gst_buffer_copy_into(output, buffer, GST_BUFFER_COPY_TIMESTAMPS | GST_BUFFER_COPY_FLAGS, 0, -1);
        gst_buffer_unmap(buffer, &map);
        gst_buffer_unref(buffer);
        GST_PAD_PROBE_INFO_DATA(info) = output;
        tracks->frames++;
        tracks->boxes += count_records(payload, size);
        g_byte_array_unref(sei);
        g_bytes_unref(data);
    } else {
        gst_buffer_unmap(buffer, &map);
    }
    return GST_PAD_PROBE_OK;
}
#endif

static GstPadProbeReturn read_sei(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    gpointer state = NULL;
    GstMeta *meta;

    if (GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT)) {
        Tracks *tracks = user;
        g_mutex_lock(&tracks->lock);
        g_hash_table_remove_all(tracks->pending);
        g_mutex_unlock(&tracks->lock);
    }
    while ((meta = gst_buffer_iterate_meta_filtered(
                buffer, &state, GST_VIDEO_SEI_USER_DATA_UNREGISTERED_META_API_TYPE))) {
        GstVideoSEIUserDataUnregisteredMeta *sei = (GstVideoSEIUserDataUnregisteredMeta *)meta;
        if (memcmp(sei->uuid, TRACK_UUID, sizeof TRACK_UUID) == 0 &&
            count_records(sei->data, sei->size) >= 0) {
            remember(user, GST_BUFFER_PTS(buffer), g_bytes_new(sei->data, sei->size));
            break;
        }
    }
    return GST_PAD_PROBE_OK;
}

static gchar *record_label(const guint8 *record, gsize span, guint8 version)
{
    if (version == LEGACY_VERSION)
        return g_strdup_printf("#%" G_GUINT64_FORMAT, GST_READ_UINT64_BE(record));
    if (span == RECORD_SIZE + TEXT_HEADER_SIZE)
        return NULL;
    const gchar *label = (const gchar *)record + RECORD_SIZE + TEXT_HEADER_SIZE;
    return g_utf8_make_valid(label, span - RECORD_SIZE - TEXT_HEADER_SIZE);
}

#ifdef TRACKER_SOFTWARE
static void overlay_caps(GstElement *overlay, GstCaps *caps, Tracks *tracks)
{
    gst_video_info_init(&tracks->video);
    gst_video_info_from_caps(&tracks->video, caps);
}

static void draw_boxes(GstElement *overlay, cairo_t *cr, GstClockTime timestamp,
                       GstClockTime duration, Tracks *tracks)
{
    g_autoptr(GBytes) data = take(tracks, timestamp);
    if (!data)
        return;

    gsize size;
    const guint8 *payload = g_bytes_get_data(data, &size);
    double x_scale = GST_VIDEO_INFO_WIDTH(&tracks->video) / 65535.0;
    double y_scale = GST_VIDEO_INFO_HEIGHT(&tracks->video) / 65535.0;
    cairo_set_line_width(cr, 2);
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 12);

    for (gsize offset = 1; offset < size;) {
        const guint8 *record = payload + offset;
        gsize span = record_span(record, size - offset, payload[0]);
        offset += span;
        double left = GST_READ_UINT16_BE(record + 10) * x_scale;
        double top = GST_READ_UINT16_BE(record + 12) * y_scale;
        double right = GST_READ_UINT16_BE(record + 14) * x_scale;
        double bottom = GST_READ_UINT16_BE(record + 16) * y_scale;
        if (right <= left || bottom <= top)
            continue;

        cairo_set_source_rgb(cr, 0.2, 1.0, 0.3);
        cairo_rectangle(cr, left, top, right - left, bottom - top);
        cairo_stroke(cr);
        g_autofree gchar *text = record_label(record, span, payload[0]);
        if (text) {
            cairo_text_extents_t extents;
            cairo_text_extents(cr, text, &extents);
            double baseline = MAX(top - 4, 14.0);
            cairo_set_source_rgba(cr, 0, 0, 0, 0.75);
            cairo_rectangle(cr, left + extents.x_bearing - 2, baseline + extents.y_bearing - 2,
                            extents.width + 4, extents.height + 4);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_move_to(cr, left, baseline);
            cairo_show_text(cr, text);
            GST_LOG_OBJECT(overlay, "OSD label: %s", text);
        }
        tracks->boxes++;
    }
    tracks->frames++;
}
#else
static GstPadProbeReturn attach_boxes(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Tracks *tracks = user;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    if (!batch)
        return GST_PAD_PROBE_OK;

    for (GList *item = batch->frame_meta_list; item; item = item->next) {
        NvDsFrameMeta *frame = item->data;
        GBytes *data = take(tracks, frame->buf_pts);
        if (!data)
            continue;

        gsize size;
        const guint8 *payload = g_bytes_get_data(data, &size);
        NvDsDisplayMeta *display = NULL;
        for (gsize offset = 1; offset < size;) {
            const guint8 *record = payload + offset;
            gsize span = record_span(record, size - offset, payload[0]);
            offset += span;
            guint16 left = GST_READ_UINT16_BE(record + 10);
            guint16 top = GST_READ_UINT16_BE(record + 12);
            guint16 right = GST_READ_UINT16_BE(record + 14);
            guint16 bottom = GST_READ_UINT16_BE(record + 16);
            if (right <= left || bottom <= top)
                continue;

            if (!display || display->num_rects == MAX_ELEMENTS_IN_DISPLAY_META) {
                display = nvds_acquire_display_meta_from_pool(batch);
                if (!display)
                    break;
                nvds_add_display_meta_to_frame(frame, display);
            }

            float x_scale = frame->source_frame_width / 65535.0f;
            float y_scale = frame->source_frame_height / 65535.0f;
            NvOSD_RectParams *box = &display->rect_params[display->num_rects++];
            *box = (NvOSD_RectParams){
                .left = left * x_scale, .top = top * y_scale,
                .width = (right - left) * x_scale, .height = (bottom - top) * y_scale,
                .border_width = 2, .border_color = {0.2, 1.0, 0.3, 1.0}
            };
            gchar *text = record_label(record, span, payload[0]);
            if (text) {
                NvOSD_TextParams *label = &display->text_params[display->num_labels++];
                *label = (NvOSD_TextParams){
                    .display_text = text,
                    .x_offset = (guint)box->left, .y_offset = MAX(0, (int)box->top - 16),
                    .font_params = {.font_name = "Sans", .font_size = 12, .font_color = {1, 1, 1, 1}},
                    .set_bg_clr = 1, .text_bg_clr = {0, 0, 0, 0.75}
                };
                GST_LOG_OBJECT(pad, "OSD label: %s", text);
            }
            tracks->boxes++;
        }
        tracks->frames++;
        g_bytes_unref(data);
    }
    return GST_PAD_PROBE_OK;
}
#endif

static void add_probe(GstElement *pipeline, const char *name, const char *pad_name,
                      GstPadProbeCallback callback, Tracks *tracks)
{
    GstElement *element = gst_bin_get_by_name(GST_BIN(pipeline), name);
    GstPad *pad = gst_element_get_static_pad(element, pad_name);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, callback, tracks, NULL);
    gst_object_unref(pad);
    gst_object_unref(element);
}

typedef struct {
    GMainLoop *loop;
    int result;
} Run;

static gboolean stop(gpointer data)
{
    Run *run = data;
    g_main_loop_quit(run->loop);
    return G_SOURCE_CONTINUE;
}

static gboolean bus_message(GstBus *bus, GstMessage *message, gpointer data)
{
    Run *run = data;
    switch (GST_MESSAGE_TYPE(message)) {
    case GST_MESSAGE_ERROR: {
        GError *error = NULL;
        gchar *debug = NULL;
        gst_message_parse_error(message, &error, &debug);
        g_printerr("%s: %s\n%s\n", GST_OBJECT_NAME(message->src), error->message, debug ? debug : "");
        g_clear_error(&error);
        g_free(debug);
        run->result = 1;
        stop(run);
        break;
    }
    case GST_MESSAGE_EOS:
        stop(run);
        break;
    default:
        break;
    }
    return G_SOURCE_CONTINUE;
}

static gchar *pipeline_value(const char *text)
{
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_STRING);
    g_value_set_static_string(&value, text);
    gchar *serialized = gst_value_serialize(&value);
    g_value_unset(&value);
    return serialized;
}

#ifndef TRACKER_SOFTWARE
static gchar *sender_description(char **argv)
{
    g_autofree gchar *uri = pipeline_value(argv[2]);
    g_autofree gchar *detector = pipeline_value(argv[3]);
    g_autofree gchar *tracker_library = pipeline_value(argv[4]);
    g_autofree gchar *tracker_config = pipeline_value(argv[5]);
    g_autofree gchar *location = pipeline_value(argv[6]);
    g_autofree gchar *loop = pipeline_value(argv[7]);
    return g_strdup_printf(
        "nvurisrcbin name=input uri=%s disable-audio=true file-loop=%s ! queue ! mux.sink_0 "
        "nvstreammux name=mux batch-size=1 ! nvinfer name=detector batch-size=1 config-file-path=%s "
        "! nvtracker name=tracker ll-lib-file=%s ll-config-file=%s tracker-width=640 tracker-height=480 "
        "! nvvideoconvert ! video/x-raw(memory:NVMM),format=NV12 "
        "! nvv4l2h264enc copy-timestamp=true insert-sps-pps=true idrinterval=30 iframeinterval=30 "
        "! h264parse config-interval=-1 ! video/x-h264,stream-format=byte-stream,alignment=au "
        "! identity name=sei_injection_probe ! clocksync "
        "! rtspclientsink location=%s protocols=udp latency=150",
        uri, loop, detector, tracker_library, tracker_config, location);
}
#endif

static gchar *receiver_description(char **argv)
{
    g_autofree gchar *location = pipeline_value(argv[2]);
    return g_strdup_printf(
        "rtspsrc name=input location=%s protocols=udp latency=150 ! rtph264depay "
        "! h264parse ! video/x-h264,alignment=au ! identity name=sei_extraction_probe "
#ifdef TRACKER_SOFTWARE
        "! avdec_h264 ! videoconvert ! cairooverlay name=osd ! %s", location, argv[3]);
#else
        "! nvv4l2decoder ! queue ! mux.sink_0 "
        "nvstreammux name=mux batch-size=1 "
        "! nvvideoconvert ! video/x-raw(memory:NVMM),format=RGBA "
        "! nvdsosd name=osd process-mode=1 display-text=true ! %s", location, argv[3]);
#endif
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
#ifdef TRACKER_SOFTWARE
    const gboolean sender = FALSE;
#else
    gboolean sender = argc == 8 && strcmp(argv[1], "sender") == 0;
#endif
    if (!sender && !(argc == 4 && strcmp(argv[1], "receiver") == 0))
        return 2;

    const char *mux_setting = g_getenv("USE_NEW_NVSTREAMMUX");
#ifdef TRACKER_SOFTWARE
    g_autofree gchar *description = receiver_description(argv);
#else
    g_autofree gchar *description = sender ? sender_description(argv) : receiver_description(argv);
#endif
    g_print("%s application (C source: %s):\n", sender ? "Sender" : "Receiver", __FILE__);
    for (int i = 0; i < argc; ++i) {
        g_autofree gchar *argument = g_shell_quote(argv[i]);
        g_print("%s%s", i ? " " : "", argument);
    }
    g_print("\n");
    g_print("%s pipeline (USE_NEW_NVSTREAMMUX=%s):\n%s\n",
            sender ? "Sender" : "Receiver", mux_setting ? mux_setting : "(unset)", description);
#ifdef TRACKER_SOFTWARE
    g_print("Application hooks: sei_extraction_probe:src -> read_sei(); osd:draw -> draw_boxes()\n");
#else
    g_print("Application probes: %s\n",
            sender ? "tracker:src -> capture_tracks(); sei_injection_probe:src -> insert_sei()"
                   : "sei_extraction_probe:src -> read_sei(); osd:sink -> attach_boxes()");
#endif

    GError *error = NULL;
    GstElement *pipeline = gst_parse_launch(description, &error);
    if (error || !pipeline) {
        g_printerr("Could not create pipeline: %s\n", error ? error->message : "unknown error");
        g_clear_error(&error);
        if (pipeline)
            gst_object_unref(pipeline);
        return 1;
    }

    Tracks tracks = {.pending = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free,
                                                     (GDestroyNotify)g_bytes_unref)};
    g_mutex_init(&tracks.lock);
#ifdef TRACKER_SOFTWARE
    add_probe(pipeline, "sei_extraction_probe", "src", read_sei, &tracks);
    GstElement *overlay = gst_bin_get_by_name(GST_BIN(pipeline), "osd");
    g_signal_connect(overlay, "caps-changed", G_CALLBACK(overlay_caps), &tracks);
    g_signal_connect(overlay, "draw", G_CALLBACK(draw_boxes), &tracks);
    gst_object_unref(overlay);
#else
    if (sender) {
        add_probe(pipeline, "tracker", "src", capture_tracks, &tracks);
        add_probe(pipeline, "sei_injection_probe", "src", insert_sei, &tracks);
    } else {
        add_probe(pipeline, "sei_extraction_probe", "src", read_sei, &tracks);
        add_probe(pipeline, "osd", "sink", attach_boxes, &tracks);
    }
#endif

    Run run = {.loop = g_main_loop_new(NULL, FALSE)};
    GstBus *bus = gst_element_get_bus(pipeline);
    guint watch = gst_bus_add_watch(bus, bus_message, &run);
    guint interrupt = g_unix_signal_add(SIGINT, stop, &run);
    guint terminate = g_unix_signal_add(SIGTERM, stop, &run);
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE)
        g_main_loop_run(run.loop);
    else {
        while (g_main_context_iteration(NULL, FALSE))
            ;
        run.result = 1;
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    g_print("%s: %u frames with metadata, %u boxes\n",
            sender ? "Sent" : "Received", tracks.frames, tracks.boxes);
    g_source_remove(watch);
    g_source_remove(interrupt);
    g_source_remove(terminate);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    g_main_loop_unref(run.loop);
    g_hash_table_unref(tracks.pending);
    g_mutex_clear(&tracks.lock);
    return run.result;
}
