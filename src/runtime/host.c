/*
 * Hellbender (Terminal Reality / Microsoft, 1996) - static recompilation host.
 *
 * A 32-bit host on pcrecomp's runtime/native32, as Fury3's (the same studio's
 * engine a year earlier). The game is one executable, HELLBEND.EXE, mapped at
 * its own base 0x00400000 and lifted whole; its imports (DirectDraw, WINMM,
 * GDI, USER, KERNEL and the rest) and Smacker's SMACKW32.DLL from the game
 * folder are called as themselves through the bridge.
 *
 * The game is MFC: a frame, its MDI client, one MDI child and the view in
 * it, where the game draws (it StretchBlts its 8-bit picture to the view in
 * WM_PAINT). The window is pcrecomp's shared presenter (runtime/present):
 * the frame is the presenter's, the MDI client under it is hidden, and the
 * view's DC is a screen of ours, a 32-bit DIB of the size the game is told
 * its view has (--res, 640x480 by default), which the presenter scales into
 * the frame (any size, F11 or the game's own F4 for fullscreen, F10
 * settings, hellbender-recomp.ini). --classic leaves the windows to the game
 * as they were. The pad drives the game's own joystick code (pad.c); --wav
 * taps its waveOut stream (sound.c). The host also logs what the game does:
 * windows, dialogs, message boxes, files, movies. docs/bringup.md has each
 * wall and its fix.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "recomp_trace.h"
#include "present/present.h"
#include "present/present_int.h"   /* present_saved_place */
#include "hellbender.h"

#define EXE_BASE 0x00400000u
#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static native32_module_t g_mods[] = { { "HELLBEND.EXE", EXE_BASE } };
static char g_game_dir[MAX_PATH];
static DWORD g_watchdog_s;
static int g_headless, g_scripted;
static DWORD g_t0;   /* when the game started, for the log */
int g_classic;
volatile LONG g_frames;

static void pad_menu(void* m);
static void pad_command(int id);
present_hooks present_title = {
    .name = "Hellbender", .ini = "hellbender-recomp.ini", .section = "display", .scale = PRESENT_SHARP,
    .menu = pad_menu, .command = pad_command,
};

/* Message boxes go to the log and answer the safe way: Cancel, No, Abort. */
static void shim_MessageBoxA(void) {
    UINT type = ARG(3);
    fprintf(stderr, "[messagebox] %s: %s (at %lu ms)\n", (char*)(uintptr_t)ARG(2), (char*)(uintptr_t)ARG(1),
            GetTickCount() - g_t0);
    if (strstr((char*)(uintptr_t)ARG(1), "Fatal")) {   /* who asked: the code addresses on the guest stack */
        fprintf(stderr, "[messagebox] guest stack:");
        for (uint32_t a = g_esp, n = 0; n < 24 && a < g_esp + 0x2000; a += 4)
            if (MEM32(a) - 0x401000u < 0xEA000u) fprintf(stderr, " %08X", MEM32(a)), n++;
        fprintf(stderr, "\n");
    }
    switch (type & 0xF) {
    case MB_OKCANCEL: case MB_RETRYCANCEL: case MB_YESNOCANCEL: g_eax = IDCANCEL; break;
    case MB_YESNO: g_eax = IDNO; break;
    case MB_ABORTRETRYIGNORE: g_eax = IDABORT; break;
    default: g_eax = IDOK;
    }
    g_esp += 4 + 4 * 4;
}

/* ---- what the game does, in the log ----------------------------------------- */

static HWND g_wnd;    /* the game's frame */
static HWND g_view;   /* MFC's view, where it draws */
static HWND g_mdi;    /* the MDI client between them */

/* ---- the screen -------------------------------------------------------------
 * The view's DC is g_screen, a 32-bit top-down DIB section of the size the
 * game believes the view is (g_w x g_h). The game's blits to it are GDI's
 * own (its 8-bit DIBs, their colour tables or palette, converted as on a
 * real window), so is Smacker's movie blit; the presenter draws what is
 * there in the frame. The view itself is hidden under the presenter. */
static int g_w = 640, g_h = 480;
static HDC g_screen;
static uint32_t* g_screen_px;
static volatile LONG g_dirty;
static DWORD g_presented_at;
static WNDPROC g_game_proc, g_view_proc;
static HDC g_paint_dc;

static int ours(HWND h) { return !g_classic && h && h == g_view; }
static int owned(HWND h) { return !g_classic && h && h == g_wnd && g_game_proc; }

static void screen_make(void) {
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), g_w, -g_h, 1, 32, BI_RGB } };
    g_screen = CreateCompatibleDC(NULL);
    SelectObject(g_screen, CreateDIBSection(g_screen, &bi, DIB_RGB_COLORS, (void**)&g_screen_px, NULL, 0));
    SetStretchBltMode(g_screen, COLORONCOLOR);
}

/* Under the presenter's procedure on the frame: the game's F4 (Full Screen,
 * DirectDraw's on a 1996 card) is the presenter's fullscreen, and the
 * mouse, which the presenter has mapped to frame pixels, is the view's. */
static LRESULT CALLBACK game_side(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_COMMAND && LOWORD(wp) == 32787) { present_set_fullscreen(!g_present.fullscreen); return 0; }
    if (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST && m != WM_MOUSEWHEEL && g_view) return SendMessageA(g_view, m, wp, lp);
    if (m == WM_WINDOWPOSCHANGING) return DefWindowProcA(h, m, wp, lp);
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) { ValidateRect(h, NULL); InterlockedExchange(&g_dirty, 1); return 0; }
    return CallWindowProcA(g_game_proc, h, m, wp, lp);
}

/* The view hears it is g_w x g_h, whatever MFC's layout made it. */
static LRESULT CALLBACK view_side(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_SIZE) lp = MAKELPARAM(g_w, g_h);
    return CallWindowProcA(g_view_proc, h, m, wp, lp);
}

