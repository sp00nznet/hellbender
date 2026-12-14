/*
 * Hellbender - the native Linux host.
 *
 * The same lifted C as the Windows build (src/recomp/gen), on pcrecomp's
 * runtime/win32hle instead of runtime/native32: every Win32 call the game
 * makes is answered by win32hle (files, the .ini, MFC's windows and dialogs,
 * GDI on an SDL2 window, WINMM's timers and waveOut), so there is no Windows
 * and no Wine. A 32-bit program (gcc -m32, cmake/linux-i386.cmake): the
 * guest's addresses are host addresses. Fury3's src/linux/main.c is the
 * model; docs/bringup.md, "Linux", has each wall and its fix.
 *
 *   build-linux/hellbender --run                 # the game in ./game
 *   build-linux/hellbender --run --headless --watchdog 60 --key 0x71@8 --key 0x0D@12 --shot 40 s.ppm
 *
 * The game is MFC: a frame, its MDI client, one MDI child and the view in
 * it, where the game draws (it StretchBlts its 8-bit picture to the view in
 * WM_PAINT). win32hle has one window surface, which is the SDL window's
 * picture, and shows no other window: the view fills it, and the game's
 * dialogs (Quick Configuration at the start, New Game, the options) work
 * unseen, by the keyboard.
 *
 * What the game needs answered differently from win32hle's defaults is here,
 * as in src/runtime/host.c: Windows 95 for GetVersion (on NT the game goes
 * full screen through DISPDIB.DLL), the VGA probe's fault, its [CD-ROM]
 * paths found in the game folder, the view's size and its paints while the
 * frame is hidden, and its message boxes answered. No movies yet (Smacker is
 * a Windows DLL), and no Xbox pad.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <unistd.h>
#include <limits.h>
#include <pthread.h>
#include <execinfo.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "win32hle.h"
#include "pe_loader.h"
#include "host.h"

#define IMAGE_BASE   0x00400000u
#define GUEST_EXE    "C:\\HELLBEND.EXE"
#define VGA_PROBE_FN 0x00439EB0u   /* the startup's VGA probe, and the flag it sets */
#define VGA_FLAG     0x0050D740u
#define SCREEN_W     640
#define SCREEN_H     480

#define WM_PAINT   0x000Fu
#define WM_COMMAND 0x0111u
#define WS_VISIBLE 0x10000000u

int g_headless;
static unsigned g_watchdog_s;

/* ---- the screen: what the game's window DCs draw into -------------------- */

static uint32_t g_screen[SCREEN_W * SCREEN_H];

static recomp_func_t hle_fn(const win32hle_shim* t, const char* name) {
    for (; t->name; t++) if (!strcmp(t->name, name)) return t->fn;
    return NULL;
}
/* win32hle's own answers, under ours. */
static recomp_func_t g_hle_ini, g_hle_ini_int, g_hle_create, g_hle_show, g_hle_move, g_hle_setpos, g_hle_clientrect,
                     g_hle_invalidate, g_hle_redraw, g_hle_dialog, g_hle_dialog_indirect, g_hle_bitblt, g_hle_stretchblt,
                     g_hle_stretchdib;
static volatile uint32_t g_wnd;    /* the game's frame */
static volatile uint32_t g_view;   /* MFC's view, where it draws */

/* ---- what the game needs answered its own way --------------------------- */

static void hb_GetVersion(void) { RET(0xC3B60004u, 0); }   /* Windows 95, as host.c */

/* Message boxes go to the log and answer the safe way: Cancel, No, Abort. */
static void hb_MessageBoxA(void) {                          /* (hwnd, text, caption, type) */
    uint32_t type = A32(3) & 0xF, r = 1;                    /* IDOK */
    if (type == 1 || type == 5 || type == 3) r = 2;         /* OKCANCEL, RETRYCANCEL, YESNOCANCEL: IDCANCEL */
    else if (type == 4) r = 7;                              /* YESNO: IDNO */
    else if (type == 2) r = 3;                              /* ABORTRETRYIGNORE: IDABORT */
    fprintf(stderr, "[messagebox] %s: %s -> %u\n", ASTR(2) ? ASTR(2) : "", ASTR(1) ? ASTR(1) : "", r);
    RET(r, 4);
}

/* [CD-ROM] names where the game's files are, as its setup wrote them:
 * startupPodName and gamePodName the two archives, looked for in the game
 * folder (C:), in system\ or at its top, whatever drive the .ini names; and
 * CDROMPath the movies' folder, the CD's system\Story. That one is answered
 * empty, as a copied game folder has it, and the game then plays no movie:
 * Smacker (SMACKW32.DLL) is not here yet. */
