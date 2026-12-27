#include <assert.h>
#include <conio.h>
#include <iso646.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#define FLAG_IMPLEMENTATION
#include "libs/flag.h/flag.h"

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

#define DEFAULT_TEXT_COLOR "#89b4fa"
#define DEFAULT_CURRENT_COLOR "#abe9b3"
#define DEFAULT_SELECTED_COLOR "#f38ba8"
#define DEFAULT_BACKGROUND_COLOR "#1e1d2d"

/* ============ vn_ui ============ */

#define VOLUME_STEP 0.05f
#define DELAY_STEP_MS 10

#include "audio.c"
#include "volume.c"

typedef struct VN_UI_MIXER {
  VN_UI_WIDGET base;
  VN_UI_TEXT muted_attr;
  VN_UI_TEXT current_attr;

  audio_t *audio_ref; // Reference to audio data
  volume_t *volumes;

  int selected_idx;
  int offset;

  bool show_help;
  char *help_msg;

} VN_UI_MIXER;

typedef enum APP_STATE {
  SHOW_DEVICES = 0,
  CREATE_LOOPBACK_ON_DEVICES,
  VIBING

} APP_STATE;

typedef struct app_t {
  APP_STATE state;

  audio_t audio;

  VN_UI_WIDGET screen;
  VN_UI_LIST vn_list;
  VN_UI_MIXER vn_mixer;

} app_t;

static ma_uint32 row_device(const VN_UI_MIXER *mx, ma_uint32 row) {
  return row == 0 ? mx->audio_ref->src_idx : mx->audio_ref->output_list.items[row - 1].dev_idx;
}

// NOTE: this function modify mx->audio_ref ;)
bool volume_init(VN_UI_MIXER *mx) {
  mx->volumes = (volume_t *)calloc(mx->audio_ref->output_list.count + 1, sizeof(volume_t));

  if (!mx->volumes) {
    fprintf(stderr, "volume_init: Malloc failed!\n");
    return false;
  }

  for (ma_uint32 row = 0; row <= mx->audio_ref->output_list.count; row++)
    volume_open(&mx->volumes[row], mx->audio_ref->devices.data[row_device(mx, row)].id.wasapi);

  return true;
}

void vn_mixer_draw(VN_UI_MIXER *mx) {
  if (!mx)
    return;

  const int BAR_LEN = 20;
  const int ITEM_H = 3;

  VN_UI_WIDGET content = vn_widget_begin(&mx->base); /* resolve + bg + frame */
  int cols = content.width;
  if (cols <= 0 || content.height <= 0)
    return;

  vn_gotoxy(content.abs_pos[0], content.abs_pos[1] + content.height - 1);
  print_fit((char *)mx->help_msg, cols, mx->base.default_attr);

  int avail = content.height - 1;
  if (avail <= 0)
    return;

  int total = (int)mx->audio_ref->output_list.count + 1; // source + outputs
  int visible = MAX(1, (avail + 1) / ITEM_H);

  // Scroll
  if (mx->selected_idx < mx->offset)
    mx->offset = mx->selected_idx;
  if (mx->selected_idx >= mx->offset + visible)
    mx->offset = mx->selected_idx - visible + 1;
  mx->offset = MAX(0, MIN(mx->offset, total - visible));

  for (int n = 0; n < visible && mx->offset + n < total; n++) {
    int row = mx->offset + n;
    int line = n * ITEM_H;

    float level = 0;
    bool muted = false;
    bool ok = volume_get(&mx->volumes[row], &level, &muted);
    const char *device_name = mx->audio_ref->devices.data[row_device(mx, row)].name;

    VN_UI_TEXT *style = &mx->base.default_attr;
    if (mx->selected_idx == row)
      style = &mx->current_attr;
    else if (muted)
      style = &mx->muted_attr;

    char buf[1024];

    if (row == 0) {
      snprintf(buf, sizeof(buf), "%s%s (source)", row == mx->selected_idx ? "< " : "  ",
               device_name);
    } else {
      output_t *o = &mx->audio_ref->output_list.items[row - 1];
      snprintf(buf, sizeof(buf), "%s%s  [delay +%ld ms, buf %ld ms]",
               row == mx->selected_idx ? "< " : "  ", device_name, o->delay_ms, o->fill_ms);
    }
    vn_gotoxy(content.abs_pos[0], content.abs_pos[1] + line);
    print_fit(buf, cols, *style);

    if (line + 1 >= avail)
      break;

    vn_gotoxy(content.abs_pos[0] + 2, content.abs_pos[1] + line + 1);
    if (!ok) {
      print_fit("unavailable", cols - 2, mx->muted_attr);
      continue;
    }

    int filled = (int)(level * BAR_LEN + VOLUME_STEP);
    int pos = snprintf(buf, sizeof(buf), "[");
    for (int i = 0; i < BAR_LEN; i++)
      buf[pos++] = i < filled ? '#' : '.';
    snprintf(buf + pos, sizeof(buf) - pos, "] %d%% %s", (int)(level * 100 + VOLUME_STEP),
             muted ? "MUTE" : "");
    print_fit(buf, cols - 2, *style);
  }

  // `^` `v`
  if (mx->base.has_frame && cols >= 2) {
    int x = mx->base.abs_pos[0] + mx->base.width - 2;
    if (mx->offset > 0) {
      vn_gotoxy(x, mx->base.abs_pos[1]);
      vn_print("^", mx->base.frame.attr);
    }
    if (mx->offset + visible < total) {
      vn_gotoxy(x, mx->base.abs_pos[1] + mx->base.height - 1);
      vn_print("v", mx->base.frame.attr);
    }
  }
}

