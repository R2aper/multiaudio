#include <assert.h>
#include <conio.h>
#include <iso646.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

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
#define CURRENT_COLOR "#abe9b3"
#define SELECTED_COLOR "#f38ba8"
#define BACKGROUND_COLOR "#1e1d2d"

/* ============ vn_ui ============ */

#include "audio.c"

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

} app_t;

bool tui_init(app_t *a, char *color_fg, char *color_fg_current, char *color_fg_selected,
              char *color_bg) {
  a->vn_list.allow_multiple_selection = true;
  a->vn_list.base.layout = LAYOUT_CENTER;

  a->vn_list.base.has_frame = true;
  a->vn_list.base.frame.horizontal_symbol = '-';
  a->vn_list.base.frame.vertical_symbol = '|';

  strcpy(a->vn_list.base.frame.attr.color_fg, color_fg);
  strcpy(a->vn_list.base.frame.attr.color_bg, color_bg);
  strcpy(a->vn_list.base.frame.attr.text_style, vn_text_bold);

  strcpy(a->vn_list.base.default_attr.color_fg, color_fg);
  strcpy(a->vn_list.base.default_attr.color_bg, color_bg);
  strcpy(a->vn_list.base.default_attr.text_style, vn_text_bold);

  strcpy(a->vn_list.current_text_attr.color_fg, color_fg_current);
  strcpy(a->vn_list.current_text_attr.color_bg, color_bg);
  strcpy(a->vn_list.current_text_attr.text_style, vn_text_bold);

  strcpy(a->vn_list.selected_text_attr.color_fg, color_fg_selected);
  strcpy(a->vn_list.selected_text_attr.color_bg, color_bg);
  strcpy(a->vn_list.selected_text_attr.text_style, vn_text_bold);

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

  return true;
}

int main() {
  // Set console attributes
  static char out_buf[1 << 16];
  setvbuf(stdout, out_buf, _IOFBF, sizeof out_buf);
  SetConsoleOutputCP(CP_UTF8);
  vn_code("screen:save");
  vn_code("cursor:invisible");

  // Init miniaudio
  app_t a = {0};
  if (!audio_init(&a.audio))
    goto cleanup;

  // Init list

  // TODO: Get colors from user
  char *color_fg = vn_color(DEFAULT_TEXT_COLOR, 'f');
  char *color_fg_current = vn_color(CURRENT_COLOR, 'f');
  char *color_fg_selected = vn_color(SELECTED_COLOR, 'f');
  char *color_bg = vn_color(BACKGROUND_COLOR, 'b');
  if (!tui_init(&a, color_fg, color_fg_current, color_fg_selected, color_bg))
    goto cleanup;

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
      if (!create_loopback(&a.audio, a.vn_list.selected_items))
        goto cleanup;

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

  audio_free(&a.audio);

  return 0;
}