static void hb_GetPrivateProfileStringA(void) {             /* (sec, key, def, out, n, file) */
    const char *sec = ASTR(0), *key = A32(1) ? ASTR(1) : NULL, *want = NULL;
    uint32_t out = A32(3), n = A32(4);
    if (sec && key && out && n && !strcasecmp(sec, "CD-ROM")) {
        if (!strcasecmp(key, "startupPodName")) want = "STARTUP.POD";
        else if (!strcasecmp(key, "gamePodName")) want = "GAME.POD";
        else if (!strcasecmp(key, "CDROMPath")) {
            MEM8(out) = 0;
            fprintf(stderr, "[ini] [CD-ROM] CDROMPath = (empty: no movies)\n");
            RET(0, 6);
        }
    }
    if (want) {
        static const char* const dirs[] = { "C:\\SYSTEM\\", "C:\\" };
        char g[64], h[PATH_MAX];
        for (int i = 0; i < 2; i++) {
            snprintf(g, sizeof g, "%s%s", dirs[i], want);
            if (!hle_host_path(g, h, sizeof h)) continue;
            snprintf((char*)hle_ptr(out), n, "%s", g);
            fprintf(stderr, "[ini] [CD-ROM] %s = %s\n", key, g);
            RET(strlen(g) < n ? strlen(g) : n - 1, 6);
        }
    }
    g_hle_ini();
}

/* The game's settings, in the log. [Graphics] autoFullScreen is 0: a mission
 * stays in the window (the game's full screen is DirectDraw's exclusive
 * mode), as under the Windows host's presenter. [Help] showQuickHelpFlag is
 * 0: the Quick Help dialog it opens over a mission would wait unseen. */
static void hb_GetPrivateProfileIntA(void) {                /* (sec, key, def, file) */
    char sec[48], key[48];
    snprintf(sec, sizeof sec, "%s", A32(0) ? ASTR(0) : "");
    snprintf(key, sizeof key, "%s", A32(1) ? ASTR(1) : "");
    g_hle_ini_int();
    if (!strcasecmp(key, "autoFullScreen") || !strcasecmp(key, "showQuickHelpFlag")) g_eax = 0;
    fprintf(stderr, "[ini] [%s] %s = %u\n", sec, key, g_eax);
}

/* The game's windows, in the log: the frame (no parent) and MFC's view. */
static void hb_CreateWindowExA(void) {
    uint32_t parent = A32(8), st = A32(3);
    int w = (int)A32(6), h = (int)A32(7);
    g_hle_create();
    const char* cls = g_eax ? hle_window_class(g_eax) : NULL;
    fprintf(stderr, "[window] class %s %dx%d style %08X parent %08X -> %08X\n", cls ? cls : "?", w, h, st, parent, g_eax);
    if (g_eax && !parent) g_wnd = g_eax;
    if (g_eax && parent && cls && !strcmp(cls, "AfxFrameOrView40s")) g_view = g_eax;
}

/* The game draws in WM_PAINT: the title after InvalidateRect, each mission
 * frame through RedrawWindow(RDW_INVALIDATE | RDW_UPDATENOW). Until the game
 * shows its frame (after the Quick Configuration dialog) the view is hidden,
 * and a hidden window gets no WM_PAINT, here as on Windows: the paint is
 * posted, or sent for RDW_UPDATENOW, as src/runtime/host.c does. */
static int shown(uint32_t h) {
    for (; h; h = hle_window_parent(h)) if (!(hle_window_style(h) & WS_VISIBLE)) return 0;
    return 1;
}
static void hb_InvalidateRect(void) {                       /* (hwnd, rect, erase) */
    uint32_t h = A32(0);
    g_hle_invalidate();
    if (h && h == g_view && !shown(h)) hle_post_message(h, WM_PAINT, 0, 0);
}
static void hb_RedrawWindow(void) {                         /* (hwnd, rect, rgn, flags) */
    uint32_t h = A32(0), fl = A32(3);
    g_hle_redraw();
    uint32_t r = g_eax;
    if (h && h == g_view && (fl & 1u) && !shown(h)) {
        if (fl & 0x100u) hle_send(h, WM_PAINT, 0, 0);
        else hle_post_message(h, WM_PAINT, 0, 0);
    }
    g_eax = r;
}

/* What win32hle has no answer for yet: no drops, no help ids, one window, no
 * minimizing and MM_TEXT only. ponytail: here, as in Fury3's host;
 * win32hle's once they are the same for both. */
static void hb_ret0_2(void) { RET(0, 2); }        /* DragAcceptFiles */
static void hb_ret1_2(void) { RET(1, 2); }        /* SetWindowContextHelpId; SetMapMode, SetStretchBltMode: the old mode */
static void hb_arg0_1(void) { RET(A32(0), 1); }   /* GetLastActivePopup: the window itself */
static void hb_ret0_0(void) { RET(0, 0); }        /* CommDlgExtendedError */
static void hb_ret0_1(void) { RET(0, 1); }        /* IsIconic */
static void hb_ret1_1(void) { RET(1, 1); }        /* GetMapMode: MM_TEXT */

