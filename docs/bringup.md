# Bring-up: Hellbender on pcrecomp main

This file logs each wall the bring-up hit and its fix, in order. Hellbender
uses the same engine as [Fury3](https://github.com/sp00nznet/fury3), one year
newer, so Fury3's [bring-up](https://github.com/sp00nznet/fury3/blob/main/docs/bringup.md)
is the model. This file covers only where Hellbender differs.

## The copy

- **The disc:** `Hellbender.iso` is a retail disc image (volume
  `ELEKTROSON`, 1995/1996).
- **The exe:** `HELLBEND.EXE` (1,685,504 bytes) matches the one on the disc,
  byte for byte. It is not patched and has no copy protection in the file.
- **The game folder:** taken from the disc, as its setup would lay it out:
  - `HELLBEND.EXE`, `SMACKW32.DLL`, `HELLBEND.HLP`;
  - `system\GAME.POD`, `STARTUP.POD`, `HELLBEND.INI`, `HELLBEND.INF`.

## 1. The lift

The old pipeline needed IDA's function list and a 507-entry import bridge
generator, `gen_imports.py`. Both are gone. pcrecomp main does it all:

- `tools/catalog.py` runs `cpp/rtti.py`, then `disasm/disasm32.py`. Hellbender
  is MFC 4 C++ (94 RTTI type descriptors), so the vtable slots go in as seeds.
- `run_lift.py` runs `drive32.lift_image`.

The first catalog had no seeds: 9,368 dispatch entries (6,442 lifted, 2,926
aliases), 87.9% byte coverage and 0 lift errors. The first run then hit
`ICALL: unresolved` at 0x0043FF70, 0x00440C00, 0x0044D530 and 0x0043B350.

- **What they are:** the CRT's static constructors. Their only references
  are the `__xc_a..__xc_z` table at the start of `.data` (0x0050002C on).
- **Why disasm32 missed them:** each one follows a C++ EH funclet that ends
  in `ret`, then MSVC's padding (`lea ecx,[ecx]`, `lea esp,[esp]`,
  `lea ebx,[ebx]`). The function before runs on through the padding and
  swallows the constructor as its own tail.
- **RTTI seeds alone did not fix it:** 620 vtable slots, but none of these
  four.
- **The fix:** `catalog.py` also seeds every pointer in data that lands just
  past such padding (1,105 of them).

With both seed sets, the lift has 9,361 dispatch entries, 87.9% coverage and
0 errors, and no unresolved ICALL is left at startup.

## 2. The host (Windows)

`src/runtime/host.c` is a small `runtime/native32` host. The engine's own
imports are called as themselves, and `SMACKW32.DLL` loads from the game
folder. Two link walls:

- **`eh32.c`:** Fury3 lists `runtime/native32/eh32.c`, but that file does not
  build on main. The game's C++ EH runs through the lifted CRT, so the host
  leaves `eh32.c` out.
- **`recomp_lookup_manual`:** the generated dispatch calls it, so the host
  must define it. It returns NULL, because there are no hand-written
  functions.

The game's windows are MFC's: an `Afx:` frame titled "Hellbender", an
`MDIClient` and an `AfxFrameOrView` child.

## 3. The VGA probe

On Windows 95, `sub_00439EB0` sets a "VGA memory works" flag (0x0050D740),
then tests it with `test byte [0xA0000], 0` inside a C++ `try`. On NT the
read faults, and the `catch(...)` clears the flag. native32 does not pass
hardware faults to the guest's handlers, so the fault ended the process.

The host does the catch's work instead. On that one fault, from that one
function, it:

- clears the flag;
- commits a zeroed read-only page at 0xA0000;
- re-runs the read, which now succeeds.

`GetVersion` answers Windows 95, as Fury3's host does. The NT answer takes the
engine's DISPDIB path (`LoadModule("DISPDIB.DLL")`), which today's Windows
never draws.

## 4. Nothing activates it

On `--headless`'s private desktop no window is ever activated, so the game
never left its startup. It then read the PODs and idled. The same wall as
Fury3. When a top-level window is shown, the host posts the
`WM_ACTIVATEAPP` and `WM_ACTIVATE` that a user's click would.

## 5. The title screen

The game draws in `WM_PAINT`, after `InvalidateRect`. On the headless desktop
Windows makes no `WM_PAINT`, so the host posts one when the game invalidates
its window. After that the title appears: a 640x480 8-bit DIB, `StretchBlt`ed
to the frame's 641x462 client area. `--shot` saves a 32-bit shadow of each
blit to a window, because a copy of a window on that desktop is black.

## 6. Where it stops

These are open walls:

- **Movies:** the movies are named bare (`mslogo.smk`, `intro.smk`) and
  joined to `[CD-ROM] CDROMPath`, which is empty on a copied folder. The game
  skips them when they are missing.
- **The attract demo:** in some runs, the demo (`DEMO\DEMO1.DMO` from
  `STARTUP.POD`) stops with "Fatal error: corrupt save game file". The record
  reader at `sub_0041E9E0` gets a short read.
- **New Game:** F2 opens MFC's "New Game" dialog (`CreateDialogIndirect`,
  logged as `[dialog]`), the accelerator as in Fury3. Enter is "Begin
  Mission". The game then loads `mission.ini`, looks for the movies, loads
  `cyber.vox` and runs its mission loop: the watchdog's stack is in
  `sub_004811E0` -> `sub_0041AB70` -> `sub_00419FA0` -> `sub_004144B0`.
  It never presents a frame. There is no new blit, with or without
  `--windowed` (`[Graphics] autoFullScreen` = 0), and the present at
  0x00438780 (the 8-bit DIB, `BitBlt` or `StretchBlt` to the view) is never
  reached. A build with the generated C at `/O2` (`-DPCRECOMP_GEN_OPT=ON`)
  runs about 3x the indirect calls per second and still shows nothing, so
  speed is not the wall. `UpdateWindow` is not called on the way.

Next: find what gates the present call, and give the movies a path (point
`CDROMPath` at the game's `system\Story`, the way Fury3's host answers its
POD paths).

## Testing on netlab

- **Build:** on the farm, `netlab build hellbender --slot hellbender`.
- **Catalog and lift:** run in the slot's workspace on the builder.
- **Test runs:** `tools/vm.sh NAME SECS ARGS` runs the build on the test VM,
  headless and muted, under the machine's lock.
  - The game folder is `C:\netlab\hellbendergame`.
  - The log comes back to `work/runs/`.
