#include <stdbool.h>

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "./libs/miniaudio/miniaudio.h"

#define FORMAT ma_format_f32
#define CHANNELS 2
#define SAMPLE_RATE 48000
#define PERIOD_MS 10

#define MS_TO_FRAMES(ms) ((ms) * SAMPLE_RATE / 1000)
#define TARGET_FRAMES MS_TO_FRAMES(100) // Reserve before play
#define MAX_FRAMES MS_TO_FRAMES(250)
#define RB_FRAMES MS_TO_FRAMES(1000) // Ring buffer capacity

typedef struct {
  ma_device device;
  ma_pcm_rb rb;
  ma_bool32 primed;
  ma_bool32 has_rb;
  ma_bool32 has_device;
  ma_uint32 dev_idx; // Index in app_t.devices

} output_t;

typedef struct {
  output_t *items;
  ma_uint32 count;

} output_list_t;

typedef struct devices_t {
  ma_device_info *data;
  ma_uint32 size;

} devices_t;

typedef struct audio_t {
  ma_backend backends[1]; // Only ma_backend_wasapi
  ma_context context;

  ma_uint32 selected_count;
  output_list_t output_list; // Selected devices
  ma_device_info *found;

  devices_t devices; // Output devices

  ma_uint32 src_idx;    // Index of default device
  ma_device src_device; // Default device

  ma_device capture; // loopback device
  ma_bool32 capture_ready;

} audio_t;

bool audio_init(audio_t *au) {
  au->backends[0] = ma_backend_wasapi;
  au->src_idx = (ma_uint32)(-1);
  au->capture_ready = MA_FALSE;

  if (ma_context_init(au->backends, 1, NULL, &au->context) != MA_SUCCESS) {
    fprintf(stderr, "audio_init: Failed to initialize WASAPI!\n");
    return false;
  }

  if (ma_context_get_devices(&au->context, &au->found, &au->devices.size, NULL, NULL) !=
          MA_SUCCESS ||
      au->devices.size == 0) {
    fprintf(stderr, "audio_init: No output device!\n");
    return false;
  }

  au->devices.data = (ma_device_info *)malloc(au->devices.size * sizeof(*au->devices.data));
  if (!au->devices.data) {
    fprintf(stderr, "audio_init: Malloc failed!\n");
    return false;
  }

  memcpy(au->devices.data, au->found, au->devices.size * sizeof(*au->devices.data));

  return true;
}

static void close_output(output_t *o) {
  if (o->has_device)
    ma_device_uninit(&o->device);
  if (o->has_rb)
    ma_pcm_rb_uninit(&o->rb);
  o->has_device = o->has_rb = MA_FALSE;
}

void audio_free(audio_t *au) {
  if (au->capture_ready)
    ma_device_uninit(&au->capture);

  for (int i = 0; i < au->output_list.count; i++)
    close_output(&au->output_list.items[i]);

  free(au->output_list.items);
  free(au->devices.data);
  ma_context_uninit(&au->context);
}

// Capture: copy the same audio to the buffer of each output
static void capture_callback(ma_device *device, void *out, const void *in, ma_uint32 frameCount) {
  output_list_t *list = (output_list_t *)device->pUserData;
  ma_uint32 bpf = ma_get_bytes_per_frame(FORMAT, CHANNELS);
  (void)out;

  for (ma_uint32 i = 0; i < list->count; i++) {
    ma_pcm_rb *rb = &list->items[i].rb;
    ma_uint32 done = 0;

    while (done < frameCount) {
      ma_uint32 n = frameCount - done;
      void *dst;

      if (ma_pcm_rb_acquire_write(rb, &n, &dst) != MA_SUCCESS || n == 0)
        break;

      memcpy(dst, (const ma_uint8 *)in + done * bpf, n * bpf);
      ma_pcm_rb_commit_write(rb, n);
      done += n;
    }
  }
}

