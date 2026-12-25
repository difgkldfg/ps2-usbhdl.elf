#include <debug.h>
#include <dirent.h>
#include <kernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hdl.h"
#include "iop.h"
#include "iso.h"
#include "ui.h"

/* Format "HDD <free> MB free" for the top-right header badge. */
static void format_hdd_badge(char *out, size_t out_sz) {
  uint32_t free_mb = 0;
  if (hdd_get_free_mb(&free_mb, NULL) == 0)
    snprintf(out, out_sz, "HDD %lu MB free", (unsigned long)free_mb);
  else
    snprintf(out, out_sz, "HDD unavailable");
}

/* Run the create + format + stream sequence for one planned ISO.
 * Returns STREAM_OK on success, STREAM_CANCELLED if the copy was
 * cancelled with Triangle, or STREAM_ERROR on any failure. Any
 * failure or cancellation after the partition exists removes the
 * partial installation so the HDD never keeps a broken game. */
static int install_one(const install_plan_t *plan, const char *iso_path) {
  if (!plan->valid) {
    ui_fg(UI_COL_ERR);
    scr_printf("  Error: invalid install plan\n");
    ui_fg(UI_COL_TEXT);
    return STREAM_ERROR;
  }

  int exists = partition_exists(plan->partition_name);
  if (exists < 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("  Error: cannot read hdd0: partition list\n");
    ui_fg(UI_COL_TEXT);
    return STREAM_ERROR;
  }
  if (exists == 2) {
    ui_fg(UI_COL_ERR);
    scr_printf("  Error: %s is not an HDL partition (refused)\n",
               plan->partition_name);
    ui_fg(UI_COL_TEXT);
    return STREAM_ERROR;
  }
  if (exists == 1) {
    ui_fg(UI_COL_WARN);
    scr_printf("  Removing old copy of %s...\n", plan->partition_name);
    ui_fg(UI_COL_TEXT);
    int rret = partition_remove(plan->partition_name);
    if (rret < 0) {
      ui_fg(UI_COL_ERR);
      scr_printf("  Remove failed (%d)\n", rret);
      ui_fg(UI_COL_TEXT);
      return STREAM_ERROR;
    }
  }

  if (execute_install(plan) < 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("  Error: partition create/format failed\n");
    ui_fg(UI_COL_TEXT);
    return STREAM_ERROR;
  }

  int sret = stream_iso_to_partition(plan, iso_path);
  if (sret != STREAM_OK) {
    ui_fg(UI_COL_WARN);
    scr_printf("  Cleaning up %s...\n", plan->partition_name);
    int rret = partition_remove(plan->partition_name);
    if (rret < 0) {
      ui_fg(UI_COL_ERR);
      scr_printf("  Cleanup failed (%d)\n", rret);
    }
    ui_fg(UI_COL_TEXT);
  }
  return sret;
}

/* Scan one directory for single-file ISOs (*.iso) and first parts of
 * split sets (*.iso.001). Appends logical paths (without the .001
 * suffix) to isos[] and accumulates the raw entry count. Missing
 * directories are silently ignored. */
static void scan_iso_dir(const char *dir, char isos[][280], int *iso_count,
                         int *entry_count, int *truncated) {
  DIR *d = opendir(dir);
  if (!d)
    return;

  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    (*entry_count)++;
    if (ends_with_iso(de->d_name)) {
      if (*iso_count >= MAX_ISOS) {
        if (truncated)
          *truncated = 1;
        continue;
      }
      snprintf(isos[*iso_count], sizeof(isos[0]), "%s%s", dir, de->d_name);
      (*iso_count)++;
    } else if (is_iso_split_first_part(de->d_name)) {
      /* Split set — strip the trailing ".001" so the picker shows
       * the logical path. iso_file_open will probe parts itself. */
      if (*iso_count >= MAX_ISOS) {
        if (truncated)
          *truncated = 1;
        continue;
      }
      char base[260];
      size_t name_len = strlen(de->d_name);
      size_t base_len = name_len - 4;
      if (base_len >= sizeof(base))
        continue;
      memcpy(base, de->d_name, base_len);
      base[base_len] = 0;
      snprintf(isos[*iso_count], sizeof(isos[0]), "%s%s", dir, base);
      (*iso_count)++;
    }
  }
  closedir(d);
}

