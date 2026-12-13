# installer

Parts of `../../socom.sh`, the single command that goes from the disc to the
game. `socom.sh` is the entry point: it sources these three files and runs, in
order, configuration, checks, build and `../play_socom.sh`.

- `config.sh`: answers and options kept in `~/.config/socom-ca/config.env`
  (`load_config`, `save_config`, `ask`). The environment wins over the file,
  which is read as data and never sourced.
- `requirements.sh`: checks only, installs nothing. Lists everything missing at
  once and checks that the disc image is SCUS-97545.
- `stages.sh`: builds with `../build_socom.sh` and leaves a mark with the commit
  and disc in `<SOCOM_WORK>/stages/`, so the next run skips it.

The savestate comes from `../../tools/socom_recipe/pcsx2_capture.py`, which
boots the disc in the player's PCSX2 (`SOCOM_PCSX2`, `SOCOM_PCSX2_DIR`).
`SOCOM_SAVESTATE` with a ready `.p2s` skips it.

- `extras.sh`: `--best` (GPU, voice, 60 FPS, HD textures, optimization; only
  fills what was not chosen) and the optimization step. PGO needs a firefight
  saved with `F1`; the first session records it and the next run optimizes.
