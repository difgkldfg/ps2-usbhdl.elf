#include <debug.h>
#include <delaythread.h>
#include <kernel.h>
#include <libpad.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"

/* ===========================================================
 * Theme and layout helpers (debug.h, 80x27 safe grid)
 * =========================================================== */

void ui_fg(uint32_t color) {
  scr_setbgcolor(UI_COL_BG);
  scr_setfontcolor(color);
}

void ui_clear(void) {
  scr_setbgcolor(UI_COL_BG);
  scr_setfontcolor(UI_COL_TEXT);
  scr_clear();
  scr_setXY(UI_LEFT_COL, UI_BODY_ROW);
}

void ui_theme_init(void) {
  init_scr();
  ui_clear();
}

void ui_clear_row(int y) {
  scr_setbgcolor(UI_COL_BG);
  scr_clearline(y);
  scr_setXY(UI_LEFT_COL, y);
}

void ui_draw_bar_row(int y, const char *text, uint32_t fg, uint32_t bg) {
  char line[UI_CONTENT_W + 1];
  size_t len = strlen(text);
  if (len > UI_CONTENT_W)
    len = UI_CONTENT_W;
  memset(line, ' ', UI_CONTENT_W);
  if (len > 0)
    memcpy(line, text, len);
  line[UI_CONTENT_W] = '\0';

  scr_setbgcolor(UI_COL_BG);
  scr_clearline(y);
  scr_setbgcolor(bg);
  scr_setfontcolor(fg);
  scr_setXY(UI_LEFT_COL, y);
  scr_printf("%s", line);
  scr_setbgcolor(UI_COL_BG);
}

void ui_draw_rule(int y, uint32_t color) {
  char line[UI_CONTENT_W + 1];
  memset(line, '-', UI_CONTENT_W);
  line[UI_CONTENT_W] = '\0';
  scr_setbgcolor(UI_COL_BG);
  scr_clearline(y);
  scr_setfontcolor(color);
  scr_setXY(UI_LEFT_COL, y);
  scr_printf("%s", line);
}

void ui_draw_header(const char *left, const char *right) {
  char line[UI_CONTENT_W + 1];
  memset(line, ' ', UI_CONTENT_W);
  line[UI_CONTENT_W] = '\0';

  size_t llen = left ? strlen(left) : 0;
  size_t rlen = right ? strlen(right) : 0;
  if (llen > UI_CONTENT_W - 2)
    llen = UI_CONTENT_W - 2;
  if (rlen > UI_CONTENT_W - 2)
    rlen = UI_CONTENT_W - 2;

  if (llen > 0)
    memcpy(line + 1, left, llen);
  if (rlen > 0 && rlen + llen + 3 <= UI_CONTENT_W)
    memcpy(line + UI_CONTENT_W - 1 - rlen, right, rlen);

  scr_setbgcolor(UI_COL_BG);
  scr_clearline(UI_HEADER_ROW);
  scr_setbgcolor(UI_COL_BAR_BG);
  scr_setfontcolor(UI_COL_ACCENT);
  scr_setXY(UI_LEFT_COL, UI_HEADER_ROW);
  scr_printf("%s", line);
  scr_setbgcolor(UI_COL_BG);
  ui_draw_rule(UI_HEADER_SEP_ROW, UI_COL_ACCENT);
}

void ui_draw_footer(const char *hint) {
  ui_draw_rule(UI_FOOTER_SEP_ROW, UI_COL_MUTED);
  char line[UI_CONTENT_W + 1];
  memset(line, ' ', UI_CONTENT_W);
  line[UI_CONTENT_W] = '\0';
  size_t len = hint ? strlen(hint) : 0;
  if (len > UI_CONTENT_W - 2)
    len = UI_CONTENT_W - 2;
  if (len > 0)
    memcpy(line + 1, hint, len);

  scr_setbgcolor(UI_COL_BG);
  scr_clearline(UI_FOOTER_ROW);
  scr_setbgcolor(UI_COL_BAR_BG);
  scr_setfontcolor(UI_COL_MUTED);
  scr_setXY(UI_LEFT_COL, UI_FOOTER_ROW);
  scr_printf("%s", line);
  scr_setbgcolor(UI_COL_BG);
}

void ui_draw_title(int y, const char *title, uint32_t color) {
  ui_clear_row(y);
  ui_fg(color);
  scr_printf("%s", title);
  ui_fg(UI_COL_TEXT);
}

/* ===========================================================
 * Timing and controller input
 * =========================================================== */

void delay_ms(int ms) { DelayThread(ms * 1000); }

/* Pad state buffer. libpad requires 256 bytes, 64-byte aligned. */
static char pad_buf[256] __attribute__((aligned(64)));
static int pad_inited = 0;

