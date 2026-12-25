# ps2-usbhdl

[![build](https://github.com/binkynz/ps2-usbhdl/actions/workflows/build.yml/badge.svg)](https://github.com/binkynz/ps2-usbhdl/actions/workflows/build.yml)
[![release](https://img.shields.io/github/v/release/binkynz/ps2-usbhdl?include_prereleases&label=release)](https://github.com/binkynz/ps2-usbhdl/releases)

A PlayStation 2 ELF that installs PS2 ISO games from a USB
mass-storage device directly onto the internal HDD in HDLoader
format — running entirely on the console, with no PC required.

## Why this exists

The mature PS2 game-install toolchain (`hdl-dump`, HDL Batch
Installer, PFS BatchKit Manager, WinHIIP) is all PC-side. The one
PS2-side installer,
[HDLGameInstaller](https://github.com/ps2homebrew/HDLGameInstaller),
only supports installing from the DVD drive or from a networked PC
— not from USB.

For users without a working USB-to-SATA adapter and without a
network-capable PS2 expansion adapter (e.g. fat consoles with
HDD-only Gamestar adapters), there is no existing path to install
games onto the internal HDD. `ps2-usbhdl` fills that gap.

## Status

**Alpha.** End-to-end install + boot validated on real hardware
(fat PS2 + Gamestar HDD adapter), against both a hand-built test
ISO and a real game — Ratchet & Clank (`SCUS_971.99`, NTSC-US,
~4 GB single-layer DVD). The full pipeline (USB read →
ISO9660 / SYSTEM.CNF parse → APA partition create + HDL header
format → ~67 min stream → OPL launch into title screen) is
confirmed working.

What works:

- Loads the standard IOP module stack plus HDLGameInstaller's
  HDL-aware IRXes (`ps2hdd-hdl.irx`, `hdlfs.irx`).
- Reads PS2 ISOs from FAT32 **and exFAT** USB sticks (exFAT
  support comes from PS2SDK's `bdmfs_fatfs`; file access uses
  64-bit offsets via `fileXioLseek64` so images over 4 GB are
  addressed correctly). Split-file sets (`<name>.iso.001` /
  `.002` / ...) are still supported for FAT32 sticks.
- Looks for ISOs in the USB root, `/DVD/` and `/CD/` (OPL
  layout); missing folders are ignored.
- Parses ISO9660 PVD (volume id, size from the full image file
  size, DVD vs CD detection) and walks the disc to extract the
  canonical startup id from `SYSTEM.CNF`.
- Detects dual-layer (DVD9) images from the layer-1 PVD, sets
  `Layer1Start = layer0_sectors - 16`, and counts the full image
  size (both layers) in `NumSectors`; a `.layer_break` sidecar is
  still accepted as a fallback.
- Plans the install: APA partition name (`PP.HDL.<startup>`),
  main + sub bucket sizing, and HDL `FormatArgs`. If any selected
  ISO has an invalid plan (bad PVD, unsupported size, duplicate
  partition name) the whole batch is stopped before anything is
  deleted or written.
- Checks free HDD space against the total partition requirement
  (including space reclaimed by confirmed replacements) *before*
  deleting or writing anything.
- Controller-driven UI: top-level mode picker (install / manage
  / exit) that returns to the main menu after each flow,
  scrolling multi-select list (D-pad with hold auto-repeat,
  Circle toggle, Cross confirm, Triangle abort), and a 10-second
  countdown that can be cancelled with Triangle.
- Install mode: asks before replacing an installed game, creates
  and formats an HDL partition, chains sub-partitions for
  >4 GB games, and streams the ISO with a visual progress bar
  (throughput, elapsed, ETA). Triangle cancels the copy; any
  failure or cancellation removes the partial partition.
- Manage mode: lists existing HDL partitions on the HDD with
  sizes; multi-select + delete with the same cancellable
  countdown.
- Batch install: pick N ISOs in one run; per-game success /
  failure summary at the end. Cancelling a copy stops the batch
  and removes the partial installation.

## Hardware target

- Fat PS2 (SCPH-3xxxx through 5xxxx), mod-chipped to run unsigned
  ELFs, with a Sony Network Adapter or a compatible third-party
  adapter (notably the HDD-only Gamestar variants — those have no
  Ethernet, which is the case this tool was written for).
- Internal HDD formatted with the APA partition scheme. Tested on
  a 1 TB SATA-via-IDE-bridge drive.
- USB mass-storage device formatted FAT32 or exFAT, containing PS2
  ISO images in the root, `DVD/`, or `CD/`.

OPL (Open PS2 Loader) installed on the HDD is recommended for
launching the resulting partitions; HDD-OSD also works.

## Quick start (using the installer)

1. Build the installer ELF and a tiny test ISO:

   ```sh
   just all
   ```

2. Stage everything on a USB stick:

   ```sh
   just deploy /dev/sdb       # block device path or mount dir
   ```

   This copies `dist/ps2-usbhdl.elf` and any built test ISOs.
   `just usb-list` shows candidate device paths.

3. Unmount, plug into the PS2, run `ps2-usbhdl.elf` via uLaunchELF.

4. Pick a mode at the top-level menu with the D-pad and **X**
   (install / manage / exit); **Triangle** also exits. After a
   flow finishes, press any button to return to the main menu.

5. In install mode: pick ISOs with the D-pad (hold to scroll
   through long lists), **Circle** to toggle, **X** to start the
   batch (auto-selects current row if nothing toggled),
   **Triangle** to abort. The plan and free-space check run
   first; after confirming replacements, a 10-second WET RUN
   countdown starts — **Triangle** cancels it. Each partition is
   then created, formatted, and streamed over USB 1.1 (~1 MB/s;
   ~67 minutes for a 4 GB ISO). **Triangle** during the copy
   cancels it and deletes the partial partition.

6. Boot OPL — installed titles appear in the HDD games list.

## Building from source

Build environment is the [`ps2dev/ps2dev`](https://hub.docker.com/r/ps2dev/ps2dev)
Docker image with `make`, `bash`, GCC's gmp/mpfr/mpc deps, and
`cdrkit` layered on top (see `Dockerfile`). Host-side task running
goes through [`just`](https://github.com/casey/just):

```text
just            # list recipes
just build      # compile dist/ps2-usbhdl.elf
just test-iso   # build dist/test.iso (~820 KB hello-world)
just all        # both
just deploy DEV # stage build outputs onto USB (mounts/unmounts as needed)
just usb-list   # find candidate USB block devices
just clean      # remove build/ and dist/
```

The Docker image is built and cached on first run; subsequent
builds are fast. No native PS2SDK install required on the host.

## Project layout

```
ps2-usbhdl/
├── CLAUDE.md          # working context for Claude Code sessions
├── Dockerfile         # ps2dev/ps2dev + make + cdrkit
├── Makefile           # PS2SDK build rules (runs inside container)
├── README.md
├── justfile           # host-side task runner
├── src/
│   ├── main.c         # entrypoint + install / manage flows
│   ├── iop.c / iop.h  # IOP reset + embedded IRX loader
│   ├── iso.c / iso.h  # ISO9660/SYSTEM.CNF parser + split-ISO reader
│   ├── hdl.c / hdl.h  # APA/HDLFS partition ops + streaming copy
│   └── ui.c / ui.h    # controller-driven debug-screen UI
├── test/
│   ├── main.c         # hello-world ELF that goes inside test.iso
│   ├── system.cnf     # static SYSTEM.CNF for test.iso
│   ├── build-iso.sh   # called by `just test-iso`
│   └── build-iso-large.sh # called by `just test-iso-large`
└── vendor/
    └── irx/
        ├── ps2hdd_hdl.irx   # HDL-aware fork of ps2hdd.irx
        ├── hdlfs.irx        # HDL filesystem driver (hdl0:)
        └── README.md        # provenance, GPLv2 note
```

The two vendored IRX modules come from
[HDLGameInstaller](https://github.com/ps2homebrew/HDLGameInstaller);
see `vendor/irx/README.md` for provenance and the license note.

## How it works

The installer brings up the standard PS2 IOP module stack
(iomanX/fileXio/poweroff/ps2dev9/ps2atad), plus HDLGameInstaller's
forked `ps2hdd-hdl.irx` instead of the standard `ps2hdd.irx`,
plus `hdlfs.irx`. After SBV patches enable `LoadModuleBuffer`,
modules load from RAM and the install flow is:

1. Mount USB via `bdmfs_fatfs` → list `*.iso` files (and
   `*.iso.001` split sets) in `mass:/`, `mass:/DVD/`, and
   `mass:/CD/`.
2. Read ISO9660 PVD from sector 16 → volume id, DVD/CD media
   type, layer-0 sector count, and the logical image size in 2 KB
   sectors (from the full file size, 64-bit, via `fileXioLseek64`).
   For dual-layer images a second PVD at sector `layer0_sectors`
   gives the layer break. Sizes come from the full file, never
   just the first layer.
3. Walk the root directory to find `SYSTEM.CNF` → extract
   startup id (e.g. `SCUS_971.99`).
4. Pick an APA size bucket (`128M` / `256M` / `512M` / `1G` /
   `2G` / `4G`) for the main partition; spill into sub-partitions
   if the ISO + 4 MB header reserve exceeds 4 GB.
5. Validate every selected plan and sum the required partition
   sizes; abort before any HDD change if a plan is invalid or the
   HDD (free space + confirmed replacements) cannot hold the batch.
6. `fileXioOpen("hdd0:<name>,,,<size>,HDL", FIO_O_WRONLY |
   FIO_O_CREAT | FIO_O_TRUNC, 0644)` creates the partition.
7. Build a 232-byte `HDLFS_FormatArgs` (CompatFlags, DiscType,
   NumSectors, Layer1Start, GameTitle, StartupPath) and call
   `fileXioFormat("hdl0:", "hdd0:<name>", &args, sizeof(args))`
   to write the HDL header zone.
8. `fileXioMount("hdl0:", "hdd0:<name>", FIO_MT_RDWR)` exposes
   the partition's data area; `fileXioOpen("hdl0:", FIO_O_RDWR)`
   opens it for sequential I/O at offset 0 = start of game data.
9. Stream the ISO in 1 MB chunks USB → `hdl0:`. `hdlfs.irx`
   routes writes across the main + sub-partitions transparently.
   Triangle is polled every chunk; on cancel or error the copy
   stops and the partial partition is removed.

## Limitations and future work

The path that's been validated covers single-layer DVDs up to
~4 GB on a single APA partition. Beyond that, several things are
known-incomplete:

- **OPL compatibility modes.** Some games launch to a black
  screen with default OPL settings and need one or more of OPL's
  per-game compatibility modes enabled (press Triangle on the
  game in OPL's HDD list). Devil May Cry 1 (NTSC-US) needs Mode 1
  ("IOP: HDD module"), for example. The installer doesn't ship a
  compat database; if a freshly installed game won't boot, try
  Mode 1 first.
- **DVD9 layer-break detection.** Dual-layer images are detected
  automatically when the second ISO9660 PVD is present at sector
  `layer0_sectors` (matching hdl-dump); `Layer1Start` is then
  `layer0_sectors - 16`. If an image lacks that PVD, a sidecar
  override is accepted: `mass:/<iso-path>.layer_break` containing
  the layer-1 start sector as a decimal integer. ISOs over 4.5 GB
  with neither trigger a `WARNING` line in the install plan;
  install still proceeds with `Layer1Start = 0`, which breaks for
  true DVD9.
- **exFAT / non-FAT filesystems.** Only `bdmfs_fatfs` is embedded;
  exFAT works when the PS2SDK build ships `bdmfs_fatfs` with
  exFAT + LBA64 enabled (current PS2SDK does). NTFS is not
  supported. For FAT32 sticks and ISOs over the 4 GB single-file
  limit, use the split-file workflow:

  ```sh
  just split-iso ~/Downloads/big-game.iso
  # produces big-game.iso.001, big-game.iso.002, ...
  cp ~/Downloads/big-game.iso.* /mnt/usb/
  ```

  The installer detects the `.001` first-part suffix and streams
  across the parts as one logical ISO.
- **Resumable installs.** Streaming is not resumable, but a failed
  or cancelled copy now deletes its partial partition, so the HDD
  is not left with a broken game. Rerun the install from scratch.
- **No in-place progress save / no pause.** Cancelling restarts the
  game from zero (after removing the partial partition).
- **PCSX2 in-emulator testing.** Possible but blocked on
  PCSX2's spotty USB mass-storage support; would require
  refactoring the ISO source path (`cdrom0:` or embedded blob).

## Credits

- [HDLGameInstaller](https://github.com/ps2homebrew/HDLGameInstaller)
  by SP193 — the source of the vendored IRXes and the canonical
  reference implementation of the PS2-side HDL install protocol.
- [hdl-dump](https://github.com/ps2homebrew/hdl-dump) — reference
  for the HDL on-disk format and the APA bucket sizing rules.
- [PS2SDK](https://github.com/ps2dev/ps2sdk) — the IRX modules
  and EE/IOP toolchains.
- [Open PS2 Loader](https://github.com/ps2homebrew/Open-PS2-Loader)
  — the launcher for the resulting HDL partitions.

## License

GPLv2 by inheritance from the vendored HDLGameInstaller IRX
modules.
