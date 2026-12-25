#ifndef PS2USBHDL_UI_H
#define PS2USBHDL_UI_H

#include <stdint.h>

#define MAX_ISOS 16  /* upper bound for the install-flow ISO list */
#define MAX_PARTS 24 /* upper bound for the manage-flow partition list */

/* PS2 GS debug-screen color format: 0x00BBGGRR. */
#define UI_COLOR(r, g, b)                                                      \
  ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16))

/* Cohesive dark-slate console palette for debug.h text output. */
#define UI_COL_BG UI_COLOR(10, 16, 28)
#define UI_COL_BAR_BG UI_COLOR(18, 34, 62)
#define UI_COL_SEL_BG UI_COLOR(26, 72, 128)
#define UI_COL_TEXT UI_COLOR(225, 232, 240)
#define UI_COL_MUTED UI_COLOR(132, 150, 174)
#define UI_COL_ACCENT UI_COLOR(72, 198, 255)
#define UI_COL_OK UI_COLOR(82, 224, 134)
#define UI_COL_WARN UI_COLOR(255, 196, 66)
#define UI_COL_ERR UI_COLOR(255, 92, 92)

/* Safe inner layout grid for 80x27 PS2 debug screen (with TV overscan
 * margin on all sides; row 26 left unused so nothing wraps to 0). */
#define UI_LEFT_COL 2
#define UI_CONTENT_W 72
#define UI_HEADER_ROW 0
#define UI_HEADER_SEP_ROW 1
#define UI_TITLE_ROW 2
#define UI_BODY_ROW 4
#define UI_FOOTER_SEP_ROW 23
#define UI_FOOTER_ROW 24

/* Initialize the debug-screen color palette and clear the screen. */
void ui_theme_init(void);

/* Set foreground (and reset background to UI_COL_BG). */
void ui_fg(uint32_t color);

/* Clear the entire screen using the theme background color and place
 * the cursor at the top of the body area. */
void ui_clear(void);

/* Draw the persistent top header bar (left title + optional right text). */
void ui_draw_header(const char *left, const char *right);

/* Draw the persistent bottom footer hint bar. */
void ui_draw_footer(const char *hint);

/* Draw a clean horizontal divider line at row `y` with the given color. */
void ui_draw_rule(int y, uint32_t color);

/* Draw a section title at `y` (typically UI_TITLE_ROW). */
void ui_draw_title(int y, const char *title, uint32_t color);

/* Clear one row `y` with UI_COL_BG and position cursor at UI_LEFT_COL. */
void ui_clear_row(int y);

/* Draw a full-width highlighted (or plain) row at `y`. */
void ui_draw_bar_row(int y, const char *text, uint32_t fg, uint32_t bg);

/* Real kernel-backed delay (DelayThread under the hood). */
void delay_ms(int ms);

/* Bring up port 0 / slot 0 once and wait for the pad to reach
 * STABLE. Returns 1 if a controller responds within timeout, 0
 * otherwise. Idempotent. The picker functions call this on entry
 * but main() should call it once at startup so a missing pad is
 * detected before any user-visible flow runs. */
int pad_init(void);

/* Top-level mode picker. Returns 0 = install, 1 = manage, -1 =
 * exit. Draws clean highlighted rows with short descriptions. */
int pick_mode(void);

/* Clear the screen and ask whether an already-installed game may
 * be replaced. Returns 1 if the user presses Cross (replace), 0 if
 * Circle/Triangle (keep) or if no controller is available — the
 * safe default is never to overwrite silently. */
int confirm_replace(const char *partition_name);

/* D-pad navigable multi-select picker, generic over any array of
 * strings. Writes 1/0 into selected[] for each row; returns the
 * count of selections (0 = aborted with Triangle). Controls:
 * D-pad move (hold to auto-repeat), Circle toggles current row,
 * Cross confirms (auto-selects current row if nothing toggled),
 * Triangle aborts. Renders inside a fixed window with a persistent
 * header, highlighted active row, scroll indicator, and footer.
 *
 * When allow_auto_single is non-zero and count == 1, the menu is
 * skipped, item 0 is marked selected, and 1 is returned (useful
 * for non-destructive flows like install). Pass 0 for destructive
 * flows (like delete) so the user always confirms explicitly.
 * With no pad attached we fall back to selecting only the first
 * item. */
int pick_items(const char *title, const char *header_right,
               char items[][280], int count, int selected[],
               int allow_auto_single);

/* Show a live countdown bar at the current cursor line. The user can
 * abort with Triangle (Cross does nothing). When `danger` is non-zero,
 * the bar uses error red instead of warning amber. Returns 1 if the
 * countdown ran to completion, 0 if Triangle cancelled it, or 1
 * after a plain delay if no pad is available. */
int countdown_or_cancel(int seconds, int danger);

/* Reset the "cancel pressed" edge detector used by ui_poll_cancel.
 * A Triangle button already held when the next poll runs counts as a
 * fresh press, so pressing (and holding) Triangle around partition
 * creation or copy start still cancels the copy. */
void ui_cancel_reset(void);

/* Non-blocking poll for a fresh Triangle press. Intended to be
 * called repeatedly inside long copy loops (once per chunk). Returns
 * 1 if Triangle was newly pressed since the last poll/reset, else 0. */
int ui_poll_cancel(void);

/* Block until the user presses any button. Falls back to
 * SleepThread() if the pad isn't available. Used for "press any
 * button to return to menu" / "press any button to exit" prompts. */
void wait_for_any_button(void);

#endif
