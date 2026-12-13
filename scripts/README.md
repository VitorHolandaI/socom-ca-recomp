# scripts

Scripts for someone who cloned the repository and owns a SOCOM CA disc.
`../socom.sh` runs them for you; its parts are in `installer/`.

- `build_socom.sh`: from disc to runner. Takes `SCUS_975.45` out of the disc
  image, cuts the engine out of the savestate into a merged ELF
  (`../tools/socom_recipe/`), builds `ps2_recomp`, recompiles the game with the
  config in `socom/`, reads the vector unit microprograms from the ELF and builds
  `ps2EntryRunner`. Needs `SOCOM_ISO` and, the first time, `SOCOM_SAVESTATE`.
  `--recomp-only` stops before the runner. Everything goes to `<SOCOM_WORK>/`.
- `play_socom.sh`: starts the game. PC keyboard and mouse by default
  (`SOCOM_PC=0` turns them off), `SOCOM_SIGHT` sets the mouse aim, and
  `SOCOM_FPS=60`, `SOCOM_GPU=1`, `SOCOM_VOICE=1` are optional. Full HD 16:9.
  Memory card in `<SOCOM_WORK>/memcard0.ps2`. Uses the PGO runner if present;
  dumps textures with `SOCOM_HD_DUMP=1` and loads `<SOCOM_WORK>/tex_hd_4x`
  (`SOCOM_HD=0` turns it off).
- `./socom.sh --help` lists all installer/launcher flags (`--best`,
  `--fps`, `--gpu`/`--no-gpu`, `--voice-mode`/`--no-voice-mode`,
  `--pc-controls`/`--pad`, `--sight-mod`/`--no-sight-mod`, `--dump-textures`,
  `--upscale-textures`, `--no-hd`, `--build-only`).
- `./socom.sh --best` turns on GPU, voice, experimental 60 FPS (in progress), PGO, and loads HD textures if already generated (upscaling stays manual).
- `record_socom.sh`: two play rounds that save the training savestate for PGO.
- `optimize_socom.sh`: builds the PGO runner into `<SOCOM_WORK>/fast` through
  `../tools/pgo/build_pgo_runner.sh`.
- `extract_textures.sh`: the one to run for HD textures. You play, the game
  saves every texture it shows, and on closing they are enlarged with AI. Only
  what appeared on screen is extracted; load savestates to visit more places.
- `textures_socom.sh`: enlarges `<SOCOM_WORK>/tex_dump` 4x with Real-ESRGAN
  (downloaded by the user) through `../tools/medicao/upscale_hd_textures.py`.
- `socom/`: recompiler config (TOML template and function list).
- `test_socom_boot_regression.sh`: boots the game for `BOOT_TIMEOUT` seconds and
  checks the boot.

## Use
```sh
./socom.sh --help                                      # all options and env vars
./socom.sh ~/socom-ca.iso                              # everything, step by step
./socom.sh --fps 30 --pc-controls --sight-mod --voice-mode ~/socom-ca.iso # 30 FPS + mic + sight mod
./socom.sh --dump-textures                             # play and save seen textures
./socom.sh --upscale-textures                          # enlarge dumped textures 4x
SOCOM_SIGHT=5 ./socom.sh                               # slower mouse aim, saved
SOCOM_ISO=~/socom-ca.iso scripts/play_socom.sh
SOCOM_ISO=~/socom-ca.iso SOCOM_HD_DUMP=1 scripts/play_socom.sh && scripts/textures_socom.sh
```
Nothing generated (`build/`, `FUN_*.cpp`) goes into git.
