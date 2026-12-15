# Hellbender: Static Recompilation

Static recompilation of **Hellbender** (Terminal Reality for Microsoft, 1996),
the sequel to [Fury3](https://github.com/sp00nznet/fury3) on the same
voxel-terrain engine, from its shipping `HELLBEND.EXE` to native C. A 32-bit
host runs the lifted game on Windows, through Windows' own DLLs, and on
Linux, through pcrecomp's own Win32 layer, with no Wine. No emulator, and
nothing from IDA: every line comes from the binary, through the
[pcrecomp](https://github.com/sp00nznet/pcrecomp) toolchain on its `main`
branch.

## Status

**v0.1.0, pre-alpha.** From a fresh clone it builds on Windows and on Linux
and plays from the title through New Game into the first mission, in flight,
on both. On Windows it has the presenter's window, a pad, sound and the
movies. On Linux it has the game's sound, Save Game and Restore Game, and
every mission loads (the `IMSTUCK` cheat, one after another); its dialogs
are not drawn, and it has no movies and no pad yet. Saving and the later
missions are untested on Windows, and multiplayer on both.

| Stage | State |
|---|---|
| Version recompiled | `HELLBEND.EXE`, 1,685,504 bytes, MS Link 3.10, MFC 4; byte-identical to the retail disc's; no copy protection in the file |
| Lift | 9,361 functions in the dispatch table, 87.9% of `.text`, **0 errors**; pcrecomp `cpp/rtti.py`, `disasm32` and `drive32`, no IDA |
| Windows | `runtime/native32`: the title, New Game (F2), the movies, and mission 1 in flight, headless on the test VM |
| Linux | `runtime/win32hle`, gcc `-m32` + SDL2: the title, New Game (F2) and mission 1 in flight by the keyboard, Save Game and Restore Game, and each mission in turn (`--type IMSTUCK`), headless on Ubuntu 24.04 |
| Window | pcrecomp's presenter: any window size, `--res` for the game's screen, F11/Alt+Enter or the game's own F4, F10, `hellbender-recomp.ini`; `--classic` is the game's own windows |
| Pad | an XInput pad as the game's joystick (its own flight model and bindings), proven with `--fake-pad` |
| Sound | the game's own 11 kHz stereo mix through waveOut; a muted run's `--wav` tap proves it, on both |
| Movies | Smacker's, from the game folder's `system\Story` when the .ini names no CD |
| Setup | `Setup.cmd` and the installer (Windows), proven from a fresh clone on netlab; `setup.sh` (Linux) |

[docs/bringup.md](docs/bringup.md) logs each wall and its fix.

## Screenshots

All of these come from the recompiled game, in headless runs on netlab.

| Title | Intro movie | Mission 1 |
|:---:|:---:|:---:|
| ![The title](docs/screenshots/title.png) | ![The intro movie](docs/screenshots/intro.png) | ![Mission 1](docs/screenshots/mission1.png) |

![Mission 1 on Linux (win32hle, Ubuntu 24.04): after the throttle, by the keyboard](docs/screenshots/linux-mission1.png)

## What the remaster adds

- **Its window:** pcrecomp's shared presenter. The window is resizable to any
  size, and the picture is scaled sharp, with no blur. F11, Alt+Enter or the
  game's own F4 (Full Screen) gives borderless fullscreen. F10 opens the
  settings (scaling, the pad, the window). The window's place and size are
  kept in `hellbender-recomp.ini` beside the program.
- **A larger screen:** `--res 1280x960` (or `[display] resolution` in the
  .ini) is the size the game is told its view has; it stretches its picture
  to it.
- **An Xbox pad:** it drives the game's own joystick code, so the analog
  flight model and the game's button settings apply.
  - Left stick: pitch and yaw.
  - A or RT: fire. B: next weapon.
  - RB and LB: throttle up and down.
  - Right stick: roll.
  - Y: Enter. Start: Esc.
- **Sound:** the game's own effects and music. `--wav FILE` saves what it
  plays.
- **Movies from a copied folder:** the game looks for its movies on the CD,
  by the path its setup wrote. When that path is empty or gone, the host
  answers with the game folder's own `system\Story`.
- **`--classic`:** the game as it was, in its own windows.

![The pad alone, --fake-pad on the test VM, at 1280x960: before (top left), left stick right (top right), A fires (bottom left), left stick up (bottom right)](docs/screenshots/pad.png)

## Getting Started

You need **your own Hellbender** CD. The game folder is the one its setup
makes, or the CD's files copied out:

- `HELLBEND.EXE` and `SMACKW32.DLL`;
- `system\GAME.POD`, `STARTUP.POD`, `HELLBEND.INI` and `HELLBEND.INF`;
- `system\Story\` for the movies (optional).

Nothing from the game is in this repository or downloaded for you. The lifted
C is generated on your machine, into the gitignored `src/recomp/gen/`.

### The installer

Download the installer from the
[latest release](https://github.com/sp00nznet/hellbender/releases/latest) and
run it, then point it at your Hellbender folder. It downloads this repository
and runs the setup script below, so you end up with the same build.

### The setup script

1. Download this repository: the green **Code** button, then **Download ZIP**.
   Unzip it somewhere with 2 GB free.
2. Double-click **`Setup.cmd`**.
3. Play with the **`Hellbender`** shortcut in that folder.

The script:

- checks for Python 3.10+ (with `pefile` and `capstone`), git, and the Visual
  Studio 2022 C++ tools, and **asks** before installing any that are missing;
- clones pcrecomp next to the repository;
- finds the game, or asks for its folder (`Setup.cmd -GameDir D:\HELLBEND`
  skips the question, and `-Yes` answers every install question);
- catalogs, lifts and builds `build\hellbender.exe`, which takes about 15
  minutes the first time.

A rerun skips the steps already done. If the script stops, it says why, and
the details are in `setup.log`.

**Linux:** `./setup.sh --game-dir ~/HELLBEND`. It does the same steps and
builds `build-linux/hellbender`. It does not install packages: if any are
missing, it lists them with the `apt`, `dnf` or `pacman` command, then stops.
When it finishes, it leaves `Hellbender.sh`, which starts the game.

### Step by step

Windows needs Python 3.10+ with `pefile` and `capstone`, and Visual Studio
2022's C++ x86 tools. Clone pcrecomp next to this folder as `pcrecomp`, or set
`PCRECOMP` to a pcrecomp checkout. Then:

```
mklink /J game D:\HELLBEND
py -3 tools\catalog.py     & rem the function catalog, about a minute
py -3 run_lift.py          & rem the C, under a minute
build.cmd                  & rem build\hellbender.exe
build\hellbender.exe --run
```

The last line of `run_lift.py` should read `9361 functions in the dispatch
table, lift errors 0`. `build\hellbender.exe` without `--run` maps and binds
the game, then stops.

Linux (Debian 13 or Ubuntu):

```
sudo dpkg --add-architecture i386 && sudo apt update
sudo apt install gcc-multilib cmake ninja-build pkg-config git python3-pefile python3-capstone \
     fonts-liberation libsdl2-dev:i386 libsdl2-ttf-dev:i386
git clone https://github.com/sp00nznet/pcrecomp ../pcrecomp
ln -s ~/HELLBEND game
python3 tools/catalog.py
python3 run_lift.py
./build-linux.sh           # build-linux/hellbender
build-linux/hellbender --run
```

Common trip-ups:

- On Windows, `python` may open the Microsoft Store; `py -3` does not.
- A Python installed just now needs a new terminal window before it is on
  PATH.
- A small install leaves `GAME.POD` on the CD: then the CD must be in the
  drive, or copy the CD's `system\GAME.POD` into the game folder.

## Usage

```
build\hellbender.exe --run                   the game, in the presenter's window
build\hellbender.exe --run --classic         the game's own windows, as in 1996
build\hellbender.exe --run --res 1280x960    a larger screen for the game to draw into
build\hellbender.exe --run --no-pad          leave the joystick to Windows
build\hellbender.exe --run --wav out.wav     save what the game plays
build\hellbender.exe --run --game DIR        the game folder, if not game\
```

In the game: F2 is New Game, Enter is Begin Mission, and Esc skips a movie
(in a mission it is End Game).

On Linux the game's dialogs work but are not drawn, so the host answers the
ones the keyboard cannot:

```
build-linux/hellbender --run                   the title (Quick Configuration's Main Menu); F2, Enter
build-linux/hellbender --run --start new       Quick Configuration's New Game
build-linux/hellbender --run --start restore   Restore Game: data/saved.hel, where Ctrl+S saves
build-linux/hellbender --run --save NAME       data/NAME.hel for both
build-linux/hellbender --run --wav out.wav     save what the game plays
build-linux/hellbender --run --game DIR        the game folder, if not game/
```

In flight: the arrows, X and Z for the throttle, Space to fire, Ctrl+S to
save. F12 and F11 are the window's scaling and fullscreen.

The test options, which work the same on both hosts:

- `--headless`: run on a private desktop, with no window.
- `--watchdog S`: stop after S seconds.
- `--key VK@S`: press a key at second S.
- `--shot S FILE`: save a screenshot at second S (a .bmp on Windows, a .ppm
  on Linux).
- `--mute`: mute the run.

The Windows host also has `--fake-pad S MS BUTTONS LX LY RX RY LT RT`, a
scripted pad, and `PCRECOMP_MUTE=1`. The Linux host also has `--key
VK@S:MS`, a key held for MS milliseconds, `--type TEXT@S`, letters typed one
after another (a cheat code, in flight), and `--windows`, the windows there
are, logged with each shot.

## Building from source

See Step by step above; `./build-linux.sh` is the Linux build. On netlab, `netlab build hellbender --slot hellbender`
builds on the farm, and `tools/vm.sh` runs a build on the test VM, headless
and muted. Both are described in [docs/bringup.md](docs/bringup.md).

## License

MIT for this repository's own code ([LICENSE](LICENSE)). Hellbender is
© 1996 Microsoft Corporation and Terminal Reality, Inc. None of its files,
and nothing generated from them, is in this repository.