// Playback: each device reads its own buffer at its own pace
// Miniaudio pre-fills the output buffer with silence
static void playback_callback(ma_device *device, void *out, const void *in, ma_uint32 frameCount) {
  output_t *o = (output_t *)device->pUserData;
  ma_uint32 bpf = ma_get_bytes_per_frame(FORMAT, CHANNELS);
  ma_uint32 available = ma_pcm_rb_available_read(&o->rb);
  ma_uint32 done = 0;
  (void)in;

  if (!o->primed) {
    if (available < TARGET_FRAMES)
      return;
    o->primed = MA_TRUE;
  }

  // The devices' clocks difted away
  if (available > MAX_FRAMES)
    ma_pcm_rb_seek_read(&o->rb, available - TARGET_FRAMES);

  while (done < frameCount) {
    ma_uint32 n = frameCount - done;
    void *src;

    if (ma_pcm_rb_acquire_read(&o->rb, &n, &src) != MA_SUCCESS || n == 0) {
      o->primed = MA_FALSE;
      break;
    }
    memcpy((ma_uint8 *)out + done * bpf, src, n * bpf);
    ma_pcm_rb_commit_read(&o->rb, n);
    done += n;
  }
}

static ma_bool32 open_output(ma_context *context, const ma_device_info *info, output_t *o) {
  if (ma_pcm_rb_init(FORMAT, CHANNELS, RB_FRAMES, NULL, NULL, &o->rb) != MA_SUCCESS)
    return MA_FALSE;

  o->has_rb = MA_TRUE;

  ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
  cfg.playback.pDeviceID = &info->id;
  cfg.playback.format = FORMAT;
  cfg.playback.channels = CHANNELS;
  cfg.sampleRate = SAMPLE_RATE;
  cfg.periodSizeInMilliseconds = PERIOD_MS;
  cfg.dataCallback = playback_callback;
  cfg.pUserData = o;

  if (ma_device_init(context, &cfg, &o->device) != MA_SUCCESS) {
    return MA_FALSE;
  }
  o->has_device = MA_TRUE;

  return ma_device_start(&o->device) == MA_SUCCESS;
}

bool create_loopback(audio_t *au, bool *selected_items) {
  for (int i = 0; i < au->devices.size; i++)
    if (selected_items[i])
      au->selected_count++;

  au->output_list.items = (output_t *)calloc(au->selected_count, sizeof(output_t));
  if (!au->output_list.items) {
    fprintf(stderr, "create_loopback: Malloc failed!\n");
    return false;
  }

  // Open outputs
  for (int i = 0; i < au->devices.size; i++) {
    if (!selected_items[i] || i == au->src_idx)
      continue;

    const ma_device_info *info = &au->devices.data[i];
    output_t *o = &au->output_list.items[au->output_list.count];
    o->dev_idx = i;

    if (open_output(&au->context, info, o)) {
      au->output_list.count++;
    } else {
      fprintf(stderr, "main: Failed to open - %s\n", info->name);
      close_output(o);
    }
  }

  if (au->output_list.count == 0) {
    fprintf(stderr, "create_loopback: Output list is empty!\n");
    return false;
  }

  // Start the capture last
  // The source ID is explicitly specified
  // This ensures that if the default device changes, the capture will not
  // automatically switch to one of the outputs
  {
    ma_device_config cfg = ma_device_config_init(ma_device_type_loopback);
    cfg.capture.pDeviceID = &au->devices.data[au->src_idx].id;
    cfg.capture.format = FORMAT;
    cfg.capture.channels = CHANNELS;
    cfg.sampleRate = SAMPLE_RATE;
    cfg.periodSizeInMilliseconds = PERIOD_MS;
    cfg.dataCallback = capture_callback;
    cfg.pUserData = &au->output_list;

    ma_result result = ma_device_init(&au->context, &cfg, &au->capture);
    if (result != MA_SUCCESS) {
      fprintf(stderr, "create_loopback: Loopback capture error - %s!\n",
              ma_result_description(result));
      return false;
    }

    au->capture_ready = MA_TRUE;

    result = ma_device_start(&au->capture);
    if (result != MA_SUCCESS) {
      fprintf(stderr, "create_loopback: Failed to start capture: %s!\n",
              ma_result_description(result));
      return false;
    }
  }

  return true;
}
