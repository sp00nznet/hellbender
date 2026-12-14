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

## Linux: `runtime/win32hle`

The same lifted C on pcrecomp's own Win32 (`src/linux/main.c`,
`build-linux.sh`), as [Fury3's](https://github.com/sp00nznet/fury3) Linux
host: no Windows and no Wine. 350 of the game's 507 imports had an answer in
win32hle when this began; the rest bind to stubs that name themselves when
called, and most are MFC's printing and metafile calls, which the game never
makes. The walls, in order. "The toolkit" is a change to win32hle; the rest
is in the host.

### L1. The VGA probe

Section 3's wall. Here a guest fault is a host fault, so `SIGSEGV` at
0xA0000 from `sub_00439EB0` does what the game's `catch(...)` does: the flag
at 0x0050D740 is cleared, a zeroed read-only page is mapped there, and the
read runs again.

### L2. What had no answer

Each stopped the run with `unimplemented import`:

- **The toolkit:** `mciSendCommandA` (no CD audio, as `mciSendStringA`
  beside it), `GetDIBColorTable` (the colours `SetDIBColorTable` keeps, read
  back), `CharNextA`, `CharPrevA`, `CharToOemA` and `OemToCharA`,
  `SystemParametersInfoA` (`SPI_GETWORKAREA`, which MFC's `CenterWindow`
  asks before every dialog) and `TranslateMDISysAccel` (nothing taken).
- **The host:** `DragAcceptFiles` and `SetWindowContextHelpId`, with the few
  Fury3's host answers the same way (`GetLastActivePopup`, `IsIconic`,
  `GetMapMode` and the rest).

### L3. No view

The game came up with a frame, an MDI client and an MDI child, and no view:
it read the PODs and idled, with nothing to draw in.

- **The cause:** MFC's `CMDIChildWnd::OnCreate` takes the child's
  `CREATESTRUCT.lpCreateParams` as the `MDICREATESTRUCT` the frame sent with
  `WM_MDICREATE`, and reads its `CCreateContext` (the view to make) from that
  structure's `lParam`. Windows passes the structure itself; win32hle's MDI
  client passed its `lParam`. MFC then read a context from the wrong place,
  found no view class and made none.
- **The fix is in the toolkit:** the MDI client hands the child the
  `MDICREATESTRUCT`. The view (`AfxFrameOrView40s`) is then made in the
  child.

### L4. Quick Configuration

The game's start is dialog 265, "Microsoft Hellbender: Quick Configuration":
six owner-drawn buttons (New Game, Multiplayer, Restore Game, Demo, Main Menu
and Close) on a picture the game paints on the dialog, with the controls and
the difficulty beside them. `sub_00455480` opens it unless the command line
named a saved game (the path at 0x00579888, section 8) or the game was
started for a multiplayer session (0x0050D784). The frame stays hidden until
it is answered.