/* At most every 8 ms, and every 33 ms even when nothing came through the
 * hooks: a movie draws through Smacker's own blit. */
static void screen_present(void) {
    DWORD now = GetTickCount();
    if (g_classic || !g_screen || !g_wnd || now - g_presented_at < 8 || (!g_dirty && now - g_presented_at < 33)) return;
    InterlockedExchange(&g_dirty, 0);
    g_presented_at = now;
    InterlockedIncrement(&g_frames);
    GdiFlush();
    present_frame f = { g_screen_px, g_w, g_h, 32, g_w * 4, NULL, 0, 0 };
    int first = !g_game_proc;
    present_show(g_wnd, &f);
    if (first) {
        g_game_proc = (WNDPROC)present_swap_game_proc((void*)game_side);
        int x, y, w, h;
        RECT wa;
        if (present_saved_place(&x, &y, &w, &h)) SetWindowPos(g_wnd, NULL, x, y, w, h, SWP_NOZORDER);
        else if (!g_present.fullscreen && SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0)) {
            h = (wa.bottom - wa.top) * 85 / 100;
            present_resize(h * g_w / g_h, h);
        }
    }
}

static HWND WINAPI hb_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD st, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE hi, LPVOID p) {
    int mdi = (uintptr_t)cls >= 0x10000 && !_stricmp(cls, "mdiclient");
    if (!parent && !g_classic) present_dpi_aware();
    if (mdi && !g_classic) st &= ~WS_VISIBLE;   /* the presenter draws the frame's client area */
    HWND r = CreateWindowExA(ex, cls, name, st, x, y, w, h, parent, menu, hi, p);
    if (!parent && name && !strcmp(name, "Hellbender")) g_wnd = r;
    if (mdi) g_mdi = r;
    if (r && parent && (st & WS_CHILD) && (uintptr_t)cls >= 0x10000 && !strcmp(cls, "AfxFrameOrView40s")) {
        g_view = r;
        if (!g_classic) g_view_proc = (WNDPROC)SetWindowLongPtrA(r, GWLP_WNDPROC, (LONG_PTR)view_side);
    }
    printf("[window] \"%s\" class %s %dx%d style %08lX parent %p -> %p\n", name ? name : "",
           (uintptr_t)cls < 0x10000 ? "#atom" : cls, w, h, st, (void*)parent, (void*)r);
    return r;
}

static HDC WINAPI hb_GetDC(HWND h) { return ours(h) ? g_screen : GetDC(h); }
static HDC WINAPI hb_GetDCEx(HWND h, HRGN rgn, DWORD fl) { return ours(h) ? g_screen : GetDCEx(h, rgn, fl); }
static HDC WINAPI hb_GetWindowDC(HWND h) { return ours(h) ? g_screen : GetWindowDC(h); }

static int WINAPI hb_ReleaseDC(HWND h, HDC dc) {
    if (dc && dc == g_screen) { InterlockedExchange(&g_dirty, 1); return 1; }
    return ReleaseDC(h, dc);
}

static HDC WINAPI hb_BeginPaint(HWND h, LPPAINTSTRUCT ps) {
    HDC dc = BeginPaint(h, ps);
    if (!ours(h) || !dc) return dc;
    g_paint_dc = dc;
    ps->hdc = g_screen;
    SetRect(&ps->rcPaint, 0, 0, g_w, g_h);   /* the hidden view's own is empty */
    return g_screen;
}

static BOOL WINAPI hb_EndPaint(HWND h, const PAINTSTRUCT* ps) {
    if (ours(h) && ps->hdc == g_screen) {
        PAINTSTRUCT real = *ps;
        real.hdc = g_paint_dc;
        InterlockedExchange(&g_dirty, 1);
        BOOL r = EndPaint(h, &real);
        screen_present();
        return r;
    }
    return EndPaint(h, ps);
}

/* The game draws in WM_PAINT: the title after InvalidateRect, each mission
 * frame through RedrawWindow(RDW_INVALIDATE | RDW_UPDATENOW). A hidden
 * window (the view under the presenter) gets no WM_PAINT from Windows, nor
 * does any window on --headless's desktop (native32 does this there for a
 * host that leaves these calls alone): the paint is posted, or sent for
 * RDW_UPDATENOW. */
static int paints_itself(HWND h) { return h && !g_headless && (g_classic || IsWindowVisible(h)); }
static BOOL WINAPI hb_InvalidateRect(HWND h, const RECT* r, BOOL erase) {
    BOOL ok = InvalidateRect(h, r, erase);
    if (h && !paints_itself(h)) PostMessageA(h, WM_PAINT, 0, 0);
    return ok;
}
static BOOL WINAPI hb_InvalidateRgn(HWND h, HRGN rgn, BOOL erase) {
    BOOL ok = InvalidateRgn(h, rgn, erase);
    if (h && !paints_itself(h)) PostMessageA(h, WM_PAINT, 0, 0);
    return ok;
}
static BOOL WINAPI hb_RedrawWindow(HWND h, const RECT* r, HRGN rgn, UINT fl) {
    BOOL ok = RedrawWindow(h, r, rgn, fl);
    if (h && (fl & RDW_INVALIDATE) && !paints_itself(h)) {
        if (fl & RDW_UPDATENOW) SendMessageA(h, WM_PAINT, 0, 0);
        else PostMessageA(h, WM_PAINT, 0, 0);
    }
    return ok;
}

static BOOL WINAPI hb_GetClientRect(HWND h, LPRECT r) {
    if (ours(h)) { SetRect(r, 0, 0, g_w, g_h); return TRUE; }
    return GetClientRect(h, r);
}

