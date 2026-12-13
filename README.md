# SOCOM: U.S. Navy SEALs Combined Assault on PC (a PS2Recomp fork)

A fork of [PS2Recomp](https://github.com/ran-j/PS2Recomp) (GPL-3.0) that runs
*SOCOM: U.S. Navy SEALs Combined Assault* (NTSC-U, SCUS-97545) as a native PC
program. The project recompiles the game to C++ and runs it on its own runtime
(`ps2xRuntime`, `ps2xIOP`). This repository **does not contain the game**: no disc,
no executable and no code generated from it. You need your own copy of the disc.

> **Work in progress:** this port is not complete and things are still missing or untested across the full campaign. Expect rough edges.
>
> Note: this was made with AI, so no promises, I just like this game and wanted to play it again in a different way :)

## Legal notice
- We do not distribute any ISO, BIOS, executable, game engine image (S3CORE),
  savestate or generated game C++. All of that is produced on your machine from
  your own disc and stays out of git (`build/`, `~/.local/share/socom-ca/`).
- The repository holds only our own code and one configuration file with function
  addresses and names (`scripts/socom/`) used by the recompiler. It holds no game
  instructions or data.
- Use only a copy you are entitled to use. The project does not support piracy.
- SOCOM, PlayStation and PlayStation 2 are trademarks of their respective owners
  (including Sony Interactive Entertainment). This project is independent and is
  not affiliated with, endorsed by or sponsored by them.
- The project contains no keys and implements no decryption. It only reads the RAM
  of a savestate that your own emulator produced, with your disc and your BIOS.

## Acknowledgments
This project would not exist without the work of the PlayStation 2 recompilation
and emulation community:
- **[PS2Recomp](https://github.com/ran-j/PS2Recomp)** (`ran-j` and contributors,
  GPL-3.0) — the PS2 static recompiler, runtime, and IOP emulator this fork is
  built on.