/* Install flow: enumerate USB ISOs (root, DVD/, CD/), batch-pick,
 * plan + validate everything, check free space, confirm replacements,
 * then install after a cancellable 10-second countdown. */
static void plan_install_from_usb(void) {
  char badge[32];
  format_hdd_badge(badge, sizeof(badge));

  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Install from USB", badge);
  ui_draw_title(UI_TITLE_ROW, "Scanning USB drive...", UI_COL_ACCENT);

  ui_clear_row(UI_BODY_ROW);
  ui_fg(UI_COL_MUTED);
  scr_printf("Waiting for USB mass-storage device...");

  DIR *d = NULL;
  int tries;
  for (tries = 0; tries < 30; tries++) {
    d = opendir("mass:/");
    if (d)
      break;
    delay_ms(100);
  }
  if (!d) {
    ui_clear_row(UI_BODY_ROW + 2);
    ui_fg(UI_COL_ERR);
    scr_printf("No USB drive detected after 3 seconds.");
    ui_fg(UI_COL_MUTED);
    ui_clear_row(UI_BODY_ROW + 3);
    scr_printf("Insert a FAT32 or exFAT USB stick and try again.");
    ui_fg(UI_COL_TEXT);
    return;
  }
  closedir(d);

  static char isos[MAX_ISOS][280];
  int iso_count = 0;
  int total = 0;
  int iso_truncated = 0;
  scan_iso_dir("mass:/", isos, &iso_count, &total, &iso_truncated);
  scan_iso_dir("mass:/DVD/", isos, &iso_count, &total, &iso_truncated);
  scan_iso_dir("mass:/CD/", isos, &iso_count, &total, &iso_truncated);

  if (iso_count == 0) {
    ui_clear_row(UI_BODY_ROW + 2);
    ui_fg(UI_COL_WARN);
    scr_printf("No .iso files found (%d entries scanned).", total);
    ui_clear_row(UI_BODY_ROW + 3);
    ui_fg(UI_COL_MUTED);
    scr_printf("Place ISOs in /, /DVD/, or /CD/ on your USB stick.");
    ui_fg(UI_COL_TEXT);
    return;
  }

  static int selected[MAX_ISOS];
  int n_selected = pick_items("ps2-usbhdl  |  Install from USB", badge, isos,
                              iso_count, selected, 1);
  if (n_selected == 0) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Install from USB", badge);
    ui_draw_title(UI_TITLE_ROW, "Cancelled", UI_COL_MUTED);
    return;
  }

  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Install Plan", badge);
  ui_draw_title(UI_TITLE_ROW, "Checking selected ISO image(s)...",
                UI_COL_ACCENT);
  if (iso_truncated) {
    ui_clear_row(UI_BODY_ROW);
    ui_fg(UI_COL_WARN);
    scr_printf("Note: USB picker shows the first %d ISOs (limit reached).",
               MAX_ISOS);
    ui_fg(UI_COL_TEXT);
  }

  static install_plan_t plans[MAX_ISOS];
  int i;
  int invalid = 0;
  int row = UI_BODY_ROW + (iso_truncated ? 2 : 0);
  int compact = (n_selected > 2);
  for (i = 0; i < iso_count; i++) {
    if (!selected[i])
      continue;
    int ok = (compute_install_plan(isos[i], &plans[i]) == 0 && plans[i].valid);
    if (!ok) {
      plans[i].valid = 0;
      invalid++;
    }
    if (row >= UI_FOOTER_SEP_ROW - 1)
      continue;
    scr_setXY(UI_LEFT_COL, row);
    if (compact) {
      if (!ok) {
        ui_fg(UI_COL_ERR);
        scr_printf("INVALID  %.58s\n", isos[i]);
      } else {
        const char *media = plans[i].disc_type == 0x12
                                ? "CD"
                                : (plans[i].layer1_start > 0 ? "DVD9" : "DVD");
        ui_fg(UI_COL_ACCENT);
        scr_printf("%-22s ", plans[i].partition_name);
        ui_fg(UI_COL_TEXT);
        scr_printf("%5u MB  %-4s  %s", (unsigned)plans[i].iso_size_mb, media,
                   plans[i].main_size_str);
        if (plans[i].subs_needed > 0)
          scr_printf(" +%d sub", plans[i].subs_needed);
        scr_printf("\n");
      }
      row++;
    } else {
      ui_fg(UI_COL_MUTED);
      scr_printf("File:       ");
      ui_fg(UI_COL_TEXT);
      scr_printf("%.56s\n", isos[i]);
      print_install_plan(&plans[i]);
      scr_printf("\n");
      row = scr_getY();
    }
  }
  ui_fg(UI_COL_TEXT);

  /* Two selected ISOs mapping to the same partition would overwrite
   * each other mid-batch; reject the batch as invalid too. */
  int duplicate = 0;
  for (i = 0; i < iso_count; i++) {
    if (!selected[i] || !plans[i].valid)
      continue;
    int j;
    for (j = i + 1; j < iso_count; j++) {
      if (!selected[j] || !plans[j].valid)
        continue;
      if (strcmp(plans[i].partition_name, plans[j].partition_name) == 0) {
        ui_fg(UI_COL_ERR);
        scr_printf("  Duplicate partition %s\n", plans[i].partition_name);
        ui_fg(UI_COL_TEXT);
        duplicate++;
      }
    }
  }

  /* Stop the whole batch before touching the HDD if anything failed. */
  if (invalid > 0 || duplicate > 0) {
    ui_draw_title(UI_TITLE_ROW, "Install plan failed", UI_COL_ERR);
    ui_fg(UI_COL_ERR);
    scr_printf("\n  Cannot proceed: invalid or duplicate ISO detected.\n");
    ui_fg(UI_COL_MUTED);
    scr_printf("  Nothing was written or deleted.\n");
    ui_fg(UI_COL_TEXT);
    return;
  }

  /* Ask before replacing any existing HDL partition; refuse non-HDL. */
  uint64_t reclaim_mb = 0;
  for (i = 0; i < iso_count; i++) {
    if (!selected[i])
      continue;
    int exists = partition_exists(plans[i].partition_name);
    if (exists < 0) {
      ui_clear();
      ui_draw_header("ps2-usbhdl  |  Install Error", badge);
      ui_draw_title(UI_TITLE_ROW, "Cannot read hdd0: partition list",
                    UI_COL_ERR);
      return;
    }
    if (exists == 2) {
      ui_clear();
      ui_draw_header("ps2-usbhdl  |  Safety Abort", badge);
      ui_draw_title(UI_TITLE_ROW, "Partition name collision", UI_COL_ERR);
      ui_clear_row(UI_BODY_ROW);
      ui_fg(UI_COL_ERR);
      scr_printf("%s already exists and is NOT an HDL game.",
                 plans[i].partition_name);
      ui_clear_row(UI_BODY_ROW + 2);
      ui_fg(UI_COL_MUTED);
      scr_printf("Refusing to overwrite. Nothing was written or deleted.");
      ui_fg(UI_COL_TEXT);
      return;
    }
    if (exists == 1) {
      if (confirm_replace(plans[i].partition_name)) {
        int old_mb = partition_total_mb(plans[i].partition_name);
        if (old_mb > 0)
          reclaim_mb += (uint64_t)old_mb;
      } else {
        selected[i] = 0;
      }
    }
  }

  uint64_t need_mb = 0;
  n_selected = 0;
  for (i = 0; i < iso_count; i++) {
    if (!selected[i])
      continue;
    n_selected++;
    need_mb += (uint64_t)plans[i].main_part_size_mb +
               (uint64_t)plans[i].subs_total_size_mb;
  }
  if (n_selected == 0) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Install from USB", badge);
    ui_draw_title(UI_TITLE_ROW, "Nothing to install", UI_COL_MUTED);
    ui_clear_row(UI_BODY_ROW);
    ui_fg(UI_COL_MUTED);
    scr_printf("All existing games were kept untouched.");
    ui_fg(UI_COL_TEXT);
    return;
  }

  /* Verify free space (including confirmed replacements) before writing. */
  uint32_t free_mb = 0;
  if (hdd_get_free_mb(&free_mb, NULL) < 0) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Install Error", badge);
    ui_draw_title(UI_TITLE_ROW, "HDD unavailable or not APA-formatted",
                  UI_COL_ERR);
    return;
  }
  if (need_mb > (uint64_t)free_mb + reclaim_mb) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Not Enough Space", badge);
    ui_draw_title(UI_TITLE_ROW, "Insufficient free space on HDD", UI_COL_ERR);
    ui_clear_row(UI_BODY_ROW);
    ui_fg(UI_COL_TEXT);
    scr_printf("Need %lu MB, available %lu MB", (unsigned long)need_mb,
               (unsigned long)free_mb);
    if (reclaim_mb > 0)
      scr_printf(" (+%lu MB from replaced)", (unsigned long)reclaim_mb);
    ui_clear_row(UI_BODY_ROW + 2);
    ui_fg(UI_COL_MUTED);
    scr_printf("Nothing was written or deleted.");
    ui_fg(UI_COL_TEXT);
    return;
  }

  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Confirm Installation", badge);
  ui_draw_title(UI_TITLE_ROW, "READY TO INSTALL", UI_COL_WARN);
  ui_draw_footer(" [/\\] Press Triangle to cancel before writing begins");

  ui_clear_row(UI_BODY_ROW);
  ui_fg(UI_COL_MUTED);
  scr_printf("Games queued:   ");
  ui_fg(UI_COL_TEXT);
  scr_printf("%d", n_selected);

  ui_clear_row(UI_BODY_ROW + 1);
  ui_fg(UI_COL_MUTED);
  scr_printf("Space needed:   ");
  ui_fg(UI_COL_OK);
  scr_printf("%lu MB", (unsigned long)need_mb);
  ui_fg(UI_COL_MUTED);
  scr_printf("   (free: %lu MB", (unsigned long)free_mb);
  if (reclaim_mb > 0)
    scr_printf(" + %lu MB reclaimed", (unsigned long)reclaim_mb);
  scr_printf(")");

  ui_clear_row(UI_BODY_ROW + 3);
  ui_fg(UI_COL_MUTED);
  scr_printf("Confirmed replacements will be removed before copying.");

  scr_setXY(UI_LEFT_COL, UI_BODY_ROW + 6);
  if (!countdown_or_cancel(10, 0)) {
    ui_clear_row(UI_BODY_ROW + 8);
    ui_fg(UI_COL_OK);
    scr_printf("Aborted - nothing was written or deleted.");
    ui_fg(UI_COL_TEXT);
    return;
  }

  int ok = 0, failed = 0, cancelled = 0;
  int batch_idx = 0;
  for (i = 0; i < iso_count; i++) {
    if (!selected[i])
      continue;
    batch_idx++;
    ui_clear();
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "ps2-usbhdl  |  Installing (%d/%d)", batch_idx,
             n_selected);
    ui_draw_header(hdr, plans[i].partition_name);
    ui_draw_title(UI_TITLE_ROW, "Preparing partition...", UI_COL_ACCENT);
    scr_setXY(UI_LEFT_COL, UI_BODY_ROW);

    int iret = install_one(&plans[i], isos[i]);
    if (iret == STREAM_OK) {
      ok++;
    } else if (iret == STREAM_CANCELLED) {
      cancelled = 1;
      break;
    } else {
      failed++;
    }
  }

  ui_clear();
  format_hdd_badge(badge, sizeof(badge));
  ui_draw_header("ps2-usbhdl  |  Install Summary", badge);
  if (cancelled)
    ui_draw_title(UI_TITLE_ROW, "Installation cancelled", UI_COL_WARN);
  else if (failed > 0)
    ui_draw_title(UI_TITLE_ROW, "Finished with errors", UI_COL_WARN);
  else
    ui_draw_title(UI_TITLE_ROW, "All games installed successfully", UI_COL_OK);

  ui_clear_row(UI_BODY_ROW);
  ui_fg(UI_COL_OK);
  scr_printf("Succeeded: %d", ok);
  ui_fg(UI_COL_MUTED);
  scr_printf("    |    ");
  ui_fg(failed > 0 ? UI_COL_ERR : UI_COL_MUTED);
  scr_printf("Failed: %d", failed);
  if (cancelled) {
    ui_fg(UI_COL_MUTED);
    scr_printf("    |    ");
    ui_fg(UI_COL_WARN);
    scr_printf("Remaining skipped");
  }
  ui_fg(UI_COL_TEXT);
}

