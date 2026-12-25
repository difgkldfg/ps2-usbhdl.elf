#include <debug.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NEWLIB_PORT_AWARE
#include <fileXio_rpc.h>
#include <io_common.h>

#include "iso.h"
#include "ui.h"

/* HDL partition layout constants. Main partitions reserve 4 MB
 * for the HDL header zone; sub-partitions reserve ~1 MB. The APA
 * driver only accepts six specific size strings ("128M" through
 * "4G") so we round up to one of those rather than to an arbitrary
 * 128 MB grain. The hardware APA cap is 16 GB per partition, but
 * HDLFS records slice size in a 32-bit field and overflows at
 * 4 GB, so 4 GB is our effective ceiling. */
#define HDL_MAIN_RESERVE_MB 4
#define HDL_SUB_RESERVE_MB 1
#define HDL_MAX_PARTITION_MB 4096

struct apa_bucket {
  const char *str;
  uint32_t mb;
};
static const struct apa_bucket APA_BUCKETS[] = {
    {"128M", 128}, {"256M", 256}, {"512M", 512},
    {"1G", 1024},  {"2G", 2048},  {"4G", 4096},
};
#define APA_BUCKET_COUNT (sizeof(APA_BUCKETS) / sizeof(APA_BUCKETS[0]))

/* Smallest bucket whose size >= needed_mb. Returns the largest
 * bucket if nothing is big enough (caller spills to subs). */
static int pick_bucket(uint32_t needed_mb) {
  for (size_t i = 0; i < APA_BUCKET_COUNT; i++)
    if (APA_BUCKETS[i].mb >= needed_mb)
      return (int)i;
  return APA_BUCKET_COUNT - 1;
}

typedef struct {
  uint32_t lba;
  uint32_t size;
} iso_extent_t;

int ends_with_iso(const char *name) {
  int n = strlen(name);
  if (n < 5)
    return 0;
  const char *e = name + n - 4;
  return (e[0] == '.' && (e[1] == 'i' || e[1] == 'I') &&
          (e[2] == 's' || e[2] == 'S') && (e[3] == 'o' || e[3] == 'O'));
}

int is_iso_split_first_part(const char *name) {
  int n = strlen(name);
  if (n < 9)
    return 0;
  if (memcmp(name + n - 4, ".001", 4) != 0)
    return 0;
  return (name[n - 8] == '.') && (name[n - 7] == 'i' || name[n - 7] == 'I') &&
         (name[n - 6] == 's' || name[n - 6] == 'S') &&
         (name[n - 5] == 'o' || name[n - 5] == 'O');
}

/* ===========================================================
 * iso_file_t: single-file or split-file logical reader.
 * =========================================================== */

static int iso_file_open_part(iso_file_t *f, int part_idx) {
  char path[300];
  if (f->single_mode)
    snprintf(path, sizeof(path), "%s", f->base);
  else
    snprintf(path, sizeof(path), "%s.%03d", f->base, part_idx + 1);
  int fd = fileXioOpen(path, FIO_O_RDONLY, 0);
  if (fd < 0)
    return -1;
  f->fd = fd;
  f->cur_part = part_idx;
  f->cur_part_pos = 0;
  return 0;
}

/* Measure an open file through the 64-bit lseek RPC and rewind to
 * 0. fileXioLseek64 keeps ISO files >= 2 GB and exFAT files > 4 GB
 * addressable; newlib's 32-bit lseek()/off_t silently truncates
 * offsets on PS2SDK builds without the 64-bit _lseek glue. */
static int iso_file_measure(int fd, uint64_t *size) {
  s64 end = fileXioLseek64(fd, 0, FIO_SEEK_END);
  if (end < 0)
    return -1;
  if (fileXioLseek64(fd, 0, FIO_SEEK_SET) < 0)
    return -1;
  *size = (uint64_t)end;
  return 0;
}