- **[PCSX2](https://github.com/PCSX2/pcsx2)** and the PlayStation 2 emulation
  community — for hardware documentation, EE/VU/GS/IOP reference behavior, and
  the PINE interface used to capture the initial savestate on your own machine.
- **[N64Recomp](https://github.com/N64Recomp/N64Recomp)** — for inspiring
  PS2Recomp and static console recompilation.
- **Open-source libraries and tools** — [raylib](https://github.com/raysan5/raylib),
  [ELFIO](https://github.com/serge1/ELFIO),
  [toml11](https://github.com/ToruNiina/toml11),
  [fmt](https://github.com/fmtlib/fmt),
  [Dear ImGui](https://github.com/ocornut/imgui), and
  [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN) (optional
  user-installed upscaler).
- The **SOCOM** and PS2 preservation communities.

## Videos
- **Visual comparison (PS2 1x vs PCSX2 3x vs PC port in Full HD + HD textures + 16:9):**
  https://www.youtube.com/watch?v=5fYl-wrSRP4

  [![Visual comparison](https://img.youtube.com/vi/5fYl-wrSRP4/hqdefault.jpg)](https://www.youtube.com/watch?v=5fYl-wrSRP4)

- **Gameplay (PC keyboard/mouse, over-the-shoulder camera, voice commands, HD textures):**
  https://www.youtube.com/watch?v=h8NPBMgyHvE

  [![Gameplay](https://img.youtube.com/vi/h8NPBMgyHvE/hqdefault.jpg)](https://www.youtube.com/watch?v=h8NPBMgyHvE)

## What you need
- Linux with `cmake`, a C++ compiler with SSE4.1, `python3` **3.14 or newer** (the
  savestate is a zip with zstd). If your `python3` is older, get 3.14 with
  [`uv`](https://docs.astral.sh/uv/): `uv python install 3.14`, then run the build
  as `uv run --python 3.14 scripts/build_socom.sh` (the script suggests this when it
  finds an older Python; this route was not tested on a machine with an old Python), `bsdtar`
  (libarchive), `git` and `ninja`.
- The game ISO (SCUS-97545, NTSC-U).
- A **PCSX2 savestate** taken after the game has loaded (first logo screen). This
  needs PCSX2 and **your own** BIOS. See step 1.
- Space: several GB free for the build, plus 4 GB for the extracted disc.

## How to build
**One command:** `./socom.sh ~/socom-ca.iso` checks your tools, asks once for what is
missing (the path to your PCSX2 — native/AppImage or
`SOCOM_PCSX2="flatpak run net.pcsx2.PCSX2"`), captures the savestate of step 1
automatically via PINE, builds and starts the game at **30 FPS by default**
with PC keyboard + mouse aim and over-the-shoulder camera enabled (`--pad`
switches to PS2 pad keys; `H`/`F6` toggles camera shoulder in-game). No PGO
training is needed for 30 FPS; it installs nothing. Combine flags as needed
(for example `./socom.sh --fps 30 --pc-controls --sight-mod --voice-mode ~/socom-ca.iso`),
or run `./socom.sh --help` to list all options and environment variables.

**Best quality (`--best`):** `./socom.sh --best ~/socom-ca.iso` turns on GPU
vertices (`SOCOM_GPU=1`), voice commands, experimental 60 FPS target (in
progress), HD texture loading (if already generated via
`scripts/textures_socom.sh`; it never runs AI upscaling automatically on exit)
and profile-guided optimization (PGO). The first run plays right away; press
**`F1`** once during a firefight to save a training state, and the next run of
`./socom.sh --best` automatically builds the PGO-optimized runner (~45 min) for
higher FPS (30 FPS+ stable; 60 FPS is still in progress and depends on
hardware/scene).

The manual steps below are what `socom.sh` runs, plus the optional PGO steps:

1. **Savestate.** Open the game in PCSX2 and save a state (F1) **at the first logo**,
   right after it appears. To hit the right moment, press Pause when the logo shows
   and save while paused. Take 2 or 3 states in different slots (F2 changes slot;
   avoid slots you already use). Flatpak savestates live in
   `~/.var/app/net.pcsx2.PCSX2/config/PCSX2/sstates/`.
   - **Too early** (before the logo): `build_socom.sh` refuses and explains why.
   - **Too late** (after the memory card screen): the script accepts it, but the
     game **crashes** on a cold start (call through a null pointer). Measured: a
     logo state differed by 13 bytes from the reference dump and booted; one taken
     after the memory card differed by about 22 thousand and crashed.
   Why: the game's engine only exists assembled in RAM while the game runs; the
   savestate is how we read that RAM. See `tools/socom_recipe/README.md`.
2. **Build.**
   ```sh
   SOCOM_ISO=~/socom-ca.iso SOCOM_SAVESTATE=~/state.p2s scripts/build_socom.sh
   ```
   This assembles the merged ELF, recompiles the game (20 thousand functions),
   reads the vector-unit microprograms out of that ELF, translates them to C++ and
   builds the runner. The first build downloads dependencies from GitHub and takes a
   while; with `SOCOM_DEPS_DIR=<folder with the dependencies>` it downloads nothing.
   `--recomp-only` stops before building the runner.
3. **Play (30 FPS out of the box).**
   ```sh
   SOCOM_ISO=~/socom-ca.iso scripts/play_socom.sh
   ```
   The first run extracts the disc to `~/.local/share/socom-ca/disc`. Because step
   2 already compiles the VU1/VU0 microprograms from the merged ELF, this plain
   build runs at a stable 30 FPS out of the box. Steps 4 and 5 are **optional**
   and only needed if you want to push past 30 FPS (`SOCOM_FPS=60`,
   experimental / in progress).
4. **Record a training state (optional, for 30+ FPS / experimental 60 FPS PGO).**
   ```sh
   SOCOM_ISO=~/socom-ca.iso scripts/record_socom.sh
   ```
   Go through the menus into a mission, press `F1` during a firefight to save a
   training state, then close the window normally. Only the `F1` savestate is
   needed for step 5; the microprograms already come out of the ELF in step 2.
5. **Optimize with PGO (optional, for higher FPS).**
   ```sh
   SOCOM_ISO=~/socom-ca.iso scripts/optimize_socom.sh
   ```
   It builds an instrumented runner,
   runs it for a few minutes without a window (compiler profile-guided
   optimization) and rebuilds. It needs `ninja` and takes a long time. After it,
   `play_socom.sh` uses the fast runner automatically.

Everything produced by steps 4 and 5 is derived from your copy of the game and stays
in `~/.local/share/socom-ca/`. Never share or commit it.

## Quick guide
- **Memory card:** see "Saving the game" below.
- **PC controls (enabled by default in `play_socom.sh`):** keyboard + mouse aim
  (`SOCOM_SIGHT`, default `3`; higher is slower) plus over-the-shoulder camera
  (`--sight-mod` / `SOCOM_SIGHT_MOD=1` starts on the right shoulder; `H` or `F6`
  switches right/left/center in-game). Set `SOCOM_PC=0` (`--pad`) to return to
  the PS2 pad keyboard layout below. Details of every key and of the mouse (aim,
  fire, zoom, shoulder camera) are in `ps2xRuntime/src/lib/README.md` (in
  Portuguese).
- **PS2 pad keyboard layout (`SOCOM_PC=0`):**
  arrows = D-pad, `W A S D` = left stick, `Z X C V` = Square, Cross, Circle,
  Triangle, `Q` / `E` = L1 / R1, `1` / `3` = L2 / R2, `Enter` = Start,
  Right Shift = Select, Left / Right Ctrl = L3 / R3.
- **Debug panel:** `play_socom.sh` starts the game without the upstream ImGui
  debugger. Run with `SOCOM_DEBUG_UI=1` to get it back (`F1` toggles it, and also
  saves a runtime state).
- **Voice commands:** run with `SOCOM_VOICE=1` (or `PS2X_VOICE_MODE=psvr`) and a
  working microphone. The game listens while the Circle button is held (`C` by
  default; with PC controls, `Tab`, `Backspace` or the middle mouse button). An
  on-screen indicator shows while you talk.
- **Performance:** in an automated 90 s firefight benchmark on a Ryzen 5 5500X3D
  with the target raised to 60 FPS: **43.1 FPS** plain CPU, **50.5 FPS** plain +
  GPU vertices, and **59.8 FPS** with PGO + GPU vertices (99% of time at 55+
  FPS). Note: these numbers come from that automated test; in real gameplay
  moving across maps and full missions the frame rate still varies a lot and
  needs more testing, so 60 FPS is still experimental / in progress (30 FPS is
  the stable default). Other machines will differ; measurement tools are in
  `tools/medicao/`. Every optimization and what it gave is listed in
  [PERFORMANCE.md](PERFORMANCE.md).

## Saving the game
`play_socom.sh` inserts an emulated 8 MB memory card in slot 1, stored in
`~/.local/share/socom-ca/memcard0.ps2` (change it with `PS2X_MC_IMAGE`). The first
time:
1. At "No data on memory card", pick **CONTINUE**.
2. In the profile list pick an **EMPTY** slot, type a name and select **ENTER** on
   the on-screen keyboard.
3. Answer **YES**, choose **MEMORY CARD slot 1**, and **YES** to format it.

On the next start the game loads the profile by itself. Back up the save by copying
that one file. It is a raw image without ECC, so it is not interchangeable with
PCSX2 memory card files.

## Picture
`play_socom.sh` renders in Full HD by default (internal scale 3), in 16:9 through the
game's own anamorphic mode, with 16x anisotropic filtering and sharpening. The window
starts small: make it full screen with your window manager (Hyprland: `Super`+`F`).
To change: `PS2X_GL_SCALE=1..6` (6 = 4K), `PS2X_WIDESCREEN=0` (original 4:3),
`PS2X_GL_ANISO=1`, `PS2X_GL_POST=fxaa|both`.

## Optional features
Set these environment variables in front of `scripts/play_socom.sh`. Names come from
the code (`ps2xRuntime/src/lib/`); they were not all re-tested from a clean clone.
- `PS2X_PC_CONTROLS=1`: keyboard and mouse layout (see the quick guide above).
- `PS2X_VOICE_MODE=psvr`: microphone voice commands.
- **HD textures with AI (optional, always manual, generated on your machine):**
  Upscaling is never run automatically when closing the game so it does not keep
  using CPU/GPU/RAM in the background.
  1. Install the upscaler once. [Real-ESRGAN ncnn](https://github.com/xinntao/Real-ESRGAN)
     is a third-party tool that needs a Vulkan GPU; it is not part of this repository.
     ```sh
     W=~/.local/share/socom-ca/realesrgan
     curl -L -o /tmp/realesrgan.zip https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-ubuntu.zip
     mkdir -p $W && bsdtar -xf /tmp/realesrgan.zip -C $W && chmod +x $W/realesrgan-ncnn-vulkan
     ```
  2. Collect textures: `./socom.sh --dump-textures` (or
     `SOCOM_ISO=~/socom-ca.iso SOCOM_HD_DUMP=1 scripts/play_socom.sh`),
     visit the places you want in HD, then close the game.
  3. Enlarge them 4x manually: `./socom.sh --upscale-textures` (or
     `scripts/textures_socom.sh`, uses `uv`). Or run
     `SOCOM_ISO=~/socom-ca.iso scripts/extract_textures.sh` to do steps 2 and 3
     in one explicit command.
  4. Play as usual; `play_socom.sh` loads them automatically if present.
     `./socom.sh --no-hd` (or `SOCOM_HD=0`) turns them off. Repeat steps 2 and 3
     for new areas.

  The textures are derived from the game, so they stay in `~/.local/share/socom-ca/`
  and are never committed or shared.

## What this fork adds to PS2Recomp
- **Boot and IOP:** DMA/GIF and SIF fixes so the game gets past the loader and
  reaches the title screen.
- **Voice:** microphone voice commands (`lgaud` plus capture through miniaudio),
  with an on-screen indicator while the talk button is held. Use
  `PS2X_VOICE_MODE=psvr`.
- **CPU:** correct HI/LO and HI1/LO1 handling in PMFHL, PMULTH and PHMADH.
- **Graphics and VU:** an OpenGL renderer, ahead-of-time compiled VU1
  (`tools/vu1_aot/`) and a native C++ path for vertex transforms.
- **Tooling:** measurement and PGO in `tools/` (`tools/medicao/`, `tools/pgo/`).
Every folder has its own README with the details (some are still in Portuguese).

## Known limits
- The memory card is new: simple saves and reloading a profile were checked,
  campaign progress across a mission was not yet. Slot 2 is always empty.
- The savestate step is required; "ISO only" is not supported yet.
- Experimental: the game runs, but parts are incomplete.
- Voice recognition is the game's own and can be inaccurate.

## Credits and license
Based on [PS2Recomp](https://github.com/ran-j/PS2Recomp) by `ran-j` and
contributors (GPL-3.0, see [LICENSE](LICENSE)). Changes in this fork use the
same license. For documentation on the upstream recompiler itself, see the
upstream repository.