/* The frame is the presenter's to place once it has it. */
static BOOL WINAPI hb_MoveWindow(HWND h, int x, int y, int w, int hh, BOOL rp) {
    return owned(h) ? TRUE : MoveWindow(h, x, y, w, hh, rp);
}
static BOOL WINAPI hb_SetWindowPos(HWND h, HWND after, int x, int y, int w, int hh, UINT f) {
    return owned(h) ? TRUE : SetWindowPos(h, after, x, y, w, hh, f);
}

/* The message pump: the presenter's frames and keys, and the pad. MFC's
 * view has the focus, so the presenter's keys (F9-F12, Alt+Enter) come to
 * it; they are handed to the frame. */
static int presenters(LPMSG m) {
    MSG c;
    if (g_classic || !g_game_proc || !m->hwnd || m->hwnd == g_wnd || !IsChild(g_wnd, m->hwnd)) return 0;
    if (m->message < WM_KEYFIRST || m->message > WM_KEYLAST) return 0;
    c = *m;
    c.hwnd = g_wnd;
    if (!present_takes_message(&c)) return 0;
    TranslateMessage(&c);
    DispatchMessageA(&c);
    return 1;
}
static BOOL WINAPI hb_PeekMessageA(LPMSG m, HWND h, UINT lo, UINT hi, UINT flags) {
    for (;;) {
        screen_present();
        pad_poll();
        BOOL r = PeekMessageA(m, h, lo, hi, flags);
        if (r && (flags & PM_REMOVE) && !g_classic && (present_takes_message(m) || presenters(m))) {
            if (m->hwnd == g_wnd) TranslateMessage(m), DispatchMessageA(m);
            continue;
        }
        return r;
    }
}
static BOOL WINAPI hb_GetMessageA(LPMSG m, HWND h, UINT lo, UINT hi) {
    for (;;) {
        screen_present();
        pad_poll();
        BOOL r = GetMessageA(m, h, lo, hi);
        if (r > 0 && !g_classic && (present_takes_message(m) || presenters(m))) {
            if (m->hwnd == g_wnd) TranslateMessage(m), DispatchMessageA(m);
            continue;
        }
        return r;
    }
}

/* The cursor: in a scripted or headless run never the user's real pointer. */
static POINT g_cursor = { 320, 240 };
static BOOL WINAPI hb_SetCursorPos(int x, int y) {
    if (!g_scripted && !g_headless) return SetCursorPos(x, y);
    g_cursor.x = x, g_cursor.y = y;
    return TRUE;
}
static BOOL WINAPI hb_GetCursorPos(LPPOINT p) {
    if (!g_scripted && !g_headless) return GetCursorPos(p);
    *p = g_cursor;
    return TRUE;
}

/* On the headless desktop nothing activates the game, as for Fury3: a
 * top-level window's show posts the WM_ACTIVATEAPP and WM_ACTIVATE a user's
 * click would. The hidden MDI client stays hidden. */
static BOOL WINAPI hb_ShowWindow(HWND h, int cmd) {
    BOOL r;
    printf("[show] %p %d at %lu ms\n", (void*)h, cmd, GetTickCount() - g_t0);
    if (!g_classic && h && h == g_mdi && cmd != SW_HIDE) return TRUE;
    r = ShowWindow(h, cmd);
    if (g_headless && cmd != SW_HIDE && cmd != SW_MINIMIZE && !GetParent(h)) {
        PostMessageA(h, WM_ACTIVATEAPP, TRUE, 0);
        PostMessageA(h, WM_ACTIVATE, WA_ACTIVE, 0);
    }
    return r;
}

static HRESULT(WINAPI* p_DirectDrawCreate)(GUID*, void**, void*);
static HRESULT WINAPI hb_DirectDrawCreate(GUID* g, void** dd, void* outer) {
    HRESULT r = p_DirectDrawCreate(g, dd, outer);
    printf("[ddraw] DirectDrawCreate -> %08lX\n", r);
    return r;
}
static HBITMAP WINAPI hb_CreateDIBSection(HDC dc, const BITMAPINFO* bi, UINT use, void** bits, HANDLE sec, DWORD off) {
    printf("[dib] %ldx%ld %u-bit\n", bi->bmiHeader.biWidth, bi->bmiHeader.biHeight, bi->bmiHeader.biBitCount);
    return CreateDIBSection(dc, bi, use, bits, sec, off);
}

/* MFC's dialogs (CDialog::DoModal is CreateDialogIndirect and a modal loop
 * of its own), in the log: the caption and the first controls' text. */
static BOOL CALLBACK log_control(HWND c, LPARAM n) {
    char t[64];
    if ((*(int*)n)++ >= 8) return FALSE;
    if (GetWindowTextA(c, t, sizeof t)) printf("  [control] %d \"%s\"\n", GetDlgCtrlID(c), t);
    return TRUE;
}
static HWND WINAPI hb_CreateDialogIndirectParamA(HINSTANCE hi, LPCDLGTEMPLATEA t, HWND parent, DLGPROC proc, LPARAM lp) {
    HWND r = CreateDialogIndirectParamA(hi, t, parent, proc, lp);
    char cap[96] = "";
    int n = 0;
    if (r) GetWindowTextA(r, cap, sizeof cap);
    printf("[dialog] \"%s\" -> %p at %lu ms\n", cap, (void*)r, GetTickCount() - g_t0);
    if (r) EnumChildWindows(r, log_control, (LPARAM)&n);
    return r;
}

/* The game's settings, in the log. [Graphics] autoFullScreen is 0 under the
 * presenter and with --windowed (a mission stays in the window: the game's
 * full screen is DirectDraw's exclusive mode), and [Control] joystickActive
 * is 1 with the pad. */