/* Manage flow: list installed HDL partitions, batch-pick, delete
 * after a cancellable 10-second confirmation window. */
static void manage_hdl_partitions(void) {
  char badge[32];
  format_hdd_badge(badge, sizeof(badge));

  uint32_t free_mb = 0;
  if (hdd_get_free_mb(&free_mb, NULL) < 0) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Manage Games", badge);
    ui_draw_title(UI_TITLE_ROW, "HDD unavailable or not APA-formatted",
                  UI_COL_ERR);
    return;
  }

  static char names[MAX_PARTS][33];
  static uint32_t sizes[MAX_PARTS];
  int truncated = 0;
  int n = list_hdl_partitions(names, sizes, MAX_PARTS, &truncated);
  if (n < 0) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Manage Games", badge);
    ui_draw_title(UI_TITLE_ROW, "Cannot read hdd0: partition list",
                  UI_COL_ERR);
    return;
  }
  if (n == 0) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Manage Games", badge);
    ui_draw_title(UI_TITLE_ROW, "No HDL games installed", UI_COL_MUTED);
    ui_clear_row(UI_BODY_ROW);
    ui_fg(UI_COL_MUTED);
    scr_printf("Install games from USB first to see them here.");
    ui_fg(UI_COL_TEXT);
    return;
  }

  static char display[MAX_PARTS][280];
  int i;
  for (i = 0; i < n; i++)
    snprintf(display[i], sizeof(display[0]), "%-28.32s  %6u MB", names[i],
             (unsigned)sizes[i]);

  static int selected[MAX_PARTS];
  int n_sel = pick_items("ps2-usbhdl  |  Manage Games", badge, display, n,
                         selected, 0);
  if (n_sel == 0) {
    ui_clear();
    ui_draw_header("ps2-usbhdl  |  Manage Games", badge);
    ui_draw_title(UI_TITLE_ROW, "Cancelled", UI_COL_MUTED);
    return;
  }

  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Confirm Delete", badge);
  ui_draw_title(UI_TITLE_ROW, "PERMANENTLY DELETE SELECTED GAMES", UI_COL_ERR);
  ui_draw_footer(" [/\\] Press Triangle to cancel before deleting");

  ui_clear_row(UI_BODY_ROW);
  ui_fg(UI_COL_ERR);
  scr_printf("Deleting %d installed game%s.", n_sel, n_sel == 1 ? "" : "s");
  ui_clear_row(UI_BODY_ROW + 1);
  ui_fg(UI_COL_MUTED);
  scr_printf("This cannot be undone.");
  if (truncated) {
    ui_clear_row(UI_BODY_ROW + 2);
    ui_fg(UI_COL_WARN);
    scr_printf("Note: list showed the first %d partitions (limit reached).",
               MAX_PARTS);
  }

  scr_setXY(UI_LEFT_COL, UI_BODY_ROW + 5);
  if (!countdown_or_cancel(10, 1)) {
    ui_clear_row(UI_BODY_ROW + 7);
    ui_fg(UI_COL_OK);
    scr_printf("Aborted - nothing was deleted.");
    ui_fg(UI_COL_TEXT);
    return;
  }

  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Deleting Games", badge);
  ui_draw_title(UI_TITLE_ROW, "Removing selected partitions...", UI_COL_WARN);

  int ok = 0, failed = 0;
  int row = UI_BODY_ROW;
  for (i = 0; i < n; i++) {
    if (!selected[i])
      continue;
    if (row < UI_FOOTER_SEP_ROW - 1) {
      ui_clear_row(row);
      ui_fg(UI_COL_MUTED);
      scr_printf("Removing %-28.32s ", names[i]);
    }
    int rret = partition_remove(names[i]);
    if (rret == 0) {
      ok++;
      if (row < UI_FOOTER_SEP_ROW - 1) {
        ui_fg(UI_COL_OK);
        scr_printf("OK");
      }
    } else {
      failed++;
      if (row < UI_FOOTER_SEP_ROW - 1) {
        ui_fg(UI_COL_ERR);
        scr_printf("FAIL (%d)", rret);
      }
    }
    row++;
  }

  ui_draw_title(UI_TITLE_ROW, failed == 0 ? "Delete complete" : "Delete errors",
                failed == 0 ? UI_COL_OK : UI_COL_WARN);
  if (row + 1 < UI_FOOTER_SEP_ROW) {
    ui_clear_row(row + 1);
    ui_fg(UI_COL_OK);
    scr_printf("Removed: %d", ok);
    ui_fg(UI_COL_MUTED);
    scr_printf("    |    ");
    ui_fg(failed > 0 ? UI_COL_ERR : UI_COL_MUTED);
    scr_printf("Failed: %d", failed);
  }
  ui_fg(UI_COL_TEXT);
}

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;

  ui_theme_init();
  ui_draw_header("ps2-usbhdl  |  USB to HDD Installer",
                 "Build " __DATE__);
  ui_draw_title(UI_TITLE_ROW, "Initializing PS2 hardware...", UI_COL_ACCENT);
  scr_setXY(UI_LEFT_COL, UI_BODY_ROW);

  if (boot_iop_with_modules() < 0) {
    ui_clear_row(UI_BODY_ROW + 2);
    ui_fg(UI_COL_ERR);
    scr_printf("Cannot continue with failed system modules.");
    ui_clear_row(UI_BODY_ROW + 3);
    scr_printf("Power-cycle or reset the console.");
    ui_fg(UI_COL_TEXT);
    SleepThread();
    return 1;
  }

  if (!pad_init()) {
    scr_setXY(UI_LEFT_COL, UI_BODY_ROW + 1);
    show_hdd();
    ui_clear_row(UI_BODY_ROW + 4);
    ui_fg(UI_COL_ERR);
    scr_printf("No controller detected.");
    ui_clear_row(UI_BODY_ROW + 5);
    ui_fg(UI_COL_MUTED);
    scr_printf("Connect a DualShock 2 to port 1 and re-run.");
    ui_fg(UI_COL_TEXT);
    SleepThread();
    return 0;
  }

  int exit_now = 0;
  int first_pass = 1;
  while (!exit_now) {
    char badge[32];
    format_hdd_badge(badge, sizeof(badge));

    ui_clear();
    ui_draw_header("ps2-usbhdl  |  USB to HDD Installer", badge);
    ui_draw_title(UI_TITLE_ROW, "Main Menu", UI_COL_ACCENT);

    scr_setXY(UI_LEFT_COL, UI_BODY_ROW);
    show_hdd();
    if (first_pass) {
      ui_fg(UI_COL_OK);
      scr_printf("  System modules: 13/13 loaded\n");
      ui_fg(UI_COL_TEXT);
      first_pass = 0;
    }

    ui_draw_rule(UI_BODY_ROW + 3, UI_COL_MUTED);
    scr_setXY(UI_LEFT_COL, UI_BODY_ROW + 5);

    int mode = pick_mode();
    switch (mode) {
    case 0:
      plan_install_from_usb();
      break;
    case 1:
      manage_hdl_partitions();
      break;
    default:
      exit_now = 1;
      break;
    }

    if (!exit_now) {
      ui_draw_footer(" Press any button to return to the main menu");
      wait_for_any_button();
    }
  }

  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Exit", "Goodbye");
  ui_draw_title(UI_TITLE_ROW, "Session finished", UI_COL_ACCENT);
  ui_clear_row(UI_BODY_ROW);
  ui_fg(UI_COL_MUTED);
  scr_printf("Press any button to exit.");
  ui_draw_footer(" Exit");
  wait_for_any_button();
  return 0;
}