int pad_init(void) {
  if (pad_inited)
    return 1;

  padInit(0);
  if (padPortOpen(0, 0, pad_buf) == 0)
    return 0;

  int retries = 30; /* ~3 seconds at 100 ms each */
  while (retries-- > 0) {
    int state = padGetState(0, 0);
    if (state == PAD_STATE_STABLE) {
      pad_inited = 1;
      return 1;
    }
    if (state == PAD_STATE_DISCONN)
      return 0;
    delay_ms(100);
  }
  return 0;
}

/* Snapshot currently-held buttons. Returns the active-high bitmask
 * (0 if the pad isn't readable yet within ~100 ms). Use this to
 * seed prev_pressed at menu entry so buttons held over from a
 * previous menu's confirm don't immediately re-fire here. */
static int pad_snapshot(void) {
  struct padButtonStatus pad;
  int tries = 10;
  while (tries-- > 0) {
    if (padRead(0, 0, &pad) != 0)
      return (~pad.btns) & 0xFFFF;
    delay_ms(10);
  }
  return 0;
}

void wait_for_any_button(void) {
  if (!pad_init()) {
    /* No pad — we can't notice a button press, so just block. */
    SleepThread();
    return;
  }
  int prev_pressed = pad_snapshot();
  for (;;) {
    struct padButtonStatus pad;
    if (padRead(0, 0, &pad) != 0) {
      int pressed = (~pad.btns) & 0xFFFF;
      int newly = pressed & ~prev_pressed;
      prev_pressed = pressed;
      if (newly)
        return;
    }
    delay_ms(50);
  }
}

/* ===========================================================
 * Menus and interactive prompts
 * =========================================================== */

int pick_mode(void) {
  if (!pad_init())
    return -1;

  static const char *labels[] = {
      "Install games from USB",
      "Manage installed games",
      "Exit",
  };
  static const char *descs[] = {
      "Scan /, /DVD/, /CD/ (FAT32, exFAT, split ISOs, DVD9)",
      "View installed HDL games with full sizes and delete",
      "Return to uLaunchELF / system browser",
  };
  enum { COUNT = 3 };

  int idx = 0;
  int prev_pressed = pad_snapshot();
  int menu_y = scr_getY();
  int dirty = 1;

  ui_draw_footer(" [D-pad] Move     [X] Select     [/\\] Exit");

  for (;;) {
    if (dirty) {
      int i;
      for (i = 0; i < COUNT; i++) {
        int y = menu_y + (i * 3);
        char line[UI_CONTENT_W + 1];
        snprintf(line, sizeof(line), " %c  %s", i == idx ? '>' : ' ',
                 labels[i]);
        if (i == idx)
          ui_draw_bar_row(y, line, UI_COL_TEXT, UI_COL_SEL_BG);
        else
          ui_draw_bar_row(y, line, UI_COL_TEXT, UI_COL_BG);

        ui_clear_row(y + 1);
        ui_fg(i == idx ? UI_COL_ACCENT : UI_COL_MUTED);
        scr_printf("     %s", descs[i]);
      }
      ui_fg(UI_COL_TEXT);
      dirty = 0;
    }

    struct padButtonStatus pad;
    if (padRead(0, 0, &pad) != 0) {
      int pressed = (~pad.btns) & 0xFFFF;
      int newly = pressed & ~prev_pressed;
      prev_pressed = pressed;

      if (newly & PAD_UP) {
        idx = (idx + COUNT - 1) % COUNT;
        dirty = 1;
      }
      if (newly & PAD_DOWN) {
        idx = (idx + 1) % COUNT;
        dirty = 1;
      }
      if (newly & PAD_CROSS) {
        return idx == 2 ? -1 : idx; /* 0=install, 1=manage, 2=exit */
      }
      if (newly & PAD_TRIANGLE) {
        return -1;
      }
    }
    delay_ms(50);
  }
}