/* A shim of win32hle's, called from one of ours with arguments of our own. */
static void call_shim(recomp_func_t fn, int n, const uint32_t* a) {
    g_esp -= 4u + 4u * (uint32_t)n;
    MEM32(g_esp) = 0;
    for (int i = 0; i < n; i++) MEM32(g_esp + 4u + 4u * (uint32_t)i) = a[i];
    fn();                                             /* pops them (stdcall) */
}

/* MFC maximizes the MDI child (ShowWindow SW_MAXIMIZE) to fill the frame;
 * win32hle's windows have no frame, so maximized is the whole screen. */
static void hb_ShowWindow(void) {                     /* (hwnd, cmd) */
    fprintf(stderr, "[show] %08X %u\n", A32(0), A32(1));
    if (A32(1) == 3) {
        uint32_t a[6] = { A32(0), 0, 0, SCREEN_W, SCREEN_H, 1 };
        call_shim(g_hle_move, 6, a);
    }
    g_hle_show();
}

/* The frame is the screen, wherever the game puts it on a desktop (it
 * centres it; on a desktop of the game's own 640x480 it hangs the frame's
 * border over the edges); the view hears it is the screen's size, whatever
 * MFC's layout made it (the maximized MDI child hangs its border over too),
 * as under the Windows host's presenter. */
static void hb_MoveWindow(void) {                     /* (hwnd, x, y, w, h, repaint) */
    if (A32(0) && A32(0) == g_wnd)
        MEM32(g_esp + 8) = 0, MEM32(g_esp + 12) = 0, MEM32(g_esp + 16) = SCREEN_W, MEM32(g_esp + 20) = SCREEN_H;
    g_hle_move();
}
static void hb_SetWindowPos(void) {                   /* (hwnd, after, x, y, cx, cy, flags) */
    if (A32(0) && A32(0) == g_wnd && (A32(6) & 3u) != 3u) {   /* not SWP_NOSIZE | SWP_NOMOVE */
        MEM32(g_esp + 12) = 0, MEM32(g_esp + 16) = 0, MEM32(g_esp + 20) = SCREEN_W, MEM32(g_esp + 24) = SCREEN_H;
        MEM32(g_esp + 28) = A32(6) & ~3u;
    }
    g_hle_setpos();
}
static void hb_GetClientRect(void) {                  /* (hwnd, &RECT) */
    uint32_t h = A32(0), r = A32(1);
    if (h && h == g_view && r) {
        MEM32(r) = 0, MEM32(r + 4) = 0, MEM32(r + 8) = SCREEN_W, MEM32(r + 12) = SCREEN_H;
        RET(1, 2);
    }
    g_hle_clientrect();
}

/* How it draws: the first blits of each kind and size, in the log. */
static void blitlog(const char* f, uint32_t d, int w, int h, int sw, int sh) {
    static struct { const char* f; int w, h, sw, sh; } seen[32];
    static int n;
    for (int i = 0; i < n; i++)
        if (seen[i].f == f && seen[i].w == w && seen[i].h == h && seen[i].sw == sw && seen[i].sh == sh) return;
    if (n < 32) seen[n].f = f, seen[n].w = w, seen[n].h = h, seen[n].sw = sw, seen[n].sh = sh, n++;
    fprintf(stderr, "[blit] %s to %08X %dx%d from %dx%d\n", f, d, w, h, sw, sh);
}
static void hb_BitBlt(void) {
    blitlog("BitBlt", A32(0), (int)A32(3), (int)A32(4), (int)A32(3), (int)A32(4));
    g_hle_bitblt();
}
static void hb_StretchBlt(void) {
    blitlog("StretchBlt", A32(0), (int)A32(3), (int)A32(4), (int)A32(8), (int)A32(9));
    g_hle_stretchblt();
}
static void hb_StretchDIBits(void) {
    blitlog("StretchDIBits", A32(0), (int)A32(3), (int)A32(4), (int)A32(7), (int)A32(8));
    g_hle_stretchdib();
}

/* MFC's dialogs (CDialog::DoModal is CreateDialogIndirect and a modal loop
 * of its own), in the log: the resource's number and its caption.
 *
 * Number 265 is Quick Configuration, the game's start: New Game,
 * Multiplayer, Restore Game, Demo, Main Menu and Close, as buttons on a
 * picture the game paints on the dialog itself. win32hle shows no dialog,
 * so one of them is pressed for it: --start, Main Menu by default (the
 * title, where F2 is New Game). --start dialog leaves it up, unseen. */