bool tui_init(app_t *a, char *color_fg, char *color_fg_current, char *color_fg_selected,
              char *color_bg) {
  a->vn_list.allow_multiple_selection = true;
  a->vn_list.base.layout = LAYOUT_CENTER;

  a->vn_list.base.has_frame = true;
  a->vn_list.base.frame.horizontal_symbol = '-';
  a->vn_list.base.frame.vertical_symbol = '|';

  snprintf(a->vn_list.base.frame.attr.color_fg, sizeof(a->vn_list.base.frame.attr.color_fg), "%s",
           color_fg);
  snprintf(a->vn_list.base.frame.attr.color_bg, sizeof(a->vn_list.base.frame.attr.color_bg), "%s",
           color_bg);
  snprintf(a->vn_list.base.frame.attr.text_style, sizeof(a->vn_list.base.frame.attr.text_style),
           "%s", vn_text_bold);

  snprintf(a->vn_list.base.default_attr.color_fg, sizeof(a->vn_list.base.default_attr.color_fg),
           "%s", color_fg);
  snprintf(a->vn_list.base.default_attr.color_bg, sizeof(a->vn_list.base.default_attr.color_bg),
           "%s", color_bg);
  snprintf(a->vn_list.base.default_attr.text_style, sizeof(a->vn_list.base.default_attr.text_style),
           "%s", vn_text_bold);

  snprintf(a->vn_list.current_text_attr.color_fg, sizeof(a->vn_list.current_text_attr.color_fg),
           "%s", color_fg_current);
  snprintf(a->vn_list.current_text_attr.color_bg, sizeof(a->vn_list.current_text_attr.color_bg),
           "%s", color_bg);
  snprintf(a->vn_list.current_text_attr.text_style, sizeof(a->vn_list.current_text_attr.text_style),
           "%s", vn_text_bold);

  snprintf(a->vn_list.selected_text_attr.color_fg, sizeof(a->vn_list.selected_text_attr.color_fg),
           "%s", color_fg_selected);
  snprintf(a->vn_list.selected_text_attr.color_bg, sizeof(a->vn_list.selected_text_attr.color_bg),
           "%s", color_bg);
  snprintf(a->vn_list.selected_text_attr.text_style,
           sizeof(a->vn_list.selected_text_attr.text_style), "%s", vn_text_bold);

  snprintf(a->vn_mixer.current_attr.color_fg, sizeof(a->vn_mixer.current_attr.color_fg), "%s",
           color_fg_current);
  snprintf(a->vn_mixer.current_attr.color_bg, sizeof(a->vn_mixer.current_attr.color_bg), "%s",
           color_bg);
  snprintf(a->vn_mixer.current_attr.text_style, sizeof(a->vn_mixer.current_attr.text_style), "%s",
           vn_text_bold);

  snprintf(a->vn_mixer.muted_attr.color_fg, sizeof(a->vn_mixer.muted_attr.color_fg), "%s",
           color_fg_selected);
  snprintf(a->vn_mixer.muted_attr.color_bg, sizeof(a->vn_mixer.muted_attr.color_bg), "%s",
           color_bg);
  snprintf(a->vn_mixer.muted_attr.text_style, sizeof(a->vn_mixer.muted_attr.text_style), "%s",
           vn_text_bold);

  {
    a->vn_list.items = malloc(sizeof(vn_str) * a->audio.devices.size);
    assert(a->vn_list.items);
    a->vn_list.len = a->audio.devices.size;
    for (int i = 0; i < a->audio.devices.size; i++) {
      if (a->audio.devices.data[i].isDefault)
        a->audio.src_idx = i;

      a->vn_list.items[i].data = a->audio.devices.data[i].name;
      a->vn_list.items[i].len = strlen(a->audio.devices.data[i].name);
    }

    a->vn_list.len = a->audio.devices.size;
    a->vn_list.selected_items = calloc(a->audio.devices.size, sizeof(bool));
    assert(a->vn_list.selected_items);
  }

  if (a->audio.src_idx == (ma_uint32)(-1)) {
    fprintf(stderr, "init_tui: No default output device!\n");
    return false;
  }

  a->vn_list.show_help = true;
  a->vn_list.help_msg = "[w/s]/[k/j] select | [space] set-unset device | [y] accept | [q] quit";

  a->vn_mixer.show_help = true;
  a->vn_mixer.help_msg = "[w/s]/[k/j] select | [a/d] change volume | [m] mute | [x] mute all | "
                         "[,/.] delay | [r] reset | [q] quit";

  a->vn_mixer.audio_ref = &a->audio;
  a->vn_mixer.base = a->vn_list.base;

  return true;
}