static int g_windowed;
static UINT WINAPI hb_GetPrivateProfileIntA(LPCSTR sec, LPCSTR key, INT def, LPCSTR file) {
    UINT r = GetPrivateProfileIntA(sec, key, def, file);
    if ((g_windowed || !g_classic) && key && !_stricmp(key, "autoFullScreen")) r = 0;   /* the presenter's F11 */
    if (key && !_stricmp(key, "joystickActive") && pad_active()) r = 1;
    printf("[ini] [%s] %s = %u\n", sec ? sec : "", key ? key : "", r);
    return r;
}

/* [CD-ROM] names where the game's files are, as its setup wrote them:
 * CDROMPath the movies' folder (the game opens "%s\%s" with it and
 * "intro.smk"), the CD's system\Story; startupPodName and gamePodName the
 * two archives (GAME.POD stays on the CD in a small install). A copied game
 * folder has CDROMPath empty, and any of them can name a drive that is gone:
 * then the game folder's own copy is answered, when it has one. */
static DWORD WINAPI hb_GetPrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR def, LPSTR out, DWORD n, LPCSTR file) {
    DWORD r = GetPrivateProfileStringA(sec, key, def, out, n, file);
    const char* want = NULL;
    char p[MAX_PATH];
    if (!sec || !key || !out || !n || _stricmp(sec, "CD-ROM")) return r;
    if (!_stricmp(key, "CDROMPath")) want = "system\\Story";
    else if (!_stricmp(key, "startupPodName")) want = "system\\STARTUP.POD";
    else if (!_stricmp(key, "gamePodName")) want = "system\\GAME.POD";
    if (!want || (r && GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES)) return r;
    _snprintf(p, sizeof p - 1, "%s\\%s", g_game_dir, want);
    p[sizeof p - 1] = 0;
    if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES || strlen(p) >= n) return r;
    strcpy(out, p);
    printf("[ini] [CD-ROM] %s = %s (the game folder's)\n", key, out);
    return (DWORD)strlen(out);
}

/* The movies, in the log: SMACKW32's SmackOpen (ordinal 22), which opens the
 * file itself. The game imports it by ordinal, which native32_redirect does
 * not see, so its slot in the import table is set after the bind. This
 * SMACKW32 (1995) exports it undecorated: cdecl, not the later _SmackOpen@12. */
static void* (__cdecl* p_SmackOpen)(const char* name, DWORD flags, DWORD extra);
static void* __cdecl hb_SmackOpen(const char* name, DWORD flags, DWORD extra) {
    void* s = p_SmackOpen(name, flags, extra);
    printf("[smack] SmackOpen %s -> %s\n", (flags & 0x1000) ? "(a handle)" : name, s ? "ok" : "failed");   /* SMACKFILEHANDLE */
    return s;
}
static void hook_smackopen(void) {
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(uintptr_t)(EXE_BASE + MEM32(EXE_BASE + 0x3C));
    IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(uintptr_t)(EXE_BASE +
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; d->Name; d++) {
        if (_stricmp((char*)(uintptr_t)(EXE_BASE + d->Name), "smackw32.dll")) continue;
        uint32_t* names = (uint32_t*)(uintptr_t)(EXE_BASE + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        uint32_t* iat = (uint32_t*)(uintptr_t)(EXE_BASE + d->FirstThunk);
        for (int i = 0; names[i]; i++)
            if (names[i] == (IMAGE_ORDINAL_FLAG32 | 22) && iat[i]) {
                DWORD old;
                p_SmackOpen = (void*)(uintptr_t)iat[i];
                VirtualProtect(&iat[i], 4, PAGE_READWRITE, &old);
                iat[i] = (uint32_t)(uintptr_t)hb_SmackOpen;
            }
    }
}

/* Files the game opens, in the log (the first 200). */
static HANDLE WINAPI hb_CreateFileA(LPCSTR n, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl,
                                    HANDLE t) {
    static int count;
    HANDLE r = CreateFileA(n, acc, share, sa, disp, fl, t);
    if (count++ < 200 && strncmp(n, "system", 6) && !strstr(n, "netlab")) printf("[open] %s -> %s\n", n, r == INVALID_HANDLE_VALUE ? "not found" : "ok");
    return r;
}

static INT_PTR WINAPI hb_DialogBoxParamA(HINSTANCE hi, LPCSTR name, HWND parent, DLGPROC proc, LPARAM lp) {
    printf("[dialog] %u\n", (unsigned)(uintptr_t)name);
    INT_PTR r = DialogBoxParamA(hi, name, parent, proc, lp);
    printf("[dialog] %u -> %d\n", (unsigned)(uintptr_t)name, (int)r);
    return r;
}

/* Load Game and Save Game As: the file dialog, and what it answered. */
static BOOL WINAPI hb_GetOpenFileNameA(LPOPENFILENAMEA o) {
    BOOL r;
    printf("[filedialog] open in \"%s\" at %lu ms\n", o && o->lpstrInitialDir ? o->lpstrInitialDir : "", GetTickCount() - g_t0);
    r = GetOpenFileNameA(o);
    printf("[filedialog] -> %d \"%s\"\n", r, r && o->lpstrFile ? o->lpstrFile : "");
    return r;
}

static BOOL WINAPI hb_GetVolumeInformationA(LPCSTR root, LPSTR label, DWORD nlabel, LPDWORD serial, LPDWORD maxlen,
                                            LPDWORD flags, LPSTR fs, DWORD nfs) {
    BOOL r = GetVolumeInformationA(root, label, nlabel, serial, maxlen, flags, fs, nfs);
    printf("[volume] %s -> %d \"%s\"\n", root ? root : "(current)", r, r && label ? label : "");
    return r;
}

static UINT WINAPI hb_GetDriveTypeA(LPCSTR root) {
    UINT r = GetDriveTypeA(root);
    printf("[drive] %s -> %u\n", root ? root : "(current)", r);
    return r;
}

/* Windows 95 (4.0, build 950), as for Fury3: the engine reads NT as "full
 * screen through DISPDIB.DLL", which today's Windows never draws. */
static DWORD WINAPI hb_GetVersion(void) { return 0xC3B60004u; }

/* ---- --shot: a 32-bit shadow of what the game draws on its windows --------
 * (on --headless's private desktop a copy of the window itself is black) */
static DWORD g_shot_s[32];
static char g_shot_file[32][MAX_PATH];
static int g_shots;
static HDC g_shadow;
static uint8_t* g_shadow_px;     /* BGRX, top-down, 640x480 */

static void shadow_on(void) {
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), 640, -480, 1, 32, BI_RGB } };
    if (g_shadow || !g_shots || !g_classic) return;
    g_shadow = CreateCompatibleDC(NULL);
    SelectObject(g_shadow, CreateDIBSection(g_shadow, &bi, DIB_RGB_COLORS, (void**)&g_shadow_px, NULL, 0));
}