#define QUICK_CONFIGURATION 265
static uint32_t g_start = 1240;                          /* Main Menu's button */
static void hb_CreateDialogIndirectParamA(void) {        /* (hinst, template, parent, proc, lParam) */
    uint32_t t = A32(1), id = hle_dialog_resource_id(t);
    char cap[96] = "";
    if (t) {
        const uint8_t* p = (const uint8_t*)hle_ptr(t);
        p += p[0] == 1 && p[1] == 0 && p[2] == 0xFF && p[3] == 0xFF ? 26 : 18;   /* DLGTEMPLATE[EX]; then menu, class, title */
        for (int k = 0; k < 2; k++) {
            if (p[0] == 0xFF && p[1] == 0xFF) p += 4;
            else { while (p[0] | p[1]) p += 2; p += 2; }
        }
        for (int i = 0; i < 95 && (p[0] | p[1]); i++, p += 2) cap[i] = p[1] || p[0] > 0x7E ? '?' : (char)p[0], cap[i + 1] = 0;
    }
    g_hle_dialog_indirect();
    uint32_t dlg = g_eax;
    fprintf(stderr, "[dialog] %u \"%s\" -> %08X\n", id, cap, dlg);
    if (id == QUICK_CONFIGURATION && dlg && g_start) {
        fprintf(stderr, "[dialog] Quick Configuration: button %u pressed (--start)\n", g_start);
        hle_post_message(dlg, WM_COMMAND, g_start, hle_dialog_item(dlg, g_start));   /* BN_CLICKED */
    }
    g_eax = dlg;
}
static void hb_DialogBoxParamA(void) {                   /* (hinst, name, parent, proc, lParam) */
    uint32_t id = A32(1);
    fprintf(stderr, "[dialog] %u\n", id);
    g_hle_dialog();
    fprintf(stderr, "[dialog] %u -> %d\n", id, (int)g_eax);
}

/* Save Game and Resume Game ask for a file through the file dialog (in the
 * game folder's data\, *.hel), which win32hle does not show: the one file
 * --save names (saved, by default) is the answer, and for Resume Game only
 * when it is there. */
static const char* g_save = "saved";
static void filedialog(int save) {                     /* (OPENFILENAMEA*) */
    uint32_t o = A32(0), file = o ? MEM32(o + 28) : 0, max = o ? MEM32(o + 32) : 0;
    const char *dir = o && MEM32(o + 44) ? (const char*)hle_ptr(MEM32(o + 44)) : "C:\\data";
    const char *ext = o && MEM32(o + 60) ? (const char*)hle_ptr(MEM32(o + 60)) : "hel";
    char g[300], h[PATH_MAX], d[PATH_MAX];
    int n = snprintf(g, sizeof g, "%s\\%s.%s", dir, g_save, ext);
    int there = hle_host_path(g, h, sizeof h);
    if (!file || n < 0 || (uint32_t)n >= max || n >= (int)sizeof g || (!save && !there)) {
        fprintf(stderr, "[filedialog] %s %s: %s\n", save ? "save" : "open", g, save ? "cancelled" : "not there, cancelled");
        RET(0, 1);
    }
    if (save && hle_host_path(dir, d, sizeof d) == 0 && d[0]) mkdir(d, 0755), hle_path_changed();
    strcpy((char*)hle_ptr(file), g);
    const char *name = strrchr(g, '\\') + 1, *dot = strrchr(g, '.') + 1;
    MEM16(o + 56) = (uint16_t)(name - g), MEM16(o + 58) = (uint16_t)(dot - g);   /* nFileOffset, nFileExtension */
    if (MEM32(o + 36) && MEM32(o + 40) > strlen(name)) strcpy((char*)hle_ptr(MEM32(o + 36)), name);   /* lpstrFileTitle */
    fprintf(stderr, "[filedialog] %s -> %s\n", save ? "save" : "open", g);
    RET(1, 1);
}
static void hb_GetOpenFileNameA(void) { filedialog(0); }
static void hb_GetSaveFileNameA(void) { filedialog(1); }

/* ---- --wav FILE: a copy of every buffer the game hands waveOut, as a WAV,
 * so a muted run still proves there was sound (src/runtime/sound.c's tap).
 * Hellbender mixes its effects and music itself (11025 Hz by HELLBEND.INI
 * [Sound] mixSpeed) and streams the mix through waveOutWrite; win32hle
 * plays it, the tap only reads it. */