static volatile LONG g_quit = 0;
static volatile LONG g_done = 0;

static BOOL WINAPI on_console_ctrl(DWORD type) {
  InterlockedExchange(&g_quit, 1);
  if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT)
    while (!g_done)
      Sleep(10);

  return TRUE;
}

void usage(FILE *file) {
  fprintf(file, "multiaudio: Stream audio to N devices\n");
  fprintf(file, "Usage: multiaudio [OPTIONS]\n");

  fprintf(file, "\nOPTIONS:\n");
  flag_print_options(file);
}

int main(int argc, char **argv) {
  // Set console attributes
  static char out_buf[1 << 16];
  setvbuf(stdout, out_buf, _IOFBF, sizeof out_buf);
  SetConsoleOutputCP(CP_UTF8);
  vn_code("screen:save");
  vn_code("cursor:invisible");

  char *color_fg = NULL;
  char *color_bg = NULL;
  char *color_fg_current = NULL;
  char *color_fg_selected = NULL;

  flag_str_var(&color_fg, "-color-fg", DEFAULT_TEXT_COLOR, "Foreground color");
  flag_str_var(&color_bg, "-color-bg", DEFAULT_BACKGROUND_COLOR, "Background color");
  flag_str_var(&color_fg_current, "-color-fg-current", DEFAULT_CURRENT_COLOR,
               "Foreground color for current item");
  flag_str_var(&color_fg_selected, "-color-fg-selected", DEFAULT_SELECTED_COLOR,
               "Foreground color for selected item");

  uint64_t *buffer_ms =
      flag_uint64("-buffer-ms", 25, "Reserve per output, ms (lower = less latency, may crackle)");

  bool *help_flag = flag_bool("-help", false, "Show help message");

  if (!flag_parse(argc, argv)) {
    usage(stderr);
    flag_print_error(stderr);
    return 1;
  }

  if (*help_flag) {
    usage(stdout);
    return 0;
  }

  color_fg = vn_color(color_fg, 'f');
  color_bg = vn_color(color_bg, 'b');
  color_fg_current = vn_color(color_fg_current, 'f');
  color_fg_selected = vn_color(color_fg_selected, 'f');

  // Init miniaudio
  app_t a = {0};
  if (!audio_init(&a.audio))
    goto cleanup;
  a.audio.buffer_ms = (ma_uint32)MIN(*buffer_ms, 500);

  // Init list

  if (!tui_init(&a, color_fg, color_fg_current, color_fg_selected, color_bg))
    goto cleanup;

  // ================ Main loop ================

  a.vn_list.base.parent = &a.screen;
  a.vn_mixer.base.parent = &a.screen;
  while (!g_quit) {
    vn_start;

    a.screen = get_console_attribute();
    vn_bg(' ', a.vn_list.base.default_attr, a.screen);
    vn_frame('|', '-', a.vn_list.base.frame.attr, a.screen);

    a.vn_list.base.height = a.screen.height;
    a.vn_list.base.width = a.screen.width;

    a.vn_mixer.base.height = a.screen.height;
    a.vn_mixer.base.width = a.screen.width;

    switch (a.state) {
    case SHOW_DEVICES:
      vn_list_draw(&a.vn_list);

      // Get user input
      if (_kbhit()) {
        char ch = _getch();
        if ((ch == 's' || ch == 'j') && a.vn_list.len != 0 && a.vn_list.items)
          a.vn_list.current_item = MIN(a.vn_list.current_item + 1, a.vn_list.len - 1);
        else if ((ch == 'w' || ch == 'k'))
          a.vn_list.current_item = MAX(a.vn_list.current_item - 1, 0);
        else if (ch == ' ') {
          if (a.vn_list.selected_items[a.vn_list.current_item])
            a.vn_list.selected_items[a.vn_list.current_item] = false;
          else
            a.vn_list.selected_items[a.vn_list.current_item] = true;
        } else if (ch == 'q') {
          g_quit = 1;
        } else if (ch == 'y') {
          a.state = CREATE_LOOPBACK_ON_DEVICES;
          break;
        }
      }

      vn_end;

      vn_wait(0.01);
      break;

    case CREATE_LOOPBACK_ON_DEVICES:
      if (!create_loopback(&a.audio, a.vn_list.selected_items))
        goto cleanup;

      if (!volume_init(&a.vn_mixer))
        goto cleanup;

      a.state = VIBING;
      break;

    case VIBING:

      vn_mixer_draw(&a.vn_mixer);

      volume_t *v = &a.vn_mixer.volumes[a.vn_mixer.selected_idx];
      float level;
      bool muted;

      // TODO: Come up with better use input system
      if (_kbhit()) {
        char ch = _getch();
        if (ch == 'q')
          g_quit = 1;
        else if ((ch == 'w' || ch == 'k') && a.vn_mixer.selected_idx > 0)
          a.vn_mixer.selected_idx--;
        else if ((ch == 's' || ch == 'j') && a.vn_mixer.selected_idx < a.audio.output_list.count)
          a.vn_mixer.selected_idx++;
        else if ((ch == 'a' || ch == 'd') && volume_get(v, &level, &muted))
          volume_set(v, level + (ch == 'd' ? VOLUME_STEP : -VOLUME_STEP));
        else if (ch == 'm' && volume_get(v, &level, &muted))
          volume_set_mute(v, !muted);
        else if ((ch == ',' || ch == '.') && a.vn_mixer.selected_idx > 0)
          output_add_delay(&a.audio.output_list.items[a.vn_mixer.selected_idx - 1],
                           ch == '.' ? DELAY_STEP_MS : -DELAY_STEP_MS);
        else if (ch == 'r')
          volume_restore(v);
        else if (ch == 'x') {
          bool any_on = false;
          for (ma_uint32 i = 0; i <= a.audio.output_list.count; i++)
            if (volume_get(&a.vn_mixer.volumes[i], &level, &muted) && !muted)
              any_on = true;
          for (ma_uint32 i = 0; i <= a.audio.output_list.count; i++)
            volume_set_mute(&a.vn_mixer.volumes[i], any_on);
        }
      }

      vn_end;
      break;
    }
  }

  vn_code("screen:clear");

  // ================ Main loop ================

cleanup:
  vn_code("screen:restore");
  vn_code("cursor:visible");

  free(color_bg);
  free(color_fg);
  free(color_fg_current);
  free(color_fg_selected);
  free(a.vn_list.selected_items);

  if (a.vn_mixer.volumes)
    for (ma_uint32 row = 0; row <= a.audio.output_list.count; row++)
      volume_close(&a.vn_mixer.volumes[row]);

  free(a.vn_mixer.volumes);
  volume_destory();

  audio_free(&a.audio);
  InterlockedExchange(&g_done, 1);

  return 0;
}
