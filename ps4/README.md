# reVC for PS4

reVC (the reverse-engineered GTA Vice City) as PS4 homebrew, built with the
[OpenOrbis toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain).
It renders with librw's OpenGL backend on Sony's own GLES 2.0 driver (Piglet),
plays sound through OpenAL Soft on the PS4's audio out, and reads the game's
data from **your own copy of GTA Vice City for PC**.

**No game data is included.** The PKG only has the program and reVC's own
extra files (the PlayStation button icons, the updated texts...).

> **Status:** built and packaged, not yet run on a console. Everything
> PS4-specific follows what's been proven on hardware by other PS4 homebrew
> (ioQuake3-PS4, OpenOrbis' samples, reVC-PS3's streaming), but expect bugs.
> If something goes wrong, the log says what happened (see below).

## What you need

- A PS4 that runs homebrew (GoldHEN).
- GTA Vice City for PC (any 1.0/1.1 copy, e.g. Steam).
- `libSceShaccVSH.sprx`: Piglet's shader compiler. The retail firmware doesn't
  have it; it's the same file RetroArch for PS4 needs (from a 4.74 devkit
  firmware). It can't be included here.

## Installing

1. Install `IV0000-REVC00001_00-REVCPS4000000000.pkg` (GoldHEN's package
   installer, or Debug Settings > Game > Package Installer). It's **reVC** on
   the home screen.