static recomp_func_t g_hle_waveopen, g_hle_wavewrite;
static FILE* g_wav;
static uint8_t g_wav_fmt[16];
static uint32_t g_wav_data, g_wav_said, g_wav_out;
static void wav_header(void) {
    uint32_t fsize = 16, riff = 4 + 8 + fsize + 8 + g_wav_data;
    fseek(g_wav, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, g_wav), fwrite(&riff, 4, 1, g_wav), fwrite("WAVEfmt ", 1, 8, g_wav);
    fwrite(&fsize, 4, 1, g_wav), fwrite(g_wav_fmt, 16, 1, g_wav);
    fwrite("data", 1, 4, g_wav), fwrite(&g_wav_data, 4, 1, g_wav);
    fseek(g_wav, 0, SEEK_END);
    fflush(g_wav);
}
static void hb_waveOutOpen(void) {                        /* (&hwo, dev, &WAVEFORMATEX, cb, inst, flags) */
    uint32_t ph = A32(0), f = A32(2), fl = A32(5);
    g_hle_waveopen();
    uint32_t r = g_eax;
    if (f) fprintf(stderr, "[snd] waveOutOpen %u Hz, %u-bit, %u channel(s), flags %X -> %u\n", MEM32(f + 4), MEM16(f + 14),
                   MEM16(f + 2), fl, r);
    if (!r && f && ph && !(fl & 1u)) g_wav_out = MEM32(ph), memcpy(g_wav_fmt, hle_ptr(f), 16);
    g_eax = r;
}
static void hb_waveOutWrite(void) {                       /* (hwo, &WAVEHDR, size) */
    uint32_t wh = A32(1);
    if (g_wav && A32(0) == g_wav_out && wh && MEM32(wh)) {
        if (!g_wav_data) wav_header();
        fwrite(hle_ptr(MEM32(wh)), 1, MEM32(wh + 4), g_wav);
        g_wav_data += MEM32(wh + 4);
        if (g_wav_data - g_wav_said >= *(uint32_t*)(g_wav_fmt + 8)) wav_header(), g_wav_said = g_wav_data;   /* readable mid-run */
    }
    g_hle_wavewrite();
}

static const win32hle_shim g_shims[] = {
    { "GetVersion", hb_GetVersion }, { "MessageBoxA", hb_MessageBoxA },
    { "GetPrivateProfileStringA", hb_GetPrivateProfileStringA }, { "GetPrivateProfileIntA", hb_GetPrivateProfileIntA },
    { "CreateWindowExA", hb_CreateWindowExA }, { "ShowWindow", hb_ShowWindow },
    { "MoveWindow", hb_MoveWindow }, { "SetWindowPos", hb_SetWindowPos }, { "GetClientRect", hb_GetClientRect },
    { "InvalidateRect", hb_InvalidateRect }, { "RedrawWindow", hb_RedrawWindow },
    { "BitBlt", hb_BitBlt }, { "StretchBlt", hb_StretchBlt }, { "StretchDIBits", hb_StretchDIBits },
    { "CreateDialogIndirectParamA", hb_CreateDialogIndirectParamA }, { "DialogBoxParamA", hb_DialogBoxParamA },
    { "DragAcceptFiles", hb_ret0_2 }, { "SetWindowContextHelpId", hb_ret1_2 },
    { "GetLastActivePopup", hb_arg0_1 }, { "IsIconic", hb_ret0_1 }, { "GetMapMode", hb_ret1_1 },
    { "SetMapMode", hb_ret1_2 }, { "SetStretchBltMode", hb_ret1_2 }, { "CommDlgExtendedError", hb_ret0_0 },
    { "GetOpenFileNameA", hb_GetOpenFileNameA }, { "GetSaveFileNameA", hb_GetSaveFileNameA },
    { "waveOutOpen", hb_waveOutOpen }, { "waveOutWrite", hb_waveOutWrite },
    { 0, 0 }
};

/* ---- faults, the watchdog, scripted keys and shots ------------------------ */

/* The lift's landing pads (RECOMP_EH_FRAME: the CRT's __try frames), as
 * native32's eh32.c keeps them. ponytail: nothing raises into them here (a
 * guest fault is a host fault, on_fault); eh32.c's dispatch if one must. */
static __thread recomp_ehframe_t* t_frames;
void recomp_eh_push(recomp_ehframe_t* f) { f->prev = t_frames; t_frames = f; }
void recomp_eh_pop(recomp_ehframe_t* f) {
    for (recomp_ehframe_t* p = t_frames; p; p = p->prev)
        if (p == f) { t_frames = f->prev; return; }
}

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X  (called from 0x%08X)\n", va, g_cur_func);
    hle_exit(2);
}