/* Where a window DC's (0,0) is in the frame's client area: the game draws on
 * a child (MFC's view) as often as on the frame. */
static POINT dc_origin(HDC d) {
    POINT p = { 0, 0 };
    HWND w = WindowFromDC(d), top = w ? GetAncestor(w, GA_ROOT) : NULL;
    if (w && top && w != top) MapWindowPoints(w, top, &p, 1);
    return p;
}

static void write_bmp(const char* file, int w, int h, const uint8_t* bgr, DWORD stride) {
    BITMAPINFOHEADER bh = { sizeof bh, w, h, 1, 24, BI_RGB };
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bh + stride * h, 0, 0, sizeof fh + sizeof bh };
    FILE* f = fopen(file, "wb");
    if (!f) return;
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&bh, sizeof bh, 1, f);
    fwrite(bgr, stride * h, 1, f);
    fclose(f);
    printf("[shot] %dx%d -> %s\n", w, h, file);
}

/* The screen under the presenter, else (--classic) the shadow. */
static DWORD WINAPI shot_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_shots; i++) {
        const uint8_t* px = g_screen_px ? (const uint8_t*)g_screen_px : g_shadow_px;
        int w = g_screen_px ? g_w : 640, h = g_screen_px ? g_h : 480;
        DWORD at = t0 + g_shot_s[i] * 1000, now = GetTickCount(), stride = (w * 3 + 3) & ~3u;
        uint8_t* out = (uint8_t*)calloc(stride, h);
        if (at > now) Sleep(at - now);
        if (!out) continue;
        GdiFlush();
        /* ponytail: read without a lock; a torn frame is fine for a shot. */
        for (int y = 0; px && y < h; y++)
            for (int x = 0; x < w; x++) memcpy(out + (size_t)(h - 1 - y) * stride + x * 3, px + ((size_t)y * w + x) * 4, 3);
        write_bmp(g_shot_file[i], w, h, out, stride);
        free(out);
    }
    return 0;
}

/* ---- --key VK@S: posted to the game, never SendInput (the user's session) */
static struct { WORD vk; DWORD at; } g_input[64];
static int g_ninput;

static BOOL CALLBACK find_dialog(HWND w, LPARAM out) {
    DWORD pid;
    char cls[16];
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && GetClassNameA(w, cls, sizeof cls) && !strcmp(cls, "#32770")) {
        *(HWND*)out = w;
        return FALSE;
    }
    return TRUE;
}
static BOOL CALLBACK find_window(HWND w, LPARAM out) {
    DWORD pid;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w)) { *(HWND*)out = w; return FALSE; }
    return TRUE;
}

/* A dialog's focused control while one is up, else the focus, else the game's window. */
static HWND key_window(void) {
    HWND w = NULL;
    GUITHREADINFO gi = { sizeof gi };
    EnumWindows(find_dialog, (LPARAM)&w);
    if (!w) EnumWindows(find_window, (LPARAM)&w);
    if (!w) w = g_wnd;
    if (w && GetGUIThreadInfo(GetWindowThreadProcessId(w, NULL), &gi) && gi.hwndFocus &&
        (gi.hwndFocus == w || IsChild(w, gi.hwndFocus)))
        return gi.hwndFocus;
    return w;
}

static void post_key(HWND w, WORD vk, int down) {
    LPARAM lp = 1 | ((LPARAM)MapVirtualKeyA(vk, 0) << 16);
    PostMessageA(w, down ? WM_KEYDOWN : WM_KEYUP, vk, down ? lp : lp | 0xC0000000);
}

static DWORD WINAPI input_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_ninput; i++) {
        DWORD at = t0 + g_input[i].at, now = GetTickCount();
        HWND w;
        if (at > now) Sleep(at - now);
        if (!(w = key_window())) { printf("[key] no window\n"); continue; }
        post_key(w, g_input[i].vk, 1);
        Sleep(150);
        post_key(w, g_input[i].vk, 0);
        printf("[key] 0x%02X at %lu ms to %p\n", g_input[i].vk, GetTickCount() - t0, (void*)w);
    }
    return 0;
}

/* How it draws: the first blits of each kind and size, in the log. */
static void blitlog(const char* f, HDC d, int w, int h, int sw, int sh) {
    static struct { const char* f; int w, h, sw, sh; } seen[32];
    static int n;
    for (int i = 0; i < n; i++)
        if (seen[i].f == f && seen[i].w == w && seen[i].h == h && seen[i].sw == sw && seen[i].sh == sh) return;
    if (n < 32) seen[n].f = f, seen[n].w = w, seen[n].h = h, seen[n].sw = sw, seen[n].sh = sh, n++;
    printf("[blit] %s to %p %dx%d from %dx%d\n", f, (void*)d, w, h, sw, sh);
}
/* A blit to the screen is a frame to present; with --classic each blit to a
 * window also lands in the --shot shadow, at the window's place in its frame. */
