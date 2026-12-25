#include <debug.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NEWLIB_PORT_AWARE
#include <fileXio_rpc.h>
#include <hdd-ioctl.h>
#include <io_common.h>
#include <libhdd.h>

#include "hdl.h"
#include "ui.h"

/* APA header flags value for sub-partitions (see apa-hdl / hdlfs). */
#define HDL_APA_FLAG_SUB 0x0001u

/* Mirror of HDLGameInstaller's hdlfs/hdlfs.h struct HDLFS_FormatArgs.
 * Passed to fileXioFormat("hdl0:", partname, &args, sizeof(args))
 * after the partition has been created. Layout must match exactly
 * — wrong padding here = wrong on-disk header. */
#define HDLFS_GAME_TITLE_LEN 160
#define HDLFS_STARTUP_PTH_LEN 60

struct HDLFS_FormatArgs {
  uint8_t CompatFlags;
  uint8_t DiscType; /* 0x12 = CD, 0x14 = DVD */
  uint8_t TRType;
  uint8_t TRMode;
  uint32_t NumSectors;  /* total 2 KB sectors of disc data */
  uint32_t Layer1Start; /* sector offset of layer 1 for DVD9 */
  char GameTitle[HDLFS_GAME_TITLE_LEN];
  char StartupPath[HDLFS_STARTUP_PTH_LEN];
};

void show_hdd(void) {
  if (hddCheckPresent() != 0 || hddCheckFormatted() != 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("  HDD: not detected or not APA-formatted\n");
    ui_fg(UI_COL_TEXT);
    return;
  }

  t_hddInfo info;
  hddGetInfo(&info);
  ui_fg(UI_COL_MUTED);
  scr_printf("  HDD: ");
  ui_fg(UI_COL_OK);
  scr_printf("%lu MB free", (unsigned long)info.hddFree);
  ui_fg(UI_COL_MUTED);
  scr_printf(" of %lu MB  (max partition %lu MB)\n",
             (unsigned long)info.hddSize,
             (unsigned long)info.hddMaxPartitionSize);

  t_hddFilesystem fs[16];
  int n = hddGetFilesystemList(fs, 16);
  ui_fg(UI_COL_MUTED);
  scr_printf("  PFS (%d):", n);
  int i;
  for (i = 0; i < n && i < 4; i++)
    scr_printf(" %s%s", fs[i].name, i + 1 < n && i + 1 < 4 ? "," : "");
  if (n > 4)
    scr_printf(" ...");
  scr_printf("\n");
  ui_fg(UI_COL_TEXT);
}

int hdd_get_free_mb(uint32_t *free_mb, uint32_t *total_mb) {
  if (hddCheckPresent() != 0 || hddCheckFormatted() != 0)
    return -1;
  t_hddInfo info;
  hddGetInfo(&info);
  if (free_mb)
    *free_mb = (uint32_t)info.hddFree;
  if (total_mb)
    *total_mb = (uint32_t)info.hddSize;
  return 0;
}

int partition_total_mb(const char *target) {
  int dd = fileXioDopen("hdd0:");
  if (dd < 0)
    return -1;

  iox_dirent_t de;
  uint32_t total_mb = 0;
  while (fileXioDread(dd, &de) > 0) {
    /* Sub-partitions are listed under their main partition's name
     * with the same stat.mode, so this sums main + all subs. */
    if (strcmp(de.name, target) == 0)
      total_mb += (uint32_t)(de.stat.size / 2048);
  }
  fileXioDclose(dd);
  return (int)total_mb;
}

int partition_exists(const char *target) {
  int dd = fileXioDopen("hdd0:");
  if (dd < 0)
    return -1;

  iox_dirent_t de;
  int found = 0;
  while (fileXioDread(dd, &de) > 0) {
    if (strcmp(de.name, target) == 0) {
      found = (de.stat.mode == APA_TYPE_HDL) ? 1 : 2;
      break;
    }
  }
  fileXioDclose(dd);
  return found;
}

int partition_remove(const char *target) {
  char hdd_path[64];
  snprintf(hdd_path, sizeof(hdd_path), "hdd0:%s", target);
  return fileXioRemove(hdd_path);
}

