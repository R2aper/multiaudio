#include <assert.h>
#include <conio.h>
#include <iso646.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

/* ============ miniaudio ============ */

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

} output_t;

typedef struct {
  output_t *items;
  ma_uint32 count;

} output_list_t;

/* ============ miniaudio ============ */

/* ============ vn_ui ============ */

#define VN_UI_IMPLEMENTATION
#define VN_WIDGET
#include "./libs/variation-ui/vn_ui.h"

#define vn_start                                                                                   \
  do {                                                                                             \
    vn_code("screen:clear");                                                                       \
    vn_code("screen:enable_sync_output");                                                          \
  } while (0)

#define vn_end                                                                                     \
  do {                                                                                             \
    vn_code("screen:disable_sync_output");                                                         \
    vn_code("screen:flush");                                                                       \
  } while (0)

/* ============ vn_ui ============ */

typedef enum APP_STATE {
  SHOW_DEVICES = 0,
  CREATE_LOOPBACK_ON_DEVICES,
  VIBING

} APP_STATE;

typedef struct app_t {
  APP_STATE state;

  /* ============ miniaudio ============ */

  output_list_t output_list;
  ma_backend backends[1]; // Only ma_backend_wasapi
  ma_context context;
  ma_device_info *found;

  ma_device_info *devices;
  ma_uint32 device_count;

  ma_uint32 selected_count;

  ma_uint32 src_idx; // Index of default device

  ma_device capture;
  ma_bool32 capture_ready;
  ma_result result;
  ma_device src_device;

  /* ============ miniaudio ============ */

  /* ============ vn_ui ============ */

  VN_UI_WIDGET screen;
  VN_UI_LIST vn_list;

  /* ============ vn_ui ============ */

} app_t;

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

static void close_output(output_t *o) {
  if (o->has_device)
    ma_device_uninit(&o->device);
  if (o->has_rb)
    ma_pcm_rb_uninit(&o->rb);
  o->has_device = o->has_rb = MA_FALSE;
}

