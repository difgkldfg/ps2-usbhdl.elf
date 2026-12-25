#ifndef PS2USBHDL_HDL_H
#define PS2USBHDL_HDL_H

#include "iso.h"

/* Return codes shared by install_one / stream_iso_to_partition. */
#define STREAM_OK 0
#define STREAM_ERROR (-1)
#define STREAM_CANCELLED (-2)

/* Print HDD presence + size summary + PFS partition names. */
void show_hdd(void);

/* Query free/total HDD space in MiB via hddGetInfo(). Returns 0 on
 * success, -1 if the HDD is missing or not APA-formatted. Either
 * output pointer may be NULL. */
int hdd_get_free_mb(uint32_t *free_mb, uint32_t *total_mb);

/* Check whether an APA partition with this exact bare name exists.
 * Returns:
 *   0  - does not exist
 *   1  - exists and is APA_TYPE_HDL (safe to offer replacement)
 *   2  - exists and is NOT APA_TYPE_HDL (refuse to overwrite/delete)
 *  -1  - enumeration failure
 * Compared against the bare names fileXioDread returns (no "hdd0:" prefix). */
int partition_exists(const char *target);

/* Total size in MiB of a partition including its sub-partitions
 * (hdd0: dirents list each sub under its main partition's name),
 * or -1 on enumeration failure. */
int partition_total_mb(const char *target);

/* Remove an APA partition by bare name. Caller passes the same
 * unprefixed name used by partition_exists; this function adds the
 * "hdd0:" prefix internally. apaRemove() also deletes any
 * sub-partitions chained to it. Returns 0 on success, negative
 * errno. */
int partition_remove(const char *target);

/* Create the APA partition + chain any planned sub-partitions +
 * write the HDL header zone via fileXioFormat. On format failure
 * the half-created partition is removed so the disk doesn't
 * accumulate garbage. */
int execute_install(const install_plan_t *plan);

/* Mount hdl0: against the named partition and stream the ISO into
 * the partition's data area in 1 MB chunks. Renders a 2-line
 * progress bar with throughput / elapsed / ETA, refreshed each
 * percent and at least once per wall-second. Pressing Triangle
 * during the copy aborts it. Returns STREAM_OK when the whole ISO
 * was written, STREAM_CANCELLED if Triangle was pressed, or
 * STREAM_ERROR on any read/write/mount error. The caller owns
 * removing the partition on any non-OK result. */
int stream_iso_to_partition(const install_plan_t *plan, const char *iso_path);

/* Walk hdd0: collecting partitions of type APA_TYPE_HDL (0x1337).
 * Writes up to `max` bare names + total sizes in MB (including
 * sub-partitions) into the caller's arrays. If `truncated` is
 * non-NULL, sets *truncated = 1 when more than `max` main HDL
 * partitions exist. Returns the count, or -1 on enumeration failure. */
int list_hdl_partitions(char names[][33], uint32_t sizes_mb[], int max,
                        int *truncated);

#endif