int list_hdl_partitions(char names[][33], uint32_t sizes_mb[], int max,
                        int *truncated) {
  if (truncated)
    *truncated = 0;
  if (max <= 0)
    return 0;

  int dd = fileXioDopen("hdd0:");
  if (dd < 0)
    return -1;

  /* Pass 1: collect main HDL partitions (skip sub-partitions so
   * entries are never duplicated). Sum raw 512-byte sectors first
   * and convert to MiB after pass 2 to avoid truncation errors. */
  uint64_t sectors[MAX_PARTS];
  int cap = max < MAX_PARTS ? max : MAX_PARTS;
  iox_dirent_t de;
  int n = 0;
  while (fileXioDread(dd, &de) > 0) {
    if (de.stat.mode != APA_TYPE_HDL)
      continue;
    if (de.stat.attr & HDL_APA_FLAG_SUB)
      continue;
    if (n >= cap) {
      if (truncated)
        *truncated = 1;
      continue;
    }
    /* APA names cap at 32 chars; copy with explicit null. */
    memcpy(names[n], de.name, 32);
    names[n][32] = 0;
    sectors[n] = (uint64_t)de.stat.size;
    n++;
  }
  fileXioDclose(dd);

  /* Pass 2: fold sub-partition sizes into their owning main
   * partition regardless of directory entry order. */
  if (n > 0) {
    dd = fileXioDopen("hdd0:");
    if (dd < 0)
      return -1;
    while (fileXioDread(dd, &de) > 0) {
      if (de.stat.mode != APA_TYPE_HDL)
        continue;
      if (!(de.stat.attr & HDL_APA_FLAG_SUB))
        continue;
      int i;
      for (i = 0; i < n; i++) {
        if (strcmp(de.name, names[i]) == 0) {
          sectors[i] += (uint64_t)de.stat.size;
          break;
        }
      }
    }
    fileXioDclose(dd);
  }

  int i;
  for (i = 0; i < n; i++)
    sizes_mb[i] = (uint32_t)(sectors[i] / 2048);
  return n;
}

int execute_install(const install_plan_t *plan) {
  char hdd_path[64];   /* hdd0:<name> */
  char create_cmd[80]; /* hdd0:<name>,,,SIZE,HDL */
  snprintf(hdd_path, sizeof(hdd_path), "hdd0:%s", plan->partition_name);
  snprintf(create_cmd, sizeof(create_cmd), "%s,,,%s,HDL", hdd_path,
           plan->main_size_str);

  ui_fg(UI_COL_MUTED);
  scr_printf("  Creating partition (%s)... ", plan->main_size_str);
  /* Use FIO_O_* (PS2 IOP-side flag values) rather than newlib's
   * POSIX O_*. They differ — FIO_O_WRONLY=0x02 vs newlib O_WRONLY=0x01
   * — and apa-hdl's ioctl2AddSub does `if (!(mode & O_WRONLY)) return
   * -EACCES;` against the FIO value, so passing newlib's bit yields
   * EACCES on HIOCADDSUB despite the partition opening fine. */
  int fd =
      fileXioOpen(create_cmd, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC, 0644);
  if (fd < 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("FAIL (%d)\n", fd);
    ui_fg(UI_COL_TEXT);
    return -1;
  }
  ui_fg(UI_COL_OK);
  scr_printf("OK\n");

  int i;
  for (i = 0; i < plan->subs_needed; i++) {
    const char *sz = plan->sub_size_strs[i];
    ui_fg(UI_COL_MUTED);
    scr_printf("  Adding sub-partition %d/%d (%s)... ", i + 1,
               plan->subs_needed, sz);
    int sret =
        fileXioIoctl2(fd, HIOCADDSUB, (char *)sz, strlen(sz) + 1, NULL, 0);
    if (sret < 0) {
      ui_fg(UI_COL_ERR);
      scr_printf("FAIL (%d)\n", sret);
      ui_fg(UI_COL_TEXT);
      fileXioClose(fd);
      fileXioRemove(hdd_path);
      return -1;
    }
    ui_fg(UI_COL_OK);
    scr_printf("OK\n");
  }
  fileXioClose(fd);

  struct HDLFS_FormatArgs args;
  memset(&args, 0, sizeof(args));
  args.DiscType = plan->disc_type;
  args.NumSectors = plan->iso_sectors_2k;
  args.Layer1Start = plan->layer1_start;
  strncpy(args.GameTitle, plan->volume_id, sizeof(args.GameTitle) - 1);
  strncpy(args.StartupPath, plan->startup_id, sizeof(args.StartupPath) - 1);

  ui_fg(UI_COL_MUTED);
  scr_printf("  Formatting HDL header... ");
  int ret = fileXioFormat("hdl0:", hdd_path, (const char *)&args, sizeof(args));
  if (ret < 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("FAIL (%d)\n", ret);
    ui_fg(UI_COL_TEXT);
    fileXioRemove(hdd_path);
    return -1;
  }
  ui_fg(UI_COL_OK);
  scr_printf("OK\n");
  ui_fg(UI_COL_TEXT);

  return 0;
}