#define SHADOW(call) do { if (d && d == g_screen) InterlockedExchange(&g_dirty, 1); \
                          else if (g_shadow && WindowFromDC(d)) { POINT o = dc_origin(d); x += o.x, y += o.y; call; } } while (0)
static BOOL WINAPI hb_BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop) {
    BOOL r;
    blitlog("BitBlt", d, w, h, w, h);
    r = BitBlt(d, x, y, w, h, s, sx, sy, rop);
    SHADOW(if (s) BitBlt(g_shadow, x, y, w, h, s, sx, sy, rop));
    return r;
}
static BOOL WINAPI hb_StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop) {
    BOOL r;
    blitlog("StretchBlt", d, w, h, sw, sh);
    r = StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop);
    SHADOW(if (s) StretchBlt(g_shadow, x, y, w, h, s, sx, sy, sw, sh, rop));
    return r;
}
static int WINAPI hb_StretchDIBits(HDC d, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const void* bits,
                                   const BITMAPINFO* bi, UINT use, DWORD rop) {
    int r;
    blitlog("StretchDIBits", d, w, h, sw, sh);
    r = StretchDIBits(d, x, y, w, h, sx, sy, sw, sh, bits, bi, use, rop);
    /* DIB_PAL_COLORS indexes the DC's palette, which the shadow lacks */
    SHADOW(if (use == DIB_RGB_COLORS) StretchDIBits(g_shadow, x, y, w, h, sx, sy, sw, sh, bits, bi, use, rop));
    return r;
}
static int WINAPI hb_SetDIBitsToDevice(HDC d, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT start, UINT lines,
                                       const void* bits, const BITMAPINFO* bi, UINT use) {
    int r;
    blitlog("SetDIBitsToDevice", d, (int)w, (int)h, (int)w, (int)h);
    r = SetDIBitsToDevice(d, x, y, w, h, sx, sy, start, lines, bits, bi, use);
    SHADOW(if (use == DIB_RGB_COLORS) SetDIBitsToDevice(g_shadow, x, y, w, h, sx, sy, start, lines, bits, bi, use));
    return r;
}

static void redirect_calls(void) {
    native32_redirect("GetVersion", (void*)hb_GetVersion);
    native32_redirect("BitBlt", (void*)hb_BitBlt);
    native32_redirect("StretchBlt", (void*)hb_StretchBlt);
    native32_redirect("StretchDIBits", (void*)hb_StretchDIBits);
    native32_redirect("SetDIBitsToDevice", (void*)hb_SetDIBitsToDevice);
    native32_redirect("CreateWindowExA", (void*)hb_CreateWindowExA);
    native32_redirect("ShowWindow", (void*)hb_ShowWindow);
    native32_redirect("CreateFileA", (void*)hb_CreateFileA);
    native32_redirect("CreateDialogIndirectParamA", (void*)hb_CreateDialogIndirectParamA);
    native32_redirect("GetPrivateProfileIntA", (void*)hb_GetPrivateProfileIntA);
    native32_redirect("GetPrivateProfileStringA", (void*)hb_GetPrivateProfileStringA);
    native32_redirect("CreateDIBSection", (void*)hb_CreateDIBSection);
    if ((p_DirectDrawCreate = (void*)GetProcAddress(LoadLibraryA("ddraw.dll"), "DirectDrawCreate")))
        native32_redirect("DirectDrawCreate", (void*)hb_DirectDrawCreate);
    native32_redirect("DialogBoxParamA", (void*)hb_DialogBoxParamA);
    native32_redirect("GetVolumeInformationA", (void*)hb_GetVolumeInformationA);
    native32_redirect("GetDriveTypeA", (void*)hb_GetDriveTypeA);
    native32_redirect("GetOpenFileNameA", (void*)hb_GetOpenFileNameA);
    native32_redirect("InvalidateRect", (void*)hb_InvalidateRect);
    native32_redirect("InvalidateRgn", (void*)hb_InvalidateRgn);
    native32_redirect("RedrawWindow", (void*)hb_RedrawWindow);
    native32_redirect("SetCursorPos", (void*)hb_SetCursorPos);
    native32_redirect("GetCursorPos", (void*)hb_GetCursorPos);
    sound_redirect();
    pad_redirect();
    if (g_classic) return;
    native32_redirect("GetDC", (void*)hb_GetDC);
    native32_redirect("GetDCEx", (void*)hb_GetDCEx);
    native32_redirect("GetWindowDC", (void*)hb_GetWindowDC);
    native32_redirect("ReleaseDC", (void*)hb_ReleaseDC);
    native32_redirect("BeginPaint", (void*)hb_BeginPaint);
    native32_redirect("EndPaint", (void*)hb_EndPaint);
    native32_redirect("GetClientRect", (void*)hb_GetClientRect);
    native32_redirect("MoveWindow", (void*)hb_MoveWindow);
    native32_redirect("SetWindowPos", (void*)hb_SetWindowPos);
    native32_redirect("PeekMessageA", (void*)hb_PeekMessageA);
    native32_redirect("GetMessageA", (void*)hb_GetMessageA);
}

/* ---- faults and the watchdog ---------------------------------------------- */

recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

/* An address, named: a Windows DLL's export, or the host's own function. */
static void name_addr(HANDLE proc, DWORD64 a) {
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO* s = (SYMBOL_INFO*)buf;
    DWORD64 off = 0;
    char mod[MAX_PATH] = "?";
    HMODULE hm;
    s->SizeOfStruct = sizeof(SYMBOL_INFO), s->MaxNameLen = 255;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)a, &hm))
        GetModuleFileNameA(hm, mod, sizeof mod);
    const char* m = strrchr(mod, '\\');
    if (SymFromAddr(proc, a, &off, s)) fprintf(stderr, "    %08llX %s!%s+0x%llX\n", a, m ? m + 1 : mod, s->Name, off);
    else fprintf(stderr, "    %08llX %s\n", a, m ? m + 1 : mod);
}

