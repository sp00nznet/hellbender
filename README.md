# Hellbender: Static Recompilation

Static recompilation of **Hellbender** (Terminal Reality for Microsoft, 1996),
the sequel to [Fury3](https://github.com/sp00nznet/fury3) on the same
voxel-terrain engine, from its shipping `HELLBEND.EXE` to native C. A 32-bit
host runs the lifted game on Windows, through Windows' own DLLs. No emulator,
and nothing from IDA: every line comes from the binary, through the
[pcrecomp](https://github.com/sp00nznet/pcrecomp) toolchain on its `main`
branch.

## Status

**Bring-up, pre-alpha.** It lifts, links and boots to its title screen on
Windows, and F2 opens New Game. A mission starts but draws no frame yet. There is no release,
installer or Linux build.

| Stage | State |
|---|---|
| Version recompiled | `HELLBEND.EXE`, 1,685,504 bytes, MS Link 3.10, MFC 4; byte-identical to the retail disc's; no copy protection in the file |
| Lift | 9,361 functions in the dispatch table, 87.9% of `.text`, **0 errors**; pcrecomp `cpp/rtti.py`, `disasm32` and `drive32`, no IDA |
| Windows | `runtime/native32`: the PODs load, the MFC frame comes up, and the 640x480 title screen draws, headless on the test VM |
| Next | F2 opens New Game and Begin Mission starts the mission loop, but no mission frame is drawn yet; the attract demo can stop with "corrupt save game file" |

[docs/bringup.md](docs/bringup.md) logs each wall and its fix.

## Screenshots

![The title screen, from the recompiled game in a headless run on netlab](docs/screenshots/title.png)

## Getting Started

You need **your own Hellbender** CD. The game folder is the one its setup
makes, or the CD's files copied out:

- `HELLBEND.EXE` and `SMACKW32.DLL`;
- `system\GAME.POD`, `STARTUP.POD`, `HELLBEND.INI` and `HELLBEND.INF`;
- `system\Story\` for the movies.

Nothing from the game is in this repository or downloaded for you. The lifted
C is generated on your machine, into the gitignored `src/recomp/gen/`.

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
table, lift errors 0`.

## Usage

```
build\hellbender.exe --run                 the game, in its own window
build\hellbender.exe --run --game DIR      the game folder, if not game\
```

The test options:

- `--headless`: run on a private desktop, with no window.
- `--mute`: mute the run.
- `--watchdog S`: stop after S seconds.
- `--key VK@S`: press a key at second S.
- `--shot S FILE`: save a screenshot at second S.

## Building from source

See Getting Started. On netlab, `netlab build hellbender --slot hellbender`
builds on the farm, and `tools/vm.sh` runs a build on the test VM, headless
and muted. Both are described in [docs/bringup.md](docs/bringup.md).

## License

MIT for this repository's own code ([LICENSE](LICENSE)). Hellbender is
© 1996 Microsoft Corporation and Terminal Reality, Inc. None of its files,
and nothing generated from them, is in this repository.
