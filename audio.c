#include <stdbool.h>

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "./libs/miniaudio/miniaudio.h"

#define FORMAT ma_format_f32
#define CHANNELS 2
#define SAMPLE_RATE 48000
#define CAPTURE_PERIOD_MS 10       // Shared-mode loopback delivers ~10 ms packets anyway
#define PLAYBACK_PERIOD_FRAMES 128 // Ask for the smallest engine period (IAudioClient3)

#define MS_TO_FRAMES(ms) ((ms) * SAMPLE_RATE / 1000)
#define DEFAULT_BUFFER_MS 25         // Reserve in ring buffer before play
#define OVERFLOW_MS 60               // Above target + this: hard skip
#define MAX_DELAY_MS 700             // Per-output extra delay limit
#define RB_FRAMES MS_TO_FRAMES(1000) // Ring buffer capacity
#define MAX_CORRECTION_HZ 240        // Drift correction limit, +-0.5 %

typedef struct {
  ma_device device;
  ma_pcm_rb rb;
  ma_bool32 primed;
  ma_bool32 has_rb;
  ma_bool32 has_device;
  ma_uint32 dev_idx; // Index in app_t.devices

  ma_linear_resampler resampler; // Compensates clock drift without clicks
  ma_bool32 has_resampler;
  float avg_fill;          // Smoothed ring buffer level, frames
  ma_uint32 rate_in;       // Current resampler input rate
  ma_uint32 applied_delay; // Delay the audio thread currently uses, ms
  ma_uint32 buffer_ms;     // Base reserve
  volatile LONG delay_ms;  // Extra delay, written by UI thread
  volatile LONG fill_ms;   // Buffer level, read by UI thread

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

  ma_uint32 buffer_ms; // Base reserve for every output, 0 = default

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
  if (o->has_resampler)
    ma_linear_resampler_uninit(&o->resampler, NULL);
  o->has_device = o->has_rb = o->has_resampler = MA_FALSE;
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

void output_add_delay(output_t *o, int step_ms) {
  LONG v = o->delay_ms + step_ms;
  v = v < 0 ? 0 : v > MAX_DELAY_MS ? MAX_DELAY_MS : v;
  InterlockedExchange(&o->delay_ms, v);
}

// Playback: each device reads its own buffer at its own pace
// Miniaudio pre-fills the output buffer with silence
static void playback_callback(ma_device *device, void *out, const void *in, ma_uint32 frameCount) {
  output_t *o = (output_t *)device->pUserData;
  ma_uint32 bpf = ma_get_bytes_per_frame(FORMAT, CHANNELS);
  ma_uint32 available = ma_pcm_rb_available_read(&o->rb);
  ma_uint32 delay = (ma_uint32)o->delay_ms;
  ma_uint32 done = 0;
  (void)in;

  // The reserve must cover this request plus one capture packet
  ma_uint32 base = MS_TO_FRAMES(o->buffer_ms);
  ma_uint32 floor_frames = frameCount + MS_TO_FRAMES(CAPTURE_PERIOD_MS) / 2;
  if (base < floor_frames)
    base = floor_frames;
  ma_uint32 target = base + MS_TO_FRAMES(delay);

  if (delay != o->applied_delay) {
    if (delay > o->applied_delay)
      o->primed = MA_FALSE; // Play silence until the longer reserve is filled
    else if (available > target)
      ma_pcm_rb_seek_read(&o->rb, available - target), available = target;
    o->applied_delay = delay;
    o->avg_fill = (float)target;
  }

  if (!o->primed) {
    if (available < target)
      return;
    // Start exactly at target, so no hidden latency is left in the buffer
    ma_pcm_rb_seek_read(&o->rb, available - target);
    available = target;
    o->avg_fill = (float)target;
    o->primed = MA_TRUE;
  } else if (available > target + MS_TO_FRAMES(OVERFLOW_MS)) {
    ma_pcm_rb_seek_read(&o->rb, available - target);
    available = target;
    o->avg_fill = (float)target;
  }

  // The devices' clocks drift apart: nudge the playback speed towards target
  o->avg_fill += ((float)available - o->avg_fill) * 0.02f;
  float corr = (o->avg_fill - (float)target) * 0.25f;
  corr = corr > MAX_CORRECTION_HZ    ? MAX_CORRECTION_HZ
         : corr < -MAX_CORRECTION_HZ ? -MAX_CORRECTION_HZ
                                     : corr;
  ma_uint32 rate_in = (ma_uint32)((int)SAMPLE_RATE + (int)corr);
  if (rate_in != o->rate_in &&
      ma_linear_resampler_set_rate(&o->resampler, rate_in, SAMPLE_RATE) == MA_SUCCESS)
    o->rate_in = rate_in;

  InterlockedExchange(&o->fill_ms, (LONG)(o->avg_fill * 1000 / SAMPLE_RATE));

  while (done < frameCount) {
    ma_uint32 n = RB_FRAMES;
    void *src;

    if (ma_pcm_rb_acquire_read(&o->rb, &n, &src) != MA_SUCCESS || n == 0) {
      o->primed = MA_FALSE;
      break;
    }

    ma_uint64 used = n;
    ma_uint64 made = frameCount - done;
    ma_result r = ma_linear_resampler_process_pcm_frames(&o->resampler, src, &used,
                                                         (ma_uint8 *)out + done * bpf, &made);
    ma_pcm_rb_commit_read(&o->rb, (ma_uint32)used);
    if (r != MA_SUCCESS || (used == 0 && made == 0))
      break;
    done += (ma_uint32)made;
  }
}

static ma_bool32 open_output(ma_context *context, const ma_device_info *info, output_t *o) {
  if (ma_pcm_rb_init(FORMAT, CHANNELS, RB_FRAMES, NULL, NULL, &o->rb) != MA_SUCCESS)
    return MA_FALSE;

  o->has_rb = MA_TRUE;

  ma_linear_resampler_config rcfg =
      ma_linear_resampler_config_init(FORMAT, CHANNELS, SAMPLE_RATE, SAMPLE_RATE);
  rcfg.lpfOrder = 0; // Ratio is ~1:1, filtering would only add delay and color
  if (ma_linear_resampler_init(&rcfg, NULL, &o->resampler) != MA_SUCCESS)
    return MA_FALSE;

  o->has_resampler = MA_TRUE;
  o->rate_in = SAMPLE_RATE;

  ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
  cfg.playback.pDeviceID = &info->id;
  cfg.playback.format = FORMAT;
  cfg.playback.channels = CHANNELS;
  cfg.sampleRate = SAMPLE_RATE;
  cfg.periodSizeInFrames = PLAYBACK_PERIOD_FRAMES;
  cfg.dataCallback = playback_callback;
  cfg.pUserData = o;

  cfg.periods = 2;
  cfg.performanceProfile = ma_performance_profile_low_latency;
  cfg.noFixedSizedCallback = MA_TRUE;           // No extra intermediary buffer in miniaudio
  cfg.wasapi.usage = ma_wasapi_usage_pro_audio; // MMCSS: fewer dropouts

  if (ma_device_init(context, &cfg, &o->device) != MA_SUCCESS)
    return MA_FALSE;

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
    o->primed = MA_FALSE;
    o->applied_delay = 0;
    o->delay_ms = 0;
    o->buffer_ms = au->buffer_ms ? au->buffer_ms : DEFAULT_BUFFER_MS;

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
    cfg.periodSizeInMilliseconds = CAPTURE_PERIOD_MS;
    cfg.noFixedSizedCallback = MA_TRUE;
    cfg.wasapi.usage = ma_wasapi_usage_pro_audio;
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