/* The return addresses on a native stack, named (the .pdb beside the host). */
static void stack_names(DWORD esp) {
    char dir[MAX_PATH], *slash;
    HANDLE proc = GetCurrentProcess();
    int n = 0;
    GetModuleFileNameA(NULL, dir, sizeof dir);
    if ((slash = strrchr(dir, '\\'))) *slash = 0;
    SymInitialize(proc, dir, TRUE);
    for (DWORD p = esp; p < esp + 0x8000 && n < 30; p += 4) {
        MEMORY_BASIC_INFORMATION mi;
        DWORD v;
        if (!VirtualQuery((void*)(uintptr_t)p, &mi, sizeof mi) || mi.State != MEM_COMMIT) break;
        v = *(DWORD*)(uintptr_t)p;
        if (VirtualQuery((void*)(uintptr_t)v, &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.Type == MEM_IMAGE &&
            (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
            name_addr(proc, v);
            n++;
        }
    }
}

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    HMODULE hm;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    /* On Windows 95 the startup (sub_00439EB0) sets "VGA memory works"
     * (0x0050D740) and probes it with `test byte [0xA0000], 0` in a try; its
     * catch(...) clears the flag. native32 does not hand hardware faults to
     * the guest's handlers, so the host does what the catch does: the flag
     * goes to 0, and a zeroed read-only page answers the probe. */
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
        r->ExceptionInformation[1] - 0xA0000u < 0x10000u && g_cur_func == 0x00439EB0u &&
        (VirtualAlloc((void*)0xA0000, 0x1000, MEM_COMMIT, PAGE_READONLY) ||      /* reserved by native32 */
         VirtualAlloc((void*)0xA0000, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY))) {
        MEM32(0x0050D740u) = 0;
        printf("[vga] the 0xA0000 probe faulted, as on NT: no direct VGA\n");
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)r->ExceptionAddress, &hm) && hm != GetModuleHandleA(NULL))
        return EXCEPTION_CONTINUE_SEARCH;   /* Windows' own DLLs handle theirs */
    if (InterlockedExchange(&once, 1)) { Sleep(5000); TerminateProcess(GetCurrentProcess(), 3); }
    fprintf(stderr, "\n=== fault 0x%08lX at %p, thread %lu ===\n", r->ExceptionCode, r->ExceptionAddress,
            GetCurrentThreadId());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        fprintf(stderr, "  %s of 0x%08X\n", r->ExceptionInformation[0] == 0 ? "read" :
                r->ExceptionInformation[0] == 1 ? "write" : "execute", (uint32_t)r->ExceptionInformation[1]);
    fprintf(stderr, "  in lifted sub_%08X, last native call %s\n", g_cur_func, g_cur_import);
    fprintf(stderr, "  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
            g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    native32_dump_icalls(12);
    stack_names(ep->ContextRecord->Esp);
    recomp_trace_flush();
    sound_close();
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Where the game's first thread is when the watchdog fires (a thread blocked
 * in a native call, a modal loop or a wait, shows only here). */
static HANDLE g_main_thread;