/* Render a fixed-width [###  ] progress bar into out. */
static void render_bar(char *out, int width, int pct) {
  int inner = width - 2;
  int filled = (pct * inner) / 100;
  out[0] = '[';
  int i;
  for (i = 0; i < inner; i++)
    out[1 + i] = (i < filled) ? '#' : '-';
  out[width - 1] = ']';
  out[width] = 0;
}

int stream_iso_to_partition(const install_plan_t *plan, const char *iso_path) {
  char hdd_path[64];
  snprintf(hdd_path, sizeof(hdd_path), "hdd0:%s", plan->partition_name);

  uint64_t total = (uint64_t)plan->iso_sectors_2k * 2048;
  unsigned total_mb = (unsigned)(total >> 20);

  /* Fresh themed screen so the progress bar never fights prior text. */
  ui_clear();
  ui_draw_header("ps2-usbhdl  |  Installing Game", plan->partition_name);
  ui_draw_title(UI_TITLE_ROW,
                plan->volume_id[0] ? plan->volume_id : plan->partition_name,
                UI_COL_ACCENT);
  ui_draw_footer(" [/\\] Press Triangle to cancel and remove partial game");

  ui_clear_row(UI_BODY_ROW);
  ui_fg(UI_COL_MUTED);
  scr_printf("Source:  ");
  ui_fg(UI_COL_TEXT);
  scr_printf("%.60s", iso_path);

  ui_clear_row(UI_BODY_ROW + 1);
  ui_fg(UI_COL_MUTED);
  scr_printf("Size:    ");
  ui_fg(UI_COL_TEXT);
  scr_printf("%u MB   (~%u min over USB 1.1)", total_mb,
             (total_mb + 59) / 60);

  ui_clear_row(UI_BODY_ROW + 3);
  ui_fg(UI_COL_MUTED);
  scr_printf("Mount HDL partition... ");
  int ret = fileXioMount("hdl0:", hdd_path, FIO_MT_RDWR);
  if (ret < 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("FAIL (%d)", ret);
    ui_fg(UI_COL_TEXT);
    return -1;
  }
  ui_fg(UI_COL_OK);
  scr_printf("OK");

  ui_clear_row(UI_BODY_ROW + 4);
  ui_fg(UI_COL_MUTED);
  scr_printf("Open HDL stream...     ");
  int hdl_fd = fileXioOpen("hdl0:", FIO_O_RDWR);
  if (hdl_fd < 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("FAIL (%d)", hdl_fd);
    ui_fg(UI_COL_TEXT);
    fileXioUmount("hdl0:");
    return -1;
  }
  ui_fg(UI_COL_OK);
  scr_printf("OK");

  ui_clear_row(UI_BODY_ROW + 5);
  ui_fg(UI_COL_MUTED);
  scr_printf("Open source ISO...     ");
  iso_file_t iso;
  if (iso_file_open(&iso, iso_path) < 0) {
    ui_fg(UI_COL_ERR);
    scr_printf("FAIL");
    ui_fg(UI_COL_TEXT);
    fileXioClose(hdl_fd);
    fileXioUmount("hdl0:");
    return -1;
  }
  ui_fg(UI_COL_OK);
  if (iso.parts > 1)
    scr_printf("OK (%d parts)", iso.parts);
  else
    scr_printf("OK");

  /* 1 MB chunks: a sweet spot between USB-1.1 throughput
   * (~1 MB/s) and EE RAM. */
  static uint8_t buf[1024 * 1024] __attribute__((aligned(64)));

  uint64_t written = 0;
  int last_pct = -1;
  time_t last_render = 0;
  time_t start_t = time(NULL);
  const int progress_y = UI_BODY_ROW + 8;
  int cancelled = 0;

  ui_draw_rule(progress_y - 1, UI_COL_MUTED);
  ui_draw_rule(progress_y + 3, UI_COL_MUTED);

  ui_cancel_reset();
  while (written < total) {
    if (ui_poll_cancel()) {
      cancelled = 1;
      break;
    }
    uint32_t want = (total - written > sizeof(buf))
                        ? (uint32_t)sizeof(buf)
                        : (uint32_t)(total - written);
    int got = iso_file_read(&iso, buf, want);
    if (got <= 0) {
      ui_clear_row(progress_y + 5);
      ui_fg(UI_COL_ERR);
      scr_printf("Read error at %u MB (code %d)", (unsigned)(written >> 20),
                 got);
      break;
    }
    int wrote = fileXioWrite(hdl_fd, buf, got);
    if (wrote != got) {
      ui_clear_row(progress_y + 5);
      ui_fg(UI_COL_ERR);
      scr_printf("Write error at %u MB (%d/%d)", (unsigned)(written >> 20),
                 wrote, got);
      break;
    }
    written += wrote;

    int pct = (int)((written * 100) / total);
    time_t now = time(NULL);
    if (pct != last_pct || now != last_render) {
      time_t elapsed = now - start_t;
      unsigned eta = 0;
      unsigned mbps10 = 0; /* MB/s x 10 */
      if (elapsed > 0 && written > 0) {
        uint64_t remaining = total - written;
        eta = (unsigned)((remaining * (uint64_t)elapsed) / written);
        mbps10 = (unsigned)((written * 10ULL) >> 20) / (unsigned)elapsed;
      }

      char bar[51];
      render_bar(bar, 50, pct);
      int filled = (pct * 48) / 100;

      ui_clear_row(progress_y);
      ui_fg(UI_COL_OK);
      scr_printf("[%.*s", filled, bar + 1);
      ui_fg(UI_COL_MUTED);
      scr_printf("%s", bar + 1 + filled);
      ui_fg(UI_COL_ACCENT);
      scr_printf("  %3d%%", pct);

      ui_clear_row(progress_y + 2);
      ui_fg(UI_COL_TEXT);
      scr_printf("%u / %u MB", (unsigned)(written >> 20), total_mb);
      ui_fg(UI_COL_MUTED);
      scr_printf("   |   ");
      ui_fg(UI_COL_ACCENT);
      scr_printf("%u.%u MB/s", mbps10 / 10, mbps10 % 10);
      ui_fg(UI_COL_MUTED);
      scr_printf("   |   Elapsed ");
      ui_fg(UI_COL_TEXT);
      scr_printf("%u:%02u", (unsigned)(elapsed / 60),
                 (unsigned)(elapsed % 60));
      ui_fg(UI_COL_MUTED);
      scr_printf("   |   ETA ");
      ui_fg(UI_COL_TEXT);
      scr_printf("%u:%02u", eta / 60, eta % 60);

      last_pct = pct;
      last_render = now;
    }
    if (ui_poll_cancel()) {
      cancelled = 1;
      break;
    }
  }

  iso_file_close(&iso);
  fileXioClose(hdl_fd);
  fileXioUmount("hdl0:");

  ui_clear_row(progress_y + 6);
  if (cancelled) {
    ui_fg(UI_COL_WARN);
    scr_printf("Cancelled at %u/%u MB - removing partial installation...",
               (unsigned)(written >> 20), total_mb);
    ui_fg(UI_COL_TEXT);
    scr_setXY(UI_LEFT_COL, progress_y + 7);
    return STREAM_CANCELLED;
  }
  if (written == total) {
    time_t elapsed = time(NULL) - start_t;
    ui_fg(UI_COL_OK);
    scr_printf("Complete in %u:%02u - ready to launch via OPL.",
               (unsigned)(elapsed / 60), (unsigned)(elapsed % 60));
    ui_fg(UI_COL_TEXT);
    scr_setXY(UI_LEFT_COL, progress_y + 7);
    return STREAM_OK;
  }
  ui_fg(UI_COL_ERR);
  scr_printf("Install incomplete: %u/%u MB written.", (unsigned)(written >> 20),
             total_mb);
  ui_fg(UI_COL_TEXT);
  scr_setXY(UI_LEFT_COL, progress_y + 7);
  return STREAM_ERROR;
}