int confirm_replace(const char *partition_name) {
  if (!pad_init())
    return 0; /* no controller: never overwrite silently */

  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Replace Existing Game", "Confirmation");
  ui_draw_title(UI_TITLE_ROW, "GAME ALREADY INSTALLED", UI_COL_WARN);

  ui_clear_row(UI_BODY_ROW + 1);
  ui_fg(UI_COL_TEXT);
  scr_printf("Partition:  ");
  ui_fg(UI_COL_ACCENT);
  scr_printf("%s", partition_name);

  ui_clear_row(UI_BODY_ROW + 3);
  ui_fg(UI_COL_MUTED);
  scr_printf("Replacing deletes the existing installation before copying.");

  ui_draw_bar_row(UI_BODY_ROW + 6, "  [X]  Yes, replace the existing game",
                  UI_COL_WARN, UI_COL_BAR_BG);
  ui_draw_bar_row(UI_BODY_ROW + 8, "  [O]  No, keep the existing game",
                  UI_COL_OK, UI_COL_BG);

  ui_draw_footer(" [X] Replace     [O / /\\] Keep existing");

  int prev_pressed = pad_snapshot();
  for (;;) {
    struct padButtonStatus pad;
    if (padRead(0, 0, &pad) != 0) {
      int pressed = (~pad.btns) & 0xFFFF;
      int newly = pressed & ~prev_pressed;
      prev_pressed = pressed;

      if (newly & PAD_CROSS)
        return 1;
      if (newly & (PAD_CIRCLE | PAD_TRIANGLE))
        return 0;
    }
    delay_ms(50);
  }
}

/* Auto-repeat timings and polling interval for pick_items(). */
#define UI_REPEAT_DELAY_MS 400
#define UI_REPEAT_RATE_MS 150
#define UI_POLL_MS 50

/* Cancel edge-detector state shared by ui_cancel_reset / ui_poll_cancel. */
static int cancel_prev_pressed = 0;

/* Reset to "nothing pressed": Triangle is only ever a cancel button, so
 * a Triangle held when the copy starts (e.g. pressed while the
 * partition was being created) is treated as a cancel request. */
void ui_cancel_reset(void) { cancel_prev_pressed = 0; }

int ui_poll_cancel(void) {
  struct padButtonStatus pad;
  if (padRead(0, 0, &pad) != 0) {
    int pressed = (~pad.btns) & 0xFFFF;
    int newly = pressed & ~cancel_prev_pressed;
    cancel_prev_pressed = pressed;
    if (newly & PAD_TRIANGLE)
      return 1;
  }
  return 0;
}

int countdown_or_cancel(int seconds, int danger) {
  int y = scr_getY();
  uint32_t bar_col = danger ? UI_COL_ERR : UI_COL_WARN;
  const int bar_w = 24;

  if (!pad_init()) {
    int s;
    for (s = seconds; s > 0; s--) {
      ui_clear_row(y);
      ui_fg(bar_col);
      scr_printf("Starting in %2ds  (no controller - cannot cancel)", s);
      delay_ms(1000);
    }
    scr_setXY(UI_LEFT_COL, y + 1);
    ui_fg(UI_COL_TEXT);
    return 1;
  }

  int prev_pressed = pad_snapshot();
  int ticks = seconds * (1000 / UI_POLL_MS);
  int total_ticks = ticks;
  int shown = -1;

  for (;;) {
    if (ticks <= 0)
      break;
    int secs_left = (ticks + (1000 / UI_POLL_MS) - 1) / (1000 / UI_POLL_MS);
    if (secs_left != shown) {
      int filled = total_ticks > 0 ? (ticks * bar_w) / total_ticks : 0;
      char bar[25];
      int i;
      for (i = 0; i < bar_w; i++)
        bar[i] = (i < filled) ? '#' : '-';
      bar[bar_w] = '\0';

      ui_clear_row(y);
      ui_fg(bar_col);
      scr_printf("Starting in %2ds  [%s]", secs_left, bar);
      ui_fg(UI_COL_MUTED);
      scr_printf("   [/\\] Cancel");
      shown = secs_left;
    }

    struct padButtonStatus pad;
    if (padRead(0, 0, &pad) != 0) {
      int pressed = (~pad.btns) & 0xFFFF;
      int newly = pressed & ~prev_pressed;
      prev_pressed = pressed;
      if (newly & PAD_TRIANGLE) {
        ui_clear_row(y);
        ui_fg(UI_COL_OK);
        scr_printf("Cancelled by user.");
        ui_fg(UI_COL_TEXT);
        scr_setXY(UI_LEFT_COL, y + 1);
        return 0;
      }
    }
    delay_ms(UI_POLL_MS);
    ticks--;
  }

  ui_clear_row(y);
  ui_fg(bar_col);
  scr_printf("Starting now...");
  ui_fg(UI_COL_TEXT);
  scr_setXY(UI_LEFT_COL, y + 1);
  return 1;
}

/* Keep idx inside the [top, top + visible) window. */
static void scroll_to_show(int idx, int visible, int *top) {
  if (idx < *top)
    *top = idx;
  if (idx >= *top + visible)
    *top = idx - visible + 1;
  if (*top < 0)
    *top = 0;
}

