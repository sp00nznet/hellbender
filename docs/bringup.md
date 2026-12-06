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
  - `system\GAME.POD`, `STARTUP.POD`, `HELLBEND.INI`, `HELLBEND.INF`;
  - `system\Story\`, the movies (`MSLOGO.SMK`, `HELL.SMK`, `Intro.smk`).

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
Windows makes no `WM_PAINT`, so nothing was drawn. The title is a 640x480
8-bit DIB, `StretchBlt`ed to MFC's view. `--shot` first saved a 32-bit shadow
of each blit to a window, because a copy of a window on that desktop is
black (section 8 replaces it with the presenter's screen).

## 6. The mission loop drew no frame

F2 opens MFC's "New Game" dialog (`CreateDialogIndirect`, logged as
`[dialog]`). Enter is "Begin Mission". The game then ran its mission loop
but never drew a frame. Speed was not the wall: a build with the generated C
at `/O2` ran three times the indirect calls per second and still showed
nothing.

- **How it was found:** `--native-trace-at 38` logs every native call for
  one second, mid-mission. The loop makes almost no native call but one:
  `RedrawWindow(view, NULL, NULL, RDW_INVALIDATE | RDW_NOERASE | RDW_UPDATENOW)`
  from `sub_0043ACD0`, once a frame.
- **The cause:** a mission frame is drawn in the view's `WM_PAINT`, which
  `RDW_UPDATENOW` sends at once on a desktop that is shown. On
  `native32_headless`'s desktop, which is never shown, every window's visible
  region is empty, so Windows sends no paint and the frame is never drawn.
  The title (section 5) was the same wall through `InvalidateRect`, and Fury3
  hit it too.
- **The fix is in the toolkit:** pcrecomp#254. In the headless child,
  `InvalidateRect`/`InvalidateRgn` post the paint and `RedrawWindow` with
  `RDW_INVALIDATE` sends it (`RDW_UPDATENOW`) or posts it. The host's own
  copies of this were dropped. The paint's clip is empty, which the game
  ignores: it blits the whole picture.

With it, the mission draws: the cockpit, the terrain and the HUD, a 320x400
8-bit picture stretched to the view.

## 7. The movies

The movies are named bare (`mslogo.smk`, `hell.smk`, `intro.smk`) and joined
to `[CD-ROM] CDROMPath` in `system\HELLBEND.INI`. The CD's setup writes the
CD's `system\Story` there; a copied game folder has it empty, so the game
skipped them. `startupPodName` and `gamePodName` are the same kind of path
(a small install leaves `GAME.POD` on the CD).

The host answers all three: when the value is empty, or names a path that is
gone, and the game folder has its own copy (`system\Story`,
`system\STARTUP.POD`, `system\GAME.POD`), that is the answer. No hand edit
of the .ini, and a real CD still wins when it is in the drive. The movies
then play after Begin Mission, logged as `[smack] SmackOpen`.

One wall on the way, in the host itself: its log hook for `SmackOpen`
(ordinal 22, set in the import table after the bind, because
`native32_redirect` sees names only) was declared `WINAPI`. This SMACKW32
(1995) exports it undecorated, as cdecl, so the hook unbalanced the stack and
the next return went to a stack address. It is cdecl now.

## 8. "Fatal error: corrupt save game file"

Some runs stopped at the title with this message, from the save game reader
`sub_0041E9E0` (a short `fread` of one of its registered blocks). It was not
the attract demo, and not the reader:

- The reader is only reached by Load Game: the file dialog, the in-game load
  menu, or MFC's "open this document" at startup, all through the path at
  0x00579888.
- At startup MFC's `ProcessShellCommand` (`sub_00455D10` is the game's
  `CCommandLineInfo` handling) takes any word of the command line that is not
  a flag as a document to open, and the game opens documents as saved games.
- The guest saw the host's own command line. In a run like
  `--shot 32 C:\netlab\hellbender-run\k32.bmp`, the last such word is the
  shot's path. When that file was left from an earlier run, the game opened
  the bitmap as a saved game, and stopped. Hence "some runs".

The fix: the host gives the game its own command line (`HELLBEND.EXE`, with
`native32_set_command_line`), as Windows would. A run whose arguments end
with an existing file's path reproduces the message without the fix, and
not with it.

## 9. The remaster

Hellbender is MFC: a frame, its MDI client, one MDI child, and the view in it
where the game draws. The presenter is pcrecomp's shared one, as for Fury3,
but on the frame, not the window the game draws in:

- **The screen:** the view's DC (`GetDC`, `BeginPaint`) is a 32-bit DIB of
  `--res` (640x480 by default). The game's 8-bit blits to it are GDI's own, so
  its palette is converted as on a real window, and so is Smacker's movie
  blit. The presenter draws it in the frame at any size.
- **Hidden children:** the MDI client is created hidden, so the frame's client
  area is the presenter's. A hidden view gets no `WM_PAINT` from Windows, so
  the host delivers it, as #254 does on the headless desktop.
- **Size:** the view hears it is `g_w` x `g_h` (`GetClientRect`, `WM_SIZE`).
- **Keys:** the view has the focus, so the presenter's keys (F9-F12,
  Alt+Enter) are handed to the frame at the message pump. The game's F4 (Full
  Screen, DirectDraw exclusive mode on a 1996 card) is the presenter's
  fullscreen, and `[Graphics] autoFullScreen` answers 0.
- **The mouse:** the presenter maps it to frame pixels, and it goes to the
  view.
- **Movies:** Smacker blits to the screen itself, past the host's hooks, so
  the presenter also draws every 33 ms with nothing new.
- **The pad and sound:** Fury3's `pad.c` and `sound.c`; the [Control]
  section is the same. The pad's keys go to the window with the focus.

`--classic` leaves the windows to the game, with the shadow for `--shot`.

## Testing on netlab

- **Build:** on the farm, `netlab build hellbender --slot hellbender`.
- **Catalog and lift:** run in the slot's workspace on the builder.
- **Test runs:** `tools/vm.sh NAME SECS ARGS` runs the build on the test VM,
  headless and muted, under the machine's lock.
  - The game folder is `C:\netlab\hellbendergame`.
  - The log comes back to `work/runs/`.