int main() {
  // Set console attributes
  static char out_buf[1 << 16];
  setvbuf(stdout, out_buf, _IOFBF, sizeof out_buf);
  SetConsoleOutputCP(CP_UTF8);
  vn_code("screen:save");
  vn_code("cursor:invisible");

  // ================ Colors ================

  char *color_fg = vn_color("#89b4fa", 'f');
  char *color_fg_current = vn_color("#abe9b3", 'f');
  char *color_fg_selected = vn_color("#f38ba8", 'f');
  char *color_bg = vn_color("#1e1d2d", 'b');

  // ================ Colors ================

  // ================ Init miniaudio ================

  app_t a = {0};
  a.backends[0] = ma_backend_wasapi;
  a.src_idx = (ma_uint32)(-1);
  a.capture_ready = MA_FALSE;

  if (ma_context_init(a.backends, 1, NULL, &a.context) != MA_SUCCESS) {
    fprintf(stderr, "main: Failed to initialize WASAPI!\n");
    return 1;
  }

  if (ma_context_get_devices(&a.context, &a.found, &a.device_count, NULL, NULL) != MA_SUCCESS ||
      a.device_count == 0) {
    fprintf(stderr, "main: No output device!\n");
    goto cleanup;
  }

  a.devices = (ma_device_info *)malloc(a.device_count * sizeof(*a.devices));
  if (!a.devices)
    goto cleanup;
  memcpy(a.devices, a.found, a.device_count * sizeof(*a.devices));

  // ================ Init miniaudio ================

  // ================ List ================

  a.vn_list.allow_multiple_selection = true;
  a.vn_list.base.layout = LAYOUT_CENTER;

  a.vn_list.base.has_frame = true;
  a.vn_list.base.frame.horizontal_symbol = '-';
  a.vn_list.base.frame.vertical_symbol = '|';

  strcpy(a.vn_list.base.frame.attr.color_fg, color_fg);
  strcpy(a.vn_list.base.frame.attr.color_bg, color_bg);
  strcpy(a.vn_list.base.frame.attr.text_style, vn_text_bold);

  strcpy(a.vn_list.base.default_attr.color_fg, color_fg);
  strcpy(a.vn_list.base.default_attr.color_bg, color_bg);
  strcpy(a.vn_list.base.default_attr.text_style, vn_text_bold);

  strcpy(a.vn_list.current_text_attr.color_fg, color_fg_current);
  strcpy(a.vn_list.current_text_attr.color_bg, color_bg);
  strcpy(a.vn_list.current_text_attr.text_style, vn_text_bold);

  strcpy(a.vn_list.selected_text_attr.color_fg, color_fg_selected);
  strcpy(a.vn_list.selected_text_attr.color_bg, color_bg);
  strcpy(a.vn_list.selected_text_attr.text_style, vn_text_bold);

  {
    a.vn_list.items = malloc(sizeof(vn_str) * a.device_count);
    assert(a.vn_list.items);
    a.vn_list.len = a.device_count;
    for (int i = 0; i < a.device_count; i++) {
      if (a.devices[i].isDefault)
        a.src_idx = i;

      a.vn_list.items[i].data = a.devices[i].name;
      a.vn_list.items[i].len = strlen(a.devices[i].name);
    }

    a.vn_list.len = a.device_count;
    a.vn_list.selected_items = calloc(a.device_count, sizeof(bool));
    assert(a.vn_list.selected_items);
  }

  if (a.src_idx == (ma_uint32)(-1)) {
    fprintf(stderr, "main: No default device!\n");
    goto cleanup;
  }

  // ================ List ================

  // ================ Main loop ================

  a.vn_list.base.parent = &a.screen;
  while (1) {
    vn_start;

    a.screen = get_console_attribute();
    vn_bg(' ', a.vn_list.base.default_attr, a.screen);
    vn_frame('|', '-', a.vn_list.base.frame.attr, a.screen);

    a.vn_list.base.height = a.screen.height / 2;
    a.vn_list.base.width = a.screen.width / 2;

    switch (a.state) {
    case SHOW_DEVICES:
      vn_list_draw(&a.vn_list);

      // Get user input
      if (_kbhit()) {
        char ch = _getch();
        if (ch == 's' && a.vn_list.len != 0 && a.vn_list.items)
          a.vn_list.current_item = MIN(a.vn_list.current_item + 1, a.vn_list.len - 1);
        else if (ch == 'w')
          a.vn_list.current_item = MAX(a.vn_list.current_item - 1, 0);
        else if (ch == ' ') {
          if (a.vn_list.selected_items[a.vn_list.current_item])
            a.vn_list.selected_items[a.vn_list.current_item] = false;
          else
            a.vn_list.selected_items[a.vn_list.current_item] = true;
        } else if (ch == 'q') {
          // TODO: vn_notify
          a.state = CREATE_LOOPBACK_ON_DEVICES;
          break;
        }
      }

      vn_end;

      vn_wait(0.01);
      break;

    case CREATE_LOOPBACK_ON_DEVICES:
      for (int i = 0; i < a.vn_list.len; i++)
        if (a.vn_list.selected_items[i])
          a.selected_count++;

      a.output_list.items = (output_t *)calloc(a.selected_count, sizeof(output_t));
      if (!a.output_list.items)
        goto cleanup;

      // Open outputs
      for (int i = 0; i < a.vn_list.len; i++) {
        if (!a.vn_list.selected_items[i] || i == a.src_idx)
          continue;

        const ma_device_info *info = &a.devices[i];
        output_t *o = &a.output_list.items[a.output_list.count];

        if (open_output(&a.context, info, o)) {
          a.output_list.count++;
        } else {
          fprintf(stderr, "main: Failed to open - %s\n", info->name);
          close_output(o);
        }
      }

      if (a.output_list.count == 0)
        goto cleanup;

      // Start the capture last
      // The source ID is explicitly specified
      // This ensures that if the default device changes, the capture will not
      // automatically switch to one of the outputs
      {
        ma_device_config cfg = ma_device_config_init(ma_device_type_loopback);
        cfg.capture.pDeviceID = &a.devices[a.src_idx].id;
        cfg.capture.format = FORMAT;
        cfg.capture.channels = CHANNELS;
        cfg.sampleRate = SAMPLE_RATE;
        cfg.periodSizeInMilliseconds = PERIOD_MS;
        cfg.dataCallback = capture_callback;
        cfg.pUserData = &a.output_list;

        a.result = ma_device_init(&a.context, &cfg, &a.capture);
        if (a.result != MA_SUCCESS) {
          fprintf(stderr, "main: Loopback capture error - %s!\n", ma_result_description(a.result));
          goto cleanup;
        }
        a.capture_ready = MA_TRUE;

        a.result = ma_device_start(&a.capture);
        if (a.result != MA_SUCCESS) {
          fprintf(stderr, "main: Failed to start capture: %s!\n", ma_result_description(a.result));
          goto cleanup;
        }
      }

      a.state = VIBING;
      break;

    case VIBING:
      // TODO: TUI-equalizer

      vn_end;
      break;
    }
  }

  vn_code("screen:clear");
  vn_code("screen:restore");
  vn_code("cursor:visible");

  // ================ Main loop ================

cleanup:
  free(color_bg);
  free(color_fg);
  free(color_fg_current);
  free(color_fg_selected);
  free(a.vn_list.selected_items);

  if (a.capture_ready)
    ma_device_uninit(&a.capture);

  for (int i = 0; i < a.output_list.count; i++)
    close_output(&a.output_list.items[i]);

  free(a.output_list.items);
  free(a.devices);
  ma_context_uninit(&a.context);

  return 0;
}