int pick_items(const char *title, const char *header_right,
               char items[][280], int count, int selected[],
               int allow_auto_single) {
  int i;
  for (i = 0; i < count; i++)
    selected[i] = 0;

  if (count == 0)
    return 0;
  if (count == 1 && allow_auto_single) {
    selected[0] = 1;
    return 1;
  }

  if (!pad_init()) {
    ui_fg(UI_COL_WARN);
    scr_printf("no pad - selecting first only: %s\n", items[0]);
    ui_fg(UI_COL_TEXT);
    selected[0] = 1;
    return 1;
  }

  ui_clear();
  ui_draw_header(title, header_right);

  const int list_y = UI_BODY_ROW;
  const int status_y = UI_FOOTER_SEP_ROW - 1;
  const int max_visible = status_y - list_y - 1;
  int visible = max_visible > 0 ? max_visible : 1;
  if (visible > count)
    visible = count;

  ui_draw_footer(" [D-pad] Move   [O] Toggle   [X] Confirm   [/\\] Back");

  int idx = 0;
  int top = 0;
  int prev_pressed = pad_snapshot();
  int hold_dir = 0; /* -1 = up held, +1 = down held, 0 = none */
  int hold_ms = 0;
  int dirty = 1;

  for (;;) {
    if (dirty) {
      int n_sel = 0;
      int r;
      for (i = 0; i < count; i++)
        if (selected[i])
          n_sel++;
      scroll_to_show(idx, visible, &top);

      char sub[UI_CONTENT_W + 1];
      snprintf(sub, sizeof(sub), "%d item%s available   |   %d selected", count,
               count == 1 ? "" : "s", n_sel);
      ui_draw_title(UI_TITLE_ROW, sub, UI_COL_TEXT);

      for (r = 0; r < visible; r++) {
        i = top + r;
        int y = list_y + r;
        if (i >= count) {
          ui_clear_row(y);
          continue;
        }
        int is_cur = (i == idx);
        int is_sel = selected[i];
        char line[UI_CONTENT_W + 1];
        snprintf(line, sizeof(line), " %c [%c] %.64s", is_cur ? '>' : ' ',
                 is_sel ? '*' : ' ', items[i]);
        uint32_t fg = is_sel ? UI_COL_OK : UI_COL_TEXT;
        uint32_t bg = is_cur ? UI_COL_SEL_BG : UI_COL_BG;
        if (is_cur && !is_sel)
          fg = UI_COL_TEXT;
        ui_draw_bar_row(y, line, fg, bg);
      }

      ui_clear_row(status_y);
      ui_fg(UI_COL_MUTED);
      if (count > visible) {
        scr_printf("Showing %d-%d of %d   %s   %s", top + 1, top + visible,
                   count, top > 0 ? "[more above]" : "            ",
                   (top + visible < count) ? "[more below]" : "");
      } else {
        scr_printf("Tip: press [X] directly to pick the highlighted row.");
      }
      ui_fg(UI_COL_TEXT);
      dirty = 0;
    }

    struct padButtonStatus pad;
    if (padRead(0, 0, &pad) != 0) {
      int pressed = (~pad.btns) & 0xFFFF;
      int newly = pressed & ~prev_pressed;
      prev_pressed = pressed;

      if (newly & PAD_UP) {
        idx = (idx + count - 1) % count;
        hold_dir = -1;
        hold_ms = 0;
        dirty = 1;
      } else if (newly & PAD_DOWN) {
        idx = (idx + 1) % count;
        hold_dir = 1;
        hold_ms = 0;
        dirty = 1;
      } else if (hold_dir == -1 && (pressed & PAD_UP)) {
        hold_ms += UI_POLL_MS;
        if (hold_ms >= UI_REPEAT_DELAY_MS) {
          idx = (idx + count - 1) % count;
          hold_ms -= UI_REPEAT_RATE_MS;
          dirty = 1;
        }
      } else if (hold_dir == 1 && (pressed & PAD_DOWN)) {
        hold_ms += UI_POLL_MS;
        if (hold_ms >= UI_REPEAT_DELAY_MS) {
          idx = (idx + 1) % count;
          hold_ms -= UI_REPEAT_RATE_MS;
          dirty = 1;
        }
      } else {
        hold_dir = 0;
        hold_ms = 0;
      }

      if (newly & PAD_CIRCLE) {
        selected[idx] = !selected[idx];
        dirty = 1;
      }
      if (newly & PAD_CROSS) {
        int n = 0;
        for (i = 0; i < count; i++)
          if (selected[i])
            n++;
        /* If user hit X without toggling anything, treat the current
         * row as the single selection — covers the "I just want this
         * one" case without forcing a separate Circle press. */
        if (n == 0) {
          selected[idx] = 1;
          n = 1;
        }
        return n;
      }
      if (newly & PAD_TRIANGLE) {
        return 0;
      }
    }
    delay_ms(UI_POLL_MS);
  }
}