static void main_thread_stack(void) {
    CONTEXT c = { 0 };
    if (!g_main_thread || SuspendThread(g_main_thread) == (DWORD)-1) return;
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (GetThreadContext(g_main_thread, &c)) {
        fprintf(stderr, "  the game's first thread: eip=%08lX esp=%08lX\n", c.Eip, c.Esp);
        stack_names(c.Esp);
    }
    ResumeThread(g_main_thread);
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    main_thread_stack();
    fprintf(stderr, "\n[watchdog] %lu s: %ld frames presented\n", g_watchdog_s, g_frames);
    fprintf(stderr, "[watchdog] %lu s: in sub_%08X, last native call %s, %u indirect calls\n",
            g_watchdog_s, g_cur_func, g_cur_import, g_icall_count);
    native32_dump_icalls(8);
    recomp_trace_flush();
    sound_close();
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

/* --native-trace-at S: every native call, for one second from second S. */
static DWORD g_trace_at;
static DWORD WINAPI trace_window(LPVOID unused) {
    (void)unused;
    Sleep(g_trace_at * 1000);
    native32_trace_native = 1;
    Sleep(1000);
    native32_trace_native = 0;
    return 0;
}

static int set_resolution(const char* s) {
    int w, h;
    if (sscanf(s, "%dx%d", &w, &h) != 2 || w < 320 || h < 200 || w > 4096 || h > 4096) return 0;
    g_w = w, g_h = h;
    return 1;
}

/* ---- the F10 menu: the pad -------------------------------------------- */
enum { CMD_PAD = 1 };
static void pad_menu(void* m) {
    AppendMenuA((HMENU)m, MF_STRING | (g_pad_on ? MF_CHECKED : 0), CMD_PAD, "Xbox controller as joystick");
}
static void pad_command(int id) {
    if (id != CMD_PAD) return;
    g_pad_on = !g_pad_on;
    present_ini_set_int("hellbender", "pad", g_pad_on);
}

static int host_main(int argc, char** argv) {
    const char* game = "game";
    const char* wav = NULL;
    char res[32];
    int run = 0;
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--mute") ||
            (!strcmp(argv[i], "--headless") && !GetEnvironmentVariableA("PCRECOMP_MUTE", NULL, 0)))
            SetEnvironmentVariableA("PCRECOMP_MUTE", "1");
    for (int i = 1; i < argc; i++) {
        int rc;
        if (!strcmp(argv[i], "--headless") && (rc = native32_headless()) >= 0) return rc;
    }
    present_load_settings();
    present_ini_get("display", "resolution", "640x480", res, sizeof res);
    set_resolution(res);
    g_pad_on = present_ini_int("hellbender", "pad", 1);
    for (int i = 1; i < argc; i++) {
        int n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (present_arg(argc, argv, &i)) continue;
        if (pad_arg(argc, argv, &i)) continue;
        if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--classic")) g_classic = 1;
        else if (!strcmp(argv[i], "--res") && i + 1 < argc) { if (!set_resolution(argv[++i])) return 1; }
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav = argv[++i];
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--mute")) ;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(argv[i], "--native-trace-at") && i + 1 < argc) g_trace_at = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--windowed")) g_windowed = 1;
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_shots < 32) {
            g_shot_s[g_shots] = strtoul(argv[++i], NULL, 0);
            strncpy(g_shot_file[g_shots++], argv[++i], MAX_PATH - 1);
        } else if (!strcmp(argv[i], "--key") && i + 1 < argc && strchr(argv[i + 1], '@') && g_ninput < 64) {
            g_input[g_ninput].vk = (WORD)strtoul(argv[++i], NULL, 0);
            g_input[g_ninput++].at = (DWORD)(atof(strchr(argv[i], '@') + 1) * 1000);
        }
        else {
            printf("usage: hellbender [--run] [--game DIR] [--classic] [--res WxH] [--headless] [--mute]\n"
                   "                  [--scale sharp|smooth|crt|nearest|integer] [--fullscreen|--windowed]\n"
                   "                  [--vsync 0|1] [--gdi] [--no-pad] [--fake-pad S MS BUTTONS LX LY RX RY LT RT]\n"
                   "                  [--shot S FILE.bmp] [--wav FILE.wav] [--key VK@S] [--watchdog S]\n"
                   "                  [--native-trace] [--native-trace-at S]\n");
            recomp_trace_help();
            return argv[i][1] == 'h' || argv[i][2] == 'h' ? 0 : 1;
        }
    }
    if (g_classic) g_pad_on = 0;
    g_scripted = g_ninput > 0;
    GetFullPathNameA(game, MAX_PATH, g_game_dir, NULL);
    {
        char exe[MAX_PATH];
        _snprintf(exe, sizeof exe - 1, "%s\\HELLBEND.EXE", g_game_dir);
        exe[MAX_PATH - 1] = 0;
        native32_hold_image(exe, EXE_BASE);
    }
    native32_init();
    native32_palette_device();   /* a 256-colour desktop, as the game was made for */
    redirect_calls();
    /* The game's command line is its own, not the host's: MFC's
     * ProcessShellCommand reads any word that is not a flag as a document to
     * open, a saved game ("--shot 30 C:\x.bmp" opened x.bmp and stopped with
     * "Fatal error: corrupt save game file" when it was there). */
    {
        char line[MAX_PATH + 16];
        _snprintf(line, sizeof line - 1, "\"%s\\HELLBEND.EXE\"", g_game_dir);
        line[sizeof line - 1] = 0;
        native32_set_command_line(line);
    }
    if (wav) sound_tap(wav);
    if (!g_classic) screen_make();
    AddVectoredExceptionHandler(0, crash);
    printf("Hellbender recomp host\n  lifted functions in dispatch: %u\n  %dx%d, %s\n", recomp_dispatch_count,
           g_w, g_h, g_classic ? "classic windows" : "presenter");
    SetDllDirectoryA(g_game_dir);   /* SMACKW32.DLL */
    if (native32_modules_map(g_game_dir, g_game_dir, g_mods, 1) != 1) {
        fprintf(stderr, "cannot map %s\\HELLBEND.EXE at 0x%08X\n", g_game_dir, EXE_BASE);
        return 1;
    }
    native32_shim_t shims[] = { { "MessageBoxA", shim_MessageBoxA } };
    int missing = native32_modules_bind(shims, 1);
    if (missing) fprintf(stderr, "warning: %d imports unresolved\n", missing);
    hook_smackopen();
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(uintptr_t)(EXE_BASE + MEM32(EXE_BASE + 0x3C));
    uint32_t entry = EXE_BASE + nt->OptionalHeader.AddressOfEntryPoint;
    if (!run) {
        printf("\n(dry run: mapped and bound; --run enters 0x%08X)\n", entry);
        return missing ? 1 : 0;
    }
    if (!SetCurrentDirectoryA(g_game_dir)) { fprintf(stderr, "cannot enter %s\n", g_game_dir); return 1; }
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    shadow_on();
    if (g_shots) CloseHandle(CreateThread(NULL, 0, shot_thread, NULL, 0, NULL));
    if (g_ninput) CloseHandle(CreateThread(NULL, 0, input_thread, NULL, 0, NULL));
    if (g_trace_at) CloseHandle(CreateThread(NULL, 0, trace_window, NULL, 0, NULL));
    if (!native32_attach_imports(EXE_BASE)) return 1;
    printf("  entering 0x%08X\n\n", entry);
    g_t0 = GetTickCount();
    native32_call_guest(entry, 0, NULL);
    sound_close();
    printf("\nentry returned eax=%08X\n", g_eax);
    return (int)g_eax;
}

/* Lifted code nests deeply on the host's C stack: 16 MB on a thread of its
 * own; the first thread is linked with 256 KB so it fits below the image. */
static int g_argc;
static char** g_argv;
static DWORD WINAPI host_thread(LPVOID unused) { (void)unused; return (DWORD)host_main(g_argc, g_argv); }

int main(int argc, char** argv) {
    DWORD code = 1;
    g_argc = argc;
    g_argv = argv;
    HANDLE t = CreateThread(NULL, 16u << 20, host_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) return 1;
    WaitForSingleObject(t, INFINITE);
    GetExitCodeThread(t, &code);
    return (int)code;
}