int iso_file_open(iso_file_t *f, const char *path) {
  memset(f, 0, sizeof(*f));
  f->fd = -1;
  snprintf(f->base, sizeof(f->base), "%s", path);

  /* Single-file fast path: try the path verbatim. */
  int fd = fileXioOpen(path, FIO_O_RDONLY, 0);
  if (fd >= 0) {
    uint64_t size = 0;
    if (iso_file_measure(fd, &size) == 0 && size > 0) {
      f->single_mode = 1;
      f->parts = 1;
      f->part_sizes[0] = size;
      f->total = size;
      f->fd = fd;
      f->cur_part = 0;
      f->cur_part_pos = 0;
      return 0;
    }
    fileXioClose(fd);
  }

  /* Split-file mode: probe <path>.001, .002, ... in order. */
  f->single_mode = 0;
  f->parts = 0;
  f->total = 0;
  while (f->parts < ISO_FILE_MAX_PARTS) {
    char part_path[300];
    snprintf(part_path, sizeof(part_path), "%s.%03d", f->base, f->parts + 1);
    int p = fileXioOpen(part_path, FIO_O_RDONLY, 0);
    if (p < 0)
      break;
    uint64_t size = 0;
    int ok = iso_file_measure(p, &size) == 0;
    fileXioClose(p);
    if (!ok || size == 0)
      break;
    f->part_sizes[f->parts] = size;
    f->total += size;
    f->parts++;
  }

  if (f->parts == 0)
    return -1;
  if (iso_file_open_part(f, 0) < 0)
    return -1;

  return 0;
}

int iso_file_seek(iso_file_t *f, uint64_t offset) {
  if (offset > f->total)
    return -1;

  /* Find the part that contains `offset`. When offset == total
   * (seek to EOF) target the last part so a subsequent read
   * returns 0 instead of re-reading part 0. */
  uint64_t accum = 0;
  int target_part = f->parts - 1;
  uint64_t local = 0;
  int i;
  for (i = 0; i < f->parts; i++) {
    uint64_t end = accum + f->part_sizes[i];
    if (offset < end || i == f->parts - 1) {
      target_part = i;
      local = offset > accum ? offset - accum : 0;
      break;
    }
    accum = end;
  }

  /* Reopen the right part if we're not on it already. */
  if (f->fd < 0 || f->cur_part != target_part) {
    if (f->fd >= 0)
      fileXioClose(f->fd);
    f->fd = -1;
    if (iso_file_open_part(f, target_part) < 0)
      return -1;
  }

  s64 pos = fileXioLseek64(f->fd, (s64)local, FIO_SEEK_SET);
  if (pos < 0 || (uint64_t)pos != local)
    return -1;
  f->cur_part_pos = local;
  return 0;
}

int iso_file_read(iso_file_t *f, void *buf, uint32_t want) {
  uint8_t *p = (uint8_t *)buf;
  uint32_t total = 0;

  while (want > 0) {
    if (f->fd < 0) {
      if (f->cur_part >= f->parts)
        break;
      if (iso_file_open_part(f, f->cur_part) < 0)
        break;
    }

    int got = fileXioRead(f->fd, p, (int)want);
    if (got < 0)
      return -1;
    if (got == 0) {
      /* EOF on this part — roll over to the next, if any. */
      fileXioClose(f->fd);
      f->fd = -1;
      if (f->cur_part + 1 >= f->parts)
        break;
      f->cur_part++;
      f->cur_part_pos = 0;
      continue;
    }
    p += got;
    total += (uint32_t)got;
    want -= (uint32_t)got;
    f->cur_part_pos += (uint64_t)got;
  }
  return (int)total;
}

void iso_file_close(iso_file_t *f) {
  if (f->fd >= 0)
    fileXioClose(f->fd);
  f->fd = -1;
}

/* Keep [A-Z0-9_.]; uppercase a-z; drop everything else. Truncate.
 * Dots are allowed because canonical PS2 startup ids contain them
 * (e.g. SCES_503.62) and APA partition names accept dots. */
static void sanitize_for_partname(const char *src, char *dst, int dstsz) {
  int i = 0, j = 0;
  while (src[i] && j < dstsz - 1) {
    char c = src[i++];
    if (c >= 'a' && c <= 'z')
      c = c - 'a' + 'A';
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
        c == '.')
      dst[j++] = c;
  }
  dst[j] = 0;
}

/* Read one sector through the iso_file_t layer (handles split
 * boundaries even though the metadata we touch — PVD, root dir,
 * SYSTEM.CNF — always lives within the first part). */
static int read_sector(iso_file_t *f, uint32_t lba, void *buf) {
  if (iso_file_seek(f, (uint64_t)lba * 2048) < 0)
    return -1;
  if (iso_file_read(f, buf, 2048) != 2048)
    return -1;
  return 0;
}