static void on_fault(int sig, siginfo_t* si, void* uc) {
    static volatile int once;
    (void)uc;
    /* On Windows 95 the startup (sub_00439EB0) sets "VGA memory works"
     * (0x0050D740) and probes it with `test byte [0xA0000], 0` in a try; its
     * catch(...) clears the flag. A guest fault is a host fault here, so the
     * host does what the catch does, as src/runtime/host.c: the flag goes to
     * 0, and a zeroed read-only page answers the probe when it runs again. */
    if (sig == SIGSEGV && (uintptr_t)si->si_addr - 0xA0000u < 0x10000u && g_cur_func == VGA_PROBE_FN &&
        mmap((void*)0xA0000, 0x1000, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED) {
        static const char msg[] = "[vga] the 0xA0000 probe faulted, as on NT: no direct VGA\n";
        MEM32(VGA_FLAG) = 0;
        if (write(2, msg, sizeof msg - 1)) {}
        return;
    }
    if (__sync_lock_test_and_set(&once, 1)) _exit(3);
    fprintf(stderr, "\n=== fault: signal %d, address %p ===\n  in lifted sub_%08X, last import %s\n", sig, si->si_addr,
            g_cur_func, g_cur_import ? g_cur_import : "(none)");
    void* frames[32];
    backtrace_symbols_fd(frames, backtrace(frames, 32), 2);
    _exit(3);
}

/* --shot S FILE: the screen as a PPM S seconds after start; --key VK@S[:MS]:
 * a key held for MS milliseconds (150 by default), as the keyboard's: to
 * the focus, MFC's view or a dialog's control; --type TEXT@S: its letters
 * and digits, one after another (a cheat code, in flight). All in time
 * order, each on a thread of its own, so a held key does not delay the
 * next. */
#define MAX_EVENTS 256
typedef struct { double t; uint32_t vk, ms; char text[32], file[PATH_MAX]; } ev_t;
static ev_t g_ev[MAX_EVENTS];
static int g_nev;
static uint32_t g_t0;

/* --windows: the windows there are, in the log with each --shot. */
static int g_log_windows;
static void windows_log(void) {
    for (uint32_t h = 0x00010000u; h < 0x00011000u; h += 0x10) {
        int l, t, r, b;
        if (!hle_is_window(h) || !hle_window_screen_rect(h, &l, &t, &r, &b)) continue;
        fprintf(stderr, "[windows] %08X parent %08X style %08X %-18s %d,%d %dx%d\n", h, hle_window_parent(h),
                hle_window_style(h), hle_window_class(h) ? hle_window_class(h) : "?", l, t, r - l, b - t);
    }
}

static void shot(const char* file) {
    if (g_log_windows) { mach_enter(); windows_log(); mach_leave(); }
    FILE* f = fopen(file, "wb");
    if (!f) { fprintf(stderr, "[shot] cannot write %s\n", file); return; }
    fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
        uint8_t rgb[3] = { (uint8_t)(g_screen[i] >> 16), (uint8_t)(g_screen[i] >> 8), (uint8_t)g_screen[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    fprintf(stderr, "[shot] %s\n", file);
}

/* A key's scan code (set 1): the game's [Control] and [Game] keys are these. */
static uint32_t scan_of(uint32_t vk) {
    static const uint8_t scan[256] = {
        [0x08] = 0x0E, [0x09] = 0x0F, [0x0D] = 0x1C, [0x10] = 0x2A, [0x11] = 0x1D, [0x12] = 0x38, [0x13] = 0x45,
        [0x1B] = 0x01, [0x20] = 0x39, [0x21] = 0x49, [0x22] = 0x51, [0x23] = 0x4F, [0x24] = 0x47, [0x25] = 0x4B,
        [0x26] = 0x48, [0x27] = 0x4D, [0x28] = 0x50, [0x2D] = 0x52, [0x2E] = 0x53,
        ['1'] = 2, ['2'] = 3, ['3'] = 4, ['4'] = 5, ['5'] = 6, ['6'] = 7, ['7'] = 8, ['8'] = 9, ['9'] = 10, ['0'] = 11,
        ['Q'] = 0x10, ['W'] = 0x11, ['E'] = 0x12, ['R'] = 0x13, ['T'] = 0x14, ['Y'] = 0x15, ['U'] = 0x16, ['I'] = 0x17,
        ['O'] = 0x18, ['P'] = 0x19, ['A'] = 0x1E, ['S'] = 0x1F, ['D'] = 0x20, ['F'] = 0x21, ['G'] = 0x22, ['H'] = 0x23,
        ['J'] = 0x24, ['K'] = 0x25, ['L'] = 0x26, ['Z'] = 0x2C, ['X'] = 0x2D, ['C'] = 0x2E, ['V'] = 0x2F, ['B'] = 0x30,
        ['N'] = 0x31, ['M'] = 0x32,
        [0x70] = 0x3B, [0x71] = 0x3C, [0x72] = 0x3D, [0x73] = 0x3E, [0x74] = 0x3F, [0x75] = 0x40, [0x76] = 0x41,
        [0x77] = 0x42, [0x78] = 0x43, [0x79] = 0x44, [0x7A] = 0x57, [0x7B] = 0x58,
        [0xBA] = 0x27, [0xBB] = 0x0D, [0xBC] = 0x33, [0xBD] = 0x0C, [0xBE] = 0x34, [0xBF] = 0x35, [0xC0] = 0x29,
        [0xDB] = 0x1A, [0xDC] = 0x2B, [0xDD] = 0x1B, [0xDE] = 0x28 };
    return scan[vk & 0xFF];
}

static void key(uint32_t vk, int down) {
    mach_enter();
    if (down) fprintf(stderr, "[key] 0x%02X at %u ms, focus %08X\n", vk, hle_ticks_ms() - g_t0, hle_focus_window());
    hle_input_key(down, vk, scan_of(vk));
    mach_leave();
}

static void* script_event(void* arg) {
    const ev_t* e = (const ev_t*)arg;
    uint32_t at = (uint32_t)(e->t * 1000);
    while (hle_ticks_ms() - g_t0 < at) usleep(20000);
    if (e->file[0]) { shot(e->file); return NULL; }
    for (const char* c = e->text; *c; c++) {
        uint32_t vk = (uint32_t)(*c >= 'a' && *c <= 'z' ? *c - 32 : *c);
        key(vk, 1), usleep(120000), key(vk, 0), usleep(180000);
    }
    if (e->text[0]) return NULL;
    key(e->vk, 1);
    usleep(e->ms * 1000u);
    key(e->vk, 0);
    return NULL;
}

static void* watchdog(void* unused) {
    (void)unused;
    sleep(g_watchdog_s);
    fprintf(stderr, "\n[watchdog] %u s: in sub_%08X, last import %s, %u indirect calls\n", g_watchdog_s, g_cur_func,
            g_cur_import ? g_cur_import : "(none)", g_icall_count);
    hle_exit(4);
    return NULL;
}

static void start_thread(void* (*fn)(void*), void* arg) {
    pthread_t t;
    pthread_create(&t, NULL, fn, arg);
    pthread_detach(t);
}

static void absolute(const char* p, char* out) {
    char cwd[PATH_MAX];
    int n = p[0] == '/' ? snprintf(out, PATH_MAX, "%s", p)
                        : snprintf(out, PATH_MAX, "%s/%s", getcwd(cwd, sizeof cwd) ? cwd : ".", p);
    if (n < 0 || n >= PATH_MAX) out[0] = 0;           /* too long: no file */
}

/* --start: the Quick Configuration button to press. */
static int set_start(const char* name) {
    static const struct { const char* name; uint32_t id; } starts[] = {
        { "menu", 1240 }, { "new", 6006 }, { "multiplayer", 6007 }, { "restore", 6008 }, { "demo", 6009 },
        { "close", 1238 }, { "dialog", 0 } };
    for (unsigned k = 0; k < sizeof starts / sizeof *starts; k++)
        if (!strcmp(name, starts[k].name)) { g_start = starts[k].id; return 1; }
    return 0;
}

int main(int argc, char** argv) {
    const char *game = "game", *exe = NULL;
    int run = 0;
    setvbuf(stderr, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--mute")) hle_dsound_set_master(0.0f);
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--exe") && i + 1 < argc) exe = argv[++i];
        else if (!strcmp(argv[i], "--start") && i + 1 < argc && set_start(argv[i + 1])) i++;
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) g_save = argv[++i];
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) {
            char path[PATH_MAX];
            absolute(argv[++i], path);
            if (!(g_wav = fopen(path, "wb"))) fprintf(stderr, "cannot write %s\n", path);
        }
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--trace")) win32hle_trace = 1;
        else if (!strcmp(argv[i], "--windows")) g_log_windows = 1;
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_nev < MAX_EVENTS) {
            g_ev[g_nev].t = atof(argv[++i]);
            absolute(argv[++i], g_ev[g_nev++].file);
        } else if (!strcmp(argv[i], "--key") && i + 1 < argc && g_nev < MAX_EVENTS) {
            g_ev[g_nev].ms = 150;
            if (sscanf(argv[++i], "%i@%lf:%u", (int*)&g_ev[g_nev].vk, &g_ev[g_nev].t, &g_ev[g_nev].ms) >= 2) g_nev++;
        } else if (!strcmp(argv[i], "--type") && i + 1 < argc && g_nev < MAX_EVENTS) {
            if (sscanf(argv[++i], "%31[A-Za-z0-9]@%lf", g_ev[g_nev].text, &g_ev[g_nev].t) == 2) g_nev++;
        } else {
            printf("usage: hellbender [--run] [--game game] [--exe game/HELLBEND.EXE] [--headless] [--mute]\n"
                   "                  [--start menu|new|multiplayer|restore|demo|close|dialog] [--save NAME]\n"
                   "                  [--wav out.wav] [--watchdog S] [--shot S out.ppm] [--key VK@S[:MS]] [--type TEXT@S]\n"
                   "                  [--windows] [--trace]\n");
            return !strcmp(argv[i], "--help") || !strcmp(argv[i], "-h") ? 0 : 1;
        }
    }
    char game_full[PATH_MAX], exe_full[PATH_MAX], tried[PATH_MAX + 16];
    if (!realpath(game, game_full)) { fprintf(stderr, "no game folder at %s (README)\n", game); return 1; }
    if (!exe) {
        snprintf(tried, sizeof tried, "%s/HELLBEND.EXE", game_full);
        if (access(tried, R_OK)) snprintf(tried, sizeof tried, "%s/hellbend.exe", game_full);
        exe = tried;
    }
    if (!realpath(exe, exe_full)) { fprintf(stderr, "no %s (README)\n", exe); return 1; }
    hle_set_drive('C', game_full);

    signal(SIGPIPE, SIG_IGN);
    { void* f[1]; backtrace(f, 1); }                     /* loads libgcc now, not in the fault handler */
    {
        static uint8_t alt[1 << 16];
        stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt };
        sigaltstack(&ss, NULL);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_fault;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGFPE, &sa, NULL);
        sigaction(SIGILL, &sa, NULL);
    }

    g_hle_ini = hle_fn(win32hle_kernel32_ext, "GetPrivateProfileStringA");
    g_hle_ini_int = hle_fn(win32hle_kernel32_ext, "GetPrivateProfileIntA");
    g_hle_create = hle_fn(win32hle_user32, "CreateWindowExA");
    g_hle_show = hle_fn(win32hle_user32, "ShowWindow");
    g_hle_move = hle_fn(win32hle_user32, "MoveWindow");
    g_hle_setpos = hle_fn(win32hle_user32, "SetWindowPos");
    g_hle_clientrect = hle_fn(win32hle_user32, "GetClientRect");
    g_hle_invalidate = hle_fn(win32hle_user32, "InvalidateRect");
    g_hle_redraw = hle_fn(win32hle_user32, "RedrawWindow");
    g_hle_dialog = hle_fn(win32hle_user32, "DialogBoxParamA");
    g_hle_dialog_indirect = hle_fn(win32hle_user32, "CreateDialogIndirectParamA");
    g_hle_bitblt = hle_fn(win32hle_gdidc, "BitBlt");
    g_hle_stretchblt = hle_fn(win32hle_gdidc, "StretchBlt");
    g_hle_stretchdib = hle_fn(win32hle_gdi32, "StretchDIBits");
    g_hle_waveopen = hle_fn(win32hle_winmm, "waveOutOpen");
    g_hle_wavewrite = hle_fn(win32hle_winmm, "waveOutWrite");
    win32hle_register(g_shims);   /* first: the game's own answers win */
    recomp_host_init();
    printf("Hellbender recomp host (native Linux)\n  lifted functions in dispatch: %u\n", recomp_dispatch_count);

    pe_image img;
    if (recomp_pe_map(exe_full, &img) != 0 || img.base != IMAGE_BASE) {
        fprintf(stderr, "cannot map %s at 0x%08X\n", exe_full, IMAGE_BASE);
        return 1;
    }
    hle_module_add(GUEST_EXE, img.base, img.resource_rva, img.resource_size, 1);
    int unresolved = recomp_pe_bind(&img, hle_resolve_or_stub);
    printf("  mapped %s: 0x%08X-0x%08X, %d imports not implemented yet\n", exe_full, img.base, img.base + img.span, unresolved);
    /* The game's command line is its own, not the host's: MFC opens any word
     * of it that is not a flag as a saved game (docs/bringup.md, 8). */
    hle_set_command_line("\"" GUEST_EXE "\"");
    if (!run) {
        printf("\n(dry run: image mapped and bound; --run enters 0x%08X)\n", img.entry);
        return 0;
    }
    if (chdir(game_full) != 0) { fprintf(stderr, "cannot enter %s\n", game_full); return 1; }   /* .\system\hellbend.ini */

    hle_gdi_window_surface((uint8_t*)g_screen, SCREEN_W, SCREEN_H, SCREEN_W * 4, 32);
    hle_set_screen_size(SCREEN_W, SCREEN_H);
    hle_screen_confine(0);   /* the game flies by the keyboard or a joystick: the mouse is the desktop's */
    if (hle_screen_open("Hellbender", 0, g_headless) != 0) return 1;
    g_t0 = hle_ticks_ms();
    if (g_watchdog_s) start_thread(watchdog, NULL);
    for (int i = 0; i < g_nev; i++) start_thread(script_event, &g_ev[i]);
    printf("  entering 0x%08X\n\n", img.entry);
    fflush(stdout);
    uint32_t rc = hle_call_guest(img.entry, 0, NULL);
    printf("\nentry returned eax=%08X\n", rc);
    hle_exit((int)rc);
    return 0;
}
