# Silent Hill for Dreamcast

A Sega Dreamcast port of *Silent Hill* (PlayStation, 1999), built on top of
**[sh1pc](https://github.com/SlickAmogus/sh1pc)** by SlickAmogus, the multiplatform port based
on the [Silent Hill PSX decompilation](https://github.com/shdecompilations/silent-hill-decomp)
(PsyCross + Claude). The game logic is the
original decompiled C code; the port replaces the PlayStation hardware layer with native
Dreamcast code (PowerVR rendering, AICA audio, GD-ROM streaming, VMU).

[Português](README.pt-BR.md)

> **No game data is included.** This repository contains source code only. To build a
> playable disc you need your own copy of *Silent Hill* for PlayStation. The build reads the
> files it needs from your disc image and converts them on your computer.
> This project is not affiliated with or endorsed by Konami.

## What works

- The whole game: all 42 maps, cutscenes rendered in-engine, enemies, items, menus.
- FMV movies (MDEC decoded on the SH-4) with their audio.
- Music, sound effects (PS1 SPU voices on the AICA) and CD-XA dialogue.
- 640×480 output (twice the PS1 resolution on each axis), bilinear filtering on 3D textures.
- VMU: saves with icon (visible in the Dreamcast BIOS menu) and an image on the VMU screen.
- Dreamcast controller; the options screen shows Dreamcast buttons.
- Runs on real hardware and in [Flycast](https://github.com/flyinghead/flycast).

Not done yet: SPU ADSR envelopes and reverb. Some heavy scenes run below 30 FPS.

## Controls

| Dreamcast | PS1 | Action |
|---|---|---|
| A | Cross | action / confirm |
| B | Circle | flashlight |
| X | Square | run |
| Y | Select | items and weapons |
| R trigger | R2 | aim |
| L trigger | L2 | look |
| Start | Start | pause / skip scene |
| L + Start | Triangle | map |
| C / Z | L1 / R1 | sidestep (controllers that have them) |

## Game disc you need

The NTSC-U (USA) release of *Silent Hill*, serial **SLUS-00707** (tested with v1.1).

The disc must be a single raw `.bin` image (2352-byte sectors, the usual `.bin/.cue` dump).
`build.sh` checks the serial and refuses other releases (PAL, Japan).

## Installation

Everything below runs on Linux (Ubuntu/Debian) or on Windows through
[WSL2](https://learn.microsoft.com/windows/wsl/install) with Ubuntu. Tested with
KallistiOS v2.2.2 (commit `74faced4`, GCC 13.2.0), Ubuntu 24.04, Python 3.12.

Projects used:

| Project | What it is | Link |
|---|---|---|
| silent-hill-decomp | Decompiled *Silent Hill* source code | https://github.com/shdecompilations/silent-hill-decomp |
| sh1pc | Multiplatform port this one is built on (`pc_port/`, `xbox_port/`, decompiled `src/`) | https://github.com/SlickAmogus/sh1pc |
| PsyCross | PsyQ compatibility layer (GTE), git submodule | https://github.com/SlickAmogus/PsyCross |
| KallistiOS | Dreamcast SDK and SH-4 toolchain | https://github.com/KallistiOS/KallistiOS |
| mkdcdisc | Writes the `.cdi` disc image | https://gitlab.com/simulant/mkdcdisc |

### 1. System packages

```sh
sudo apt update
sudo apt install build-essential texinfo libjpeg-dev libpng-dev libelf-dev git subversion \
                 python3 cmake wget meson ninja-build pkg-config libisofs-dev
```

### 2. KallistiOS and the Dreamcast toolchain

```sh
sudo mkdir -p /opt/toolchains/dc
sudo chown -R "$USER" /opt/toolchains/dc
git clone https://github.com/KallistiOS/KallistiOS.git /opt/toolchains/dc/kos
git -C /opt/toolchains/dc/kos checkout v2.2.2     # or 74faced4, the exact tested commit

# Cross compiler (sh-elf GCC 13.2); this step takes a while
cd /opt/toolchains/dc/kos/utils/dc-chain
make

# KallistiOS itself
cp /opt/toolchains/dc/kos/doc/environ.sh.sample /opt/toolchains/dc/kos/environ.sh
source /opt/toolchains/dc/kos/environ.sh
cd /opt/toolchains/dc/kos
make
```

Only the KallistiOS core is used (no kos-ports). More details:
[dc-chain README](https://github.com/KallistiOS/KallistiOS/tree/master/utils/dc-chain) and the
[Dreamcast wiki](https://dreamcast.wiki/Getting_Started_with_Dreamcast_development).

### 3. mkdcdisc

```sh
git clone https://gitlab.com/simulant/mkdcdisc.git ~/mkdcdisc
cd ~/mkdcdisc
meson setup builddir
meson compile -C builddir
sudo cp builddir/mkdcdisc /usr/local/bin/
```

### 4. This repository

```sh
git clone --recursive https://github.com/pedrobatistalopes/silent-hill-dreamcast.git
cd silent-hill-dreamcast
```

`--recursive` fetches PsyCross into `pc_port/PsyCross`. If you forgot it,
`build.sh` runs `git submodule update --init` for you.

## Building

```sh
cd silent-hill-dreamcast
./build.sh "/path/to/Silent Hill (USA).bin"
```

On WSL2, files on Windows drives are under `/mnt/c/...` (for example
`/mnt/c/Users/<you>/Downloads/Silent Hill (USA).bin`).

The result is `dc_port/build/cdi/silenthill.cdi` (about 480 MB). The script:

1. checks the disc image;
2. builds three data packs from it into `dc_port/build/cdi/`: `DISC.PAK` (game files, ~80 MB),
   `XA.PAK` (dialogue, ~125 MB) and `FMV.PAK` (movies, ~200 MB). They are only built once;
   delete them to rebuild;
3. compiles the game into `dc_port/bin/silenthill.elf`;
4. writes the `.cdi` with mkdcdisc.

Options (environment variables): `KOS_BASE=/path/to/kos` if KallistiOS is not in
`/opt/toolchains/dc/kos`, `MKDCDISC=/path/to/mkdcdisc`, `SH_DC_DATA=/output/folder`,
`FPS=1` (FPS counter on screen), `DEBUG=1` (log on the VMU, hang report on screen).

The disc always gets the same serial (`SHDC-00001`): Flycast keeps one VMU per disc serial,
so your saves survive rebuilds.

## Playing

- **Emulator:** open the `.cdi` in Flycast.
- **Dreamcast:** burn the `.cdi` to a CD-R (console must support MIL-CD) or copy it to an
  optical drive emulator (GDEMU, MODE, etc.).

## Technical notes

Port internals (rendering, audio, memory, SH-4 pitfalls, profiling) are documented in
Portuguese in [`dc_port/README.md`](dc_port/README.md).

## License

The port code (`dc_port/`, `build.sh`) is GPL-3.0-or-later, like sh1pc, the port it builds on.
See [`LICENSE`](LICENSE) and [`COPYRIGHT.md`](COPYRIGHT.md) for what applies to each part of
the tree (the decompiled code is not ours to license). *Silent Hill* is a trademark of Konami.