static uint32_t read_le32(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static int has_cdrom0_prefix(const char *p) {
  static const char prefix[] = "cdrom0:";
  for (int i = 0; i < 7; i++) {
    char c = p[i];
    if (c >= 'A' && c <= 'Z')
      c = (char)(c - 'A' + 'a');
    if (c != prefix[i])
      return 0;
  }
  return p[7] == '\\' || p[7] == '/';
}

/* Walk an ISO9660 directory looking for an entry whose name matches
 * `target` (case-sensitive; ISO9660 names are uppercase by
 * convention). Returns 1 if found and writes the entry's extent to
 * `out`, 0 if not found, -1 on read error or malformed record. */
static int find_in_dir(iso_file_t *f, iso_extent_t dir, const char *target,
                       iso_extent_t *out) {
  size_t target_len = strlen(target);
  uint32_t bytes_left = dir.size;
  uint32_t lba = dir.lba;
  static unsigned char sector[2048];

  while (bytes_left > 0) {
    if (read_sector(f, lba, sector) < 0)
      return -1;

    uint32_t off = 0;
    uint32_t this_chunk = bytes_left < 2048 ? bytes_left : 2048;
    while (off < this_chunk) {
      uint8_t rec_len = sector[off];
      if (rec_len == 0)
        break; /* zero-pad to end of sector */
      if (rec_len < 33 || rec_len > this_chunk - off)
        return -1; /* malformed directory record */

      uint32_t extent_lba = read_le32(&sector[off + 2]);
      uint32_t data_len = read_le32(&sector[off + 10]);
      uint8_t name_len = sector[off + 32];
      if (name_len > rec_len - 33)
        return -1; /* malformed directory record name length */
      const char *name = (const char *)&sector[off + 33];

      if ((size_t)name_len >= target_len &&
          memcmp(name, target, target_len) == 0 &&
          ((size_t)name_len == target_len || name[target_len] == ';')) {
        out->lba = extent_lba;
        out->size = data_len;
        return 1;
      }
      off += rec_len;
    }

    if (bytes_left <= 2048)
      break;
    bytes_left -= 2048;
    lba++;
  }
  return 0;
}

/* Pull the startup id (e.g. "SCES_503.62") from a PS2 ISO's
 * SYSTEM.CNF. Returns 0 on success, -1 on any failure. */
static int extract_startup_id(iso_file_t *f, const unsigned char *pvd,
                              char *out, int out_sz) {
  iso_extent_t root;
  root.lba = read_le32(&pvd[156 + 2]);
  root.size = read_le32(&pvd[156 + 10]);

  iso_extent_t syscnf;
  if (find_in_dir(f, root, "SYSTEM.CNF", &syscnf) != 1)
    return -1;

  if (syscnf.size > 2048)
    syscnf.size = 2048;
  static char buf[2049];
  if (read_sector(f, syscnf.lba, buf) < 0)
    return -1;
  buf[syscnf.size] = 0;

  const char *line = buf;
  const char *p = NULL;
  while (*line) {
    const char *cur = line;
    while (*cur == ' ' || *cur == '\t')
      cur++;
    if (strncmp(cur, "BOOT2", 5) == 0 &&
        (cur[5] == ' ' || cur[5] == '\t' || cur[5] == '=')) {
      p = cur + 5;
      break;
    }
    while (*line && *line != '\n' && *line != '\r')
      line++;
    while (*line == '\n' || *line == '\r')
      line++;
  }
  if (!p)
    return -1;
  while (*p == ' ' || *p == '\t' || *p == '=')
    p++;
  if (has_cdrom0_prefix(p))
    p += 8;

  int n = 0;
  while (*p && *p != ';' && *p != '\r' && *p != '\n' && *p != ' ' &&
         *p != '\t' && n < out_sz - 1)
    out[n++] = *p++;
  out[n] = 0;
  return n > 0 ? 0 : -1;
}

int compute_install_plan(const char *iso_path, install_plan_t *plan) {
  memset(plan, 0, sizeof(*plan));

  iso_file_t f;
  if (iso_file_open(&f, iso_path) < 0)
    return -1;

  static unsigned char pvd[2048];
  if (read_sector(&f, 16, pvd) < 0) {
    iso_file_close(&f);
    return -1;
  }

  if (pvd[0] != 0x01 || memcmp(&pvd[1], "CD001", 5) != 0) {
    iso_file_close(&f);
    return -1;
  }

  /* Layer-0 volume space size from the PVD (2048-byte sectors).
   * On a DVD9 this only describes layer 0, so it is used for the
   * layer-break calculation below and never as the total size. */
  uint32_t layer0_sectors = read_le32(&pvd[80]);
  if (layer0_sectors == 0) {
    iso_file_close(&f);
    return -1;
  }

  /* Total disc size comes from the logical file size, like
   * hdl-dump's iin->stat(): that covers both layers of a DVD9 as
   * well as any trailing padding. Sector count is truncated to
   * whole 2048-byte sectors, also matching hdl-dump. */
  uint64_t total_bytes = f.total;
  uint64_t total_sectors = total_bytes / 2048;
  if (total_sectors == 0 || total_sectors > 0xFFFFFFFFULL) {
    iso_file_close(&f);
    return -1;
  }
  plan->iso_sectors_2k = (uint32_t)total_sectors;
  /* Round up so the partition plan can hold the full byte size even
   * when it is not an exact MiB multiple. */
  plan->iso_size_mb = (uint32_t)((total_bytes + (1ULL << 20) - 1) >> 20);

  /* Volume identifier (32 bytes at PVD offset 40), trim trailing spaces. */
  memcpy(plan->volume_id, &pvd[40], 32);
  plan->volume_id[32] = 0;
  int j;
  for (j = 31; j >= 0 && plan->volume_id[j] == ' '; j--)
    plan->volume_id[j] = 0;

  /* Disc type, same heuristic as hdl-dump's isofs.c: a CD PVD has
   * "CD-XA001" at offset 1024, a DVD PVD leaves that area zeroed,
   * anything else falls back to the 750 MB size cutoff. */
  if (memcmp(&pvd[1024], "CD-XA001", 8) == 0) {
    plan->disc_type = 0x12;
  } else {
    int zero = 1;
    for (j = 0; j < 8; j++)
      if (pvd[1024 + j] != 0)
        zero = 0;
    if (zero)
      plan->disc_type = 0x14;
    else
      plan->disc_type =
          (total_bytes > (uint64_t)750 * 1024 * 1024) ? 0x14 : 0x12;
  }

  /* DVD9 detection (hdl-dump / HDLGameInstaller): layer 1 starts
   * with its own ISO9660 PVD at LBA = layer-0 volume size. If a
   * valid PVD sits there, the HDL header's layer break is sector
   * 16 of layer 1, i.e. layer0_sectors - 16. */
  plan->layer1_start = 0;
  int have_layer1 = 0;
  if (layer0_sectors > 16 &&
      (uint64_t)layer0_sectors * 2048 < total_bytes) {
    static unsigned char pvd2[2048];
    if (read_sector(&f, layer0_sectors, pvd2) == 0 && pvd2[0] == 0x01 &&
        memcmp(&pvd2[1], "CD001", 5) == 0) {
      plan->layer1_start = layer0_sectors - 16;
      plan->disc_type = 0x14;
      have_layer1 = 1;
    }
  }

  /* Sidecar override at "<iso-path>.layer_break" (decimal layer
   * break sector count) for images whose layer-1 PVD is missing. */
  if (!have_layer1) {
    char sidecar[320];
    snprintf(sidecar, sizeof(sidecar), "%s.layer_break", iso_path);
    int sc = fileXioOpen(sidecar, FIO_O_RDONLY, 0);
    if (sc >= 0) {
      char buf[32] = {0};
      int n = fileXioRead(sc, buf, sizeof(buf) - 1);
      fileXioClose(sc);
      if (n > 0) {
        buf[n] = 0;
        const char *start = buf;
        while (*start == ' ' || *start == '\t')
          start++;
        if (*start >= '0' && *start <= '9') {
          errno = 0;
          char *end = NULL;
          unsigned long val = strtoul(start, &end, 10);
          if (errno == 0 && end != start &&
              (*end == '\0' || *end == '\n' || *end == '\r' || *end == ' ' ||
               *end == '\t') &&
              val > 0 && val < plan->iso_sectors_2k)
            plan->layer1_start = (uint32_t)val;
        }
      }
    }
  }

  /* Best-effort startup id from SYSTEM.CNF. */
  (void)extract_startup_id(&f, pvd, plan->startup_id, sizeof(plan->startup_id));

  iso_file_close(&f);

  /* Partition name = "PP.HDL." + canonical startup id, falling
   * back to sanitized volume id. */
  char san[33];
  const char *suffix = plan->startup_id[0] ? plan->startup_id : plan->volume_id;
  sanitize_for_partname(suffix, san, sizeof(san));
  snprintf(plan->partition_name, sizeof(plan->partition_name), "PP.HDL.%.24s",
           san);

  /* Size the main partition by picking the smallest APA bucket
   * that fits iso + header reserve. If even the largest bucket
   * (4 GB) isn't enough, spill the rest into sub-partitions. */
  if (san[0] == 0) {
    /* No usable identifier for an APA partition name. */
    return -1;
  }

  uint32_t needed_mb = plan->iso_size_mb + HDL_MAIN_RESERVE_MB;
  if (needed_mb <= HDL_MAX_PARTITION_MB) {
    int bk = pick_bucket(needed_mb);
    plan->main_part_size_mb = APA_BUCKETS[bk].mb;
    plan->main_size_str = APA_BUCKETS[bk].str;
    plan->subs_needed = 0;
    plan->subs_total_size_mb = 0;
  } else {
    plan->main_part_size_mb = HDL_MAX_PARTITION_MB;
    plan->main_size_str = APA_BUCKETS[APA_BUCKET_COUNT - 1].str;
    uint32_t main_data = HDL_MAX_PARTITION_MB - HDL_MAIN_RESERVE_MB;
    uint32_t remaining = plan->iso_size_mb - main_data;
    plan->subs_needed = 0;
    plan->subs_total_size_mb = 0;
    while (remaining > 0 && plan->subs_needed < MAX_SUBS) {
      int bk = pick_bucket(remaining + HDL_SUB_RESERVE_MB);
      uint32_t this_part = APA_BUCKETS[bk].mb;
      uint32_t this_data = this_part - HDL_SUB_RESERVE_MB;
      if (this_data > remaining)
        this_data = remaining;
      plan->sub_size_strs[plan->subs_needed] = APA_BUCKETS[bk].str;
      plan->subs_needed++;
      plan->subs_total_size_mb += this_part;
      remaining -= this_data;
    }
    if (remaining > 0)
      return -1; /* too large even with MAX_SUBS sub-partitions */
  }

  plan->valid = 1;
  return 0;
}

void print_install_plan(const install_plan_t *plan) {
  if (!plan->valid) {
    ui_fg(UI_COL_ERR);
    scr_printf("  Invalid ISO (could not read ISO9660 header)\n");
    ui_fg(UI_COL_TEXT);
    return;
  }
  const char *media = "DVD";
  if (plan->disc_type == 0x12)
    media = "CD";
  else if (plan->layer1_start > 0)
    media = "DVD9";

  ui_fg(UI_COL_MUTED);
  scr_printf("  Title:      ");
  ui_fg(UI_COL_TEXT);
  scr_printf("%.54s\n", plan->volume_id[0] ? plan->volume_id : "(untitled)");

  ui_fg(UI_COL_MUTED);
  scr_printf("  Partition:  ");
  ui_fg(UI_COL_ACCENT);
  scr_printf("%s", plan->partition_name);
  ui_fg(UI_COL_MUTED);
  scr_printf("   [%s]\n", media);

  ui_fg(UI_COL_MUTED);
  scr_printf("  Size:       ");
  ui_fg(UI_COL_TEXT);
  scr_printf("%u MB  ->  %s", (unsigned)plan->iso_size_mb, plan->main_size_str);
  if (plan->subs_needed > 0) {
    int i;
    for (i = 0; i < plan->subs_needed; i++)
      scr_printf(" + %s", plan->sub_size_strs[i]);
    ui_fg(UI_COL_MUTED);
    scr_printf("  (%u MB total)",
               (unsigned)(plan->main_part_size_mb + plan->subs_total_size_mb));
  }
  scr_printf("\n");

  if (plan->iso_size_mb > 4500 && plan->layer1_start == 0) {
    ui_fg(UI_COL_WARN);
    scr_printf("  WARNING: DVD9-sized image but layer-1 break not found\n");
  }
  ui_fg(UI_COL_TEXT);
}
