# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses
[SemVer](https://semver.org/).

## [Unreleased]

### Added
- The native Linux host on `runtime/win32hle` (`src/linux/main.c`,
  `build-linux.sh`, `cmake/linux-i386.cmake`, `setup.sh`): gcc `-m32` and
  SDL2, no Wine. From the title through New Game into mission 1, in flight by
  the keyboard, with the game's sound.
- On Linux, what its unseen dialogs need: `--start` presses a Quick
  Configuration button (Main Menu by default), and Save Game and Restore
  Game take `data/saved.hel` (`--save NAME`) for the file dialog's answer.
- On Linux, `--wav`, `--key VK@S:MS` (a held key), `--type TEXT@S` (a cheat
  code typed in flight) and `--windows`.
- `docs/bringup.md`, "Linux": each wall and its fix, a save and a restore,
  and every mission loaded in turn with `IMSTUCK`.

## [0.1.0] - 2026-12-06

### Added
- The lift on pcrecomp main: `tools/catalog.py` (`cpp/rtti.py` seeds, padded
  data pointers, `disasm32`) and `run_lift.py` (`drive32`): 9,361 functions,
  0 errors, no IDA.
- The Windows host on `runtime/native32` (`src/runtime/host.c`): from the
  title through New Game and the movies into the first mission.
- The remaster: pcrecomp's shared presenter (any window size, F11/Alt+Enter
  and the game's own F4, F10, `hellbender-recomp.ini`, `--res`), an XInput
  pad as the game's joystick, and a WAV tap of the game's sound (`--wav`);
  `--classic` for the original windows.
- The movies play from a copied game folder: `[CD-ROM]` paths that are empty
  or name a drive that is gone are answered with the folder's own
  `system\Story` and PODs.
- Headless runs: `--headless`, `--watchdog`, `--key`, `--shot`, `--fake-pad`;
  `tools/vm.sh` for the netlab test VM.
- `Setup.cmd`/`tools/setup.ps1`, `launcher/launcher.json` and the installer
  workflow (Windows).
- `docs/bringup.md`: each wall and its fix.

### Removed
- The IDA-seeded pipeline (`gen_imports.py`, the IDA function log, the
  hand-written import table).