2. Copy, from your GTA Vice City installation, these folders into
   **`/data/reVC`** on the PS4 (with an FTP client and GoldHEN's FTP server):

   | Folder   | What                                                  |
   |----------|-------------------------------------------------------|
   | `anim`   | animations                                            |
   | `audio`  | sound effects and the radio stations (big)            |
   | `data`   | the game's data and `main.scm`                        |
   | `models` | `gta3.img`, `gta3.dir` and the other models/textures  |
   | `txd`    | the loading screens                                   |
   | `TEXT`   | the game text (`american.gxt`, ...)                   |
   | `mp3`    | optional: your own music for the MP3 player station   |

   The `movies` and `mss` folders aren't needed. Letter case doesn't matter.
   A folder `reVC` at the top of a USB drive (`/mnt/usb0/reVC`) works too.
3. Copy `libSceShaccVSH.sprx` to **`/data/reVC/modules/`** (or to
   `/data/self/system/common/lib/`, where other homebrew looks for it).
4. Start reVC.

If the files or the shader compiler aren't found, reVC shows what's missing
and where it looked instead of starting: copy them and press **Cross** to
check again (a USB drive plugged in afterwards is noticed by itself), or
**Circle** to quit. If even the graphics driver can't start, the missing
files are listed in a system message box instead (**OK** checks again), and
then the graphics error is shown.

## Controls

The PS2 layout (reVC's default gamepad setup):

| Button        | On foot                          | In a vehicle                 |
|---------------|----------------------------------|------------------------------|
| Left stick    | move                             | steer                        |
| Right stick   | camera                           | camera                       |
| Cross         | sprint                           | accelerate                   |
| Square        | jump                             | brake / reverse              |
| Circle        | attack                           | fire                         |
| Triangle      | enter a vehicle                  | exit                         |
| R1            | target                           | handbrake                    |
| L1            | answer the phone                 | change radio station         |
| L2 / R2       | previous / next weapon           | look left / right            |
| L3            | crouch                           | horn                         |
| R3            | look behind                      | sub-missions (taxi, police…) |
| D-pad         | walk (as the left stick), menus  |                              |
| Touch pad     | change camera view (SELECT)      |                              |
| OPTIONS       | pause menu                       |                              |

Everything can be changed in *Options > Controls*, and the button icons
are the DualShock 4's (*Controller Type*).

## Files

Everything is in the game folder (`/data/reVC`, or the USB drive's):

- `revc.log` — the log of the last run (`revc.old.log`: the one before).
  It's always in `/data/reVC`. Please send it with any report. An empty
  `/data/reVC/nolog.txt` turns it off.
- `userfiles/` — the saves (`GTAVCsf*.b`) and the settings.
- `reVC.ini` — reVC's settings.
- `/data/reVC/render1080p.txt` — create this empty file and restart to render
  at 1080p. By default, the game renders at 720p and scales to 1080p output.

## Building

On Linux, with clang and lld (LLVM 18 or newer), the .NET runtime (any version)
and the OpenOrbis toolchain (v0.5.4):

```sh
export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain
make -C ps4 -j$(nproc)          # -> ps4/IV0000-REVC00001_00-REVCPS4000000000.pkg
make -C ps4 DEBUG=1             # -O0 -g, asserts
make -C ps4 clean
```

PkgTool runs from the toolchain's framework-dependent build
(`bin/windows/PkgTool.Core.dll`) on whatever .NET is installed, because the
self-contained Linux build needs OpenSSL 1.x.

### Testing on a PC

`ps4/hosttest` builds the same code for Linux: the game and librw with the
PS4 defines (librw's GLES 2.0 path, the screen FBO), the PS4 layer
(`src/skel/ps4`: start-up, the set-up screen, the pad, the file wrappers),
with AddressSanitizer. Only Sony's functions are stand-ins
(`host_stubs.cpp`, a scripted pad) and Mesa's GLES 2.0 stands in for Piglet
(`host_gl.cpp`). With a PC copy of the game:

```sh
make -C ps4/hosttest -j$(nproc)
ps4/hosttest/run.sh "/path/to/Grand Theft Auto Vice City" HOST_SECONDS=75 HOST_SHOTEVERY=5 \
  HOST_PAD="12-12.2:4000,15-15.2:4000,18-18.2:4000"   # Cross x3: a new game
ps4/hosttest/run.sh none HOST_SECONDS=4 HOST_SHOTS=1  # the set-up screen
```

The frames go to `ps4/hosttest/build/shots`, the sound to
`build/data/sound.wav`, the log to `build/data/reVC/revc.log`.

On a Linux Wayland session with Mesa Zink and a Vulkan driver, prefix the
same host test command with `HOST_ZINK=1` to run the GLES renderer over
Vulkan. The `[gl] host GLES` line identifies Zink and the Vulkan device.
This mode exercises the OpenGL renderer through a Vulkan driver on the PC.

### Experimental native Vulkan renderer

The regular PS4 package uses Piglet. The opt-in Vulkan build installs as
**reVC Vulkan Test** (RVVK00002) and uses the same game directory and save
slots. It uses the console's missing-files dialog. Its first port uses the
standard librw pipelines at 1080p with vsync. Piglet-specific post-processing,
the custom world and vehicle pipelines, screen droplets, and the intro video
are unavailable in this build.

Build with a clean copy of the librw Vulkan branch at
`7f481fd7c619856dee6baa48c1f6f2cc8cc2eb2e` under `VULKAN_SDK/librw`. The
build copies that revision and applies `ps4/vulkan/librw-ps4.patch`. Use the
DolphinPS4 RADV SDK built for the Vulkan probe, with Vulkan headers under
`VULKAN_SDK/headers/include` and the Mesa archives under
`VULKAN_SDK/ps4/build/mesa`. The SDK also supplies the PacBrew zlib and cross-built
libc++ used by those archives. The probe source bundle includes the Mesa
patches and SDK build notes.

```sh
make -C ps4 VULKAN_SDK=/path/to/revc-vulkan-sdk -j$(nproc)
```

The result is `ps4/IV0000-RVVK00002_00-REVCVULKANTEST00.pkg`. Its log
`/data/reVC/revc.log` reports the VideoOut mode and the first submitted frame.
On hardware, verify the missing-files dialog, a new game, pause and resume,
and saving and loading a slot.

For a desktop test of the native renderer, build the same librw revision
with SDL3 and Vulkan, then run:

```sh
make -C ps4/hosttest -j$(nproc) VULKAN_LIBRW=/path/to/librw \
  VULKAN_HEADERS=/path/to/Vulkan-Headers/include \
  VULKAN_LIBRW_ARCHIVE=/path/to/librw-build/src/librw.a
HOST_NATIVE_VULKAN=1 ps4/hosttest/run.sh "/path/to/Grand Theft Auto Vice City" \
  HOST_SECONDS=38 HOST_SAVEAT=30 HOST_PAD="12-12.3:4000,15-15.3:4000,18-18.3:4000"
```

### How the port works

- **`src/skel/ps4/`** — the platform layer:
  - `ps4.cpp`: start-up and the main loop (from the SDL2 skeleton). The game
    runs on a thread with an 8 MB stack.
  - `ps4_gl.cpp`: Piglet: loads `libScePigletv2VSH` and `libSceShaccVSH`,
    `scePigletSetConfigurationVSH`, EGL at 1920x1080. glad gets the GL
    functions through wrappers (`ps4_glprocs.inc`, generated by
    `tools/mkglwrap.py`).
  - `ps4_fs.cpp`: finds the game folder; the path functions are wrapped at
    link time (`ld --wrap`) to keep the working directory in the process.
  - `ps4_ui.cpp`: the set-up and error screens (drawn on the CPU, shown with
    the firmware's precompiled texture shader, so they work without the
    shader compiler).
  - `ps4_input.cpp` (DualShock 4), `ps4_cdstream.cpp` (the `.img` reader
    thread), `ps4_mem.c` (the heap: a flexible-memory mspace), `ps4_log.cpp`.
- **librw** (`vendor/librw/src/gl`, `LIBRW_PS4`): the PS4 device; the screen is
  an FBO with a depth renderbuffer (Piglet's EGL has no depth buffer) drawn to
  the default framebuffer at each frame; GLES 2.0 fixes (unsized texture
  formats, complete mip chains only, NPOT textures clamped, separate depth and
  stencil attachments, the bone count from `GL_MAX_VERTEX_UNIFORM_VECTORS`).
- **OpenAL Soft 1.23.1** (`vendor/openal-soft-src`) with a `sceAudioOut`
  backend (`alc/backends/ps4.cpp`); MP3 and the radio's ADF decoded with
  [minimp3](https://github.com/lieff/minimp3) (`src/audio/oal/stream.cpp`).
- `src/core/config.h` (`__PS4__`): gamepad-only frontend, no `txd.img` (GLES 2.0
  can't read every mip level back to write it), no signal-based streaming.

## Credits

- The re3 team for reVC, and aap for librw.
- The OpenOrbis team for the toolchain and the Piglet sample.
- ioQuake3-PS4, whose hardware notes (Piglet's configuration, the EGL window,
  the pad buffer, the heap) this port relies on.
- reVC-PS3 (stingziz0u), for the streaming reader thread and the MP3/ADF
  decoder design.
- Chris Robinson and contributors for OpenAL Soft, lieff for minimp3.
- The start-up screen uses Noto Sans (SIL Open Font License 1.1).

Grand Theft Auto: Vice City is © Rockstar Games / Take-Two Interactive. This
project is not affiliated with or endorsed by Rockstar Games, Take-Two
Interactive or Sony Interactive Entertainment.