win32hle keeps windows and dialogs without drawing them: there is one window
surface, the SDL window's picture. So the dialog works and cannot be seen,
and the host presses one of its buttons for it (`WM_COMMAND` with the
button's id, posted as the dialog is made): `--start menu` by default, or
`new`, `multiplayer`, `restore`, `demo`, `close`; `--start dialog` leaves it
up.

### L5. The title

Section 5's wall. Under the dialog the view is hidden with its frame, and a
hidden window gets no `WM_PAINT`, in win32hle as on Windows. The host posts
the paint when the game invalidates the view (`InvalidateRect`), or sends it
for `RedrawWindow` with `RDW_UPDATENOW`, as the Windows host does. The title
is then drawn: `StretchBlt` of the 640x480 8-bit picture to the view.

### L6. Where the frame is

After the dialog the game moved its frame to a place in the tens of
millions, different each run.

- **The cause:** it centres the frame in the desktop's rectangle,
  `GetWindowRect(GetDesktopWindow())`. win32hle's desktop window was a
  handle with no rectangle, and the call failed without writing one.
- **The fix is in the toolkit:** the desktop window's rectangle is the
  screen.

On a desktop of its own 640x480 the game then takes the borderless layout
(the frame at -1,-1, 642x482, no caption and no menu bar). The host keeps the
frame at 0,0, the screen's size, and the view hears it is 640x480
(`GetClientRect`), whatever MFC's layout made it: a maximized MDI child hangs
its border over the edge, 643x483.

### L7. Enter did not begin the mission

F2 opened "New Game" (dialog 502), and Enter did nothing.

- **The keys went to the frame.** Fury3's host posts a scripted key to the
  game's window when no `DialogBoxParam` is up, and MFC's dialogs are not
  made that way (`CreateDialogIndirect` and a modal loop of its own). The
  host now gives every key to win32hle as the keyboard's
  (`hle_input_key`): it goes to the focus, the view or a dialog's control.
- **Enter pressed IDOK.** The focus is on the difficulty's combo box, and
  the default push button, "Begin Mission", has the id 6102. Windows sends
  the default button's id; win32hle sent IDOK unless the focus was on a
  button. **The fix is in the toolkit:** Enter presses the dialog's
  `BS_DEFPUSHBUTTON` when the focus is not on a push button.

With both, the mission runs: the cockpit, the terrain and the HUD, and the
ship flies by the keyboard (X and Z the throttle, the arrows, Space).

### L8. Dialogs that would wait unseen

- **Quick Help** opens over a mission when `[Help] showQuickHelpFlag` is 1,
  as the CD's .ini has it. The host answers 0.
- **The movies** are Smacker's, and `SMACKW32.DLL` is a Windows DLL: its 13
  imports are stubs here. The host answers `[CD-ROM] CDROMPath` empty, as a
  copied game folder has it, and the game plays no movie (section 7).

### L9. Save Game and Restore Game

Ctrl+S, and Restore Game, ask for a file through the file dialog
(`GetSaveFileNameA`, `GetOpenFileNameA`: `C:\data`, `*.hel`), which is not
shown either. The host answers with one file, `data\saved.hel` in the game
folder (`--save NAME` for another), and for Restore Game only when it is
there.

- Ctrl+S in mission 1 writes `data/saved.hel` (1,342,616 bytes), and the HUD
  says "Game is saved".
- A fresh run with `--start restore` opens that file and is in the mission,
  in flight, where it was saved.

### L10. Sound

win32hle's waveOut was a silent device that gave every buffer back at once,
so the game's mixer ran as fast as it could mix: a 30 s run wrote 119.5 s of
sound, and in mono, because `waveOutGetDevCapsA` wrote no capabilities to
read the channels from. **In the toolkit**
waveOut now plays through dsound.c's host streams, and each header comes
back when its buffer has been played (`waveout_selftest.c`). The game then
opens 11025 Hz, 8-bit, stereo, with a window for its `MM_WOM_DONE`
(`CALLBACK_WINDOW`).

`--wav FILE` is the Windows host's tap: a 43 s muted run into mission 1 gave
39.8 s of sound (the device opens 3 s in), the title's music and then the
mission's.

### L11. The missions, one after another

`--type TEXT@S` types letters in flight, which is how the game's cheat codes
are entered: `IMSTUCK` ends the mission as won. A run that types it every 45
seconds goes from mission to mission (the fly-out, the next world loaded,
the fly-in), with a `--shot` of each:

```
build-linux/hellbender --run --headless --mute --key 0x71@8 --key 0x0D@12 \
    --shot 30 m01.ppm --type IMSTUCK@31 --shot 75 m02.ppm --type IMSTUCK@76 ...
```

Twenty minutes of that, 26 skips: 22 missions came up one after another
and flew, each world's terrain, sky and HUD drawn, with no fault and no
message box in 1.2 billion indirect calls. In the 23rd (the enemy ship, in
space: `AUNTEM8` warps straight to it) the code brings up "Retry Mission
(Y/N)" instead, and the run went back to the title.

### In a window

The runs above are headless (SDL's dummy drivers). On an X display (Xvfb,
SDL's x11 driver and OpenGL renderer) the window shows the title and the
mission the same. The host does not hold the mouse in the window
(`hle_screen_confine(0)`): the game flies by the keyboard or a joystick, and
under Xvfb SDL's mouse rectangle ended the run with an XFIXES `BadValue`.

### Not there yet

- The dialogs are not drawn: Quick Configuration, New Game, the options and
  the multiplayer dialogs work by the keyboard only.
- No menu bar (the accelerators work: F2, F3, Ctrl+S, Ctrl+R, Esc).
- No movies (Smacker), no CD audio (`redbookFlag`), no Xbox pad.
- 640x480 only, and multiplayer is untested.

## Testing on netlab

- **Build:** on the farm, `netlab build hellbender --slot hellbender`.
- **Catalog and lift:** run in the slot's workspace on the builder.
- **Test runs:** `tools/vm.sh NAME SECS ARGS` runs the build on the test VM,
  headless and muted, under the machine's lock.
  - The game folder is `C:\netlab\hellbendergame`.
  - The log comes back to `work/runs/`.
