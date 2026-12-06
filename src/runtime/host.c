/*
 * Hellbender (Terminal Reality / Microsoft, 1996) - static recompilation host.
 *
 * A 32-bit host on pcrecomp's runtime/native32, as Fury3's (the same studio's
 * engine a year earlier). The game is one executable, HELLBEND.EXE, mapped at
 * its own base 0x00400000 and lifted whole; its imports (DirectDraw, WINMM,
 * GDI, USER, KERNEL and the rest) and Smacker's SMACKW32.DLL from the game
 * folder are called as themselves through the bridge.
 *
 * Bring-up stage: the game runs in its own windows (no presenter yet), and
 * the host logs what it does: windows, dialogs, message boxes, the CD check,
 * DirectDraw. docs/bringup.md has each wall and its fix.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "recomp_trace.h"

#define EXE_BASE 0x00400000u
#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static native32_module_t g_mods[] = { { "HELLBEND.EXE", EXE_BASE } };
static char g_game_dir[MAX_PATH];
static DWORD g_watchdog_s;
static int g_headless;
static DWORD g_t0;   /* when the game started, for the log */

/* Message boxes go to the log and answer the safe way: Cancel, No, Abort. */
static void shim_MessageBoxA(void) {
    UINT type = ARG(3);
    fprintf(stderr, "[messagebox] %s: %s (at %lu ms)\n", (char*)(uintptr_t)ARG(2), (char*)(uintptr_t)ARG(1),
            GetTickCount() - g_t0);
    switch (type & 0xF) {
    case MB_OKCANCEL: case MB_RETRYCANCEL: case MB_YESNOCANCEL: g_eax = IDCANCEL; break;
    case MB_YESNO: g_eax = IDNO; break;
    case MB_ABORTRETRYIGNORE: g_eax = IDABORT; break;
    default: g_eax = IDOK;
    }
    g_esp += 4 + 4 * 4;
}

/* ---- what the game does, in the log ----------------------------------------- */

static HWND g_wnd;   /* the game's frame */

static HWND WINAPI hb_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD st, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE hi, LPVOID p) {
    HWND r = CreateWindowExA(ex, cls, name, st, x, y, w, h, parent, menu, hi, p);
    if (!parent && name && !strcmp(name, "Hellbender")) g_wnd = r;
    printf("[window] \"%s\" class %s %dx%d style %08lX parent %p -> %p\n", name ? name : "",
           (uintptr_t)cls < 0x10000 ? "#atom" : cls, w, h, st, (void*)parent, (void*)r);
    return r;
}

/* On the headless desktop nothing activates the game, as for Fury3: a
 * top-level window's show posts the WM_ACTIVATEAPP and WM_ACTIVATE a user's
 * click would. */
static BOOL WINAPI hb_ShowWindow(HWND h, int cmd) {
    BOOL r;
    printf("[show] %p %d at %lu ms\n", (void*)h, cmd, GetTickCount() - g_t0);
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

/* The game's settings, in the log. --windowed answers [Graphics]
 * autoFullScreen with 0: a mission stays in the window. */
static int g_windowed;
static UINT WINAPI hb_GetPrivateProfileIntA(LPCSTR sec, LPCSTR key, INT def, LPCSTR file) {
    UINT r = GetPrivateProfileIntA(sec, key, def, file);
    if (g_windowed && key && !_stricmp(key, "autoFullScreen")) r = 0;
    printf("[ini] [%s] %s = %u\n", sec ? sec : "", key ? key : "", r);
    return r;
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
    if (g_shadow || !g_shots) return;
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

static DWORD WINAPI shot_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount(), stride = 640 * 3;
    for (int i = 0; i < g_shots; i++) {
        DWORD at = t0 + g_shot_s[i] * 1000, now = GetTickCount();
        uint8_t* out = (uint8_t*)calloc(stride, 480);
        if (at > now) Sleep(at - now);
        if (!out) continue;
        GdiFlush();
        /* ponytail: read without a lock; a torn frame is fine for a shot. */
        for (int y = 0; g_shadow_px && y < 480; y++)
            for (int x = 0; x < 640; x++) memcpy(out + (size_t)(479 - y) * stride + x * 3, g_shadow_px + (y * 640 + x) * 4, 3);
        write_bmp(g_shot_file[i], 640, 480, out, stride);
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

/* The game draws in WM_PAINT, after InvalidateRect; on --headless's private
 * desktop Windows makes no WM_PAINT, so there the paint is posted (Fury3's
 * wall too). */
static BOOL WINAPI hb_InvalidateRect(HWND h, const RECT* r, BOOL erase) {
    BOOL ok = InvalidateRect(h, r, erase);
    if (g_headless && h) PostMessageA(h, WM_PAINT, 0, 0);
    return ok;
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
/* Each blit to a window also lands in the --shot shadow, at the window's
 * place in its frame. */
#define SHADOW(call) do { if (g_shadow && WindowFromDC(d)) { POINT o = dc_origin(d); x += o.x, y += o.y; call; } } while (0)
static BOOL WINAPI hb_BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop) {
    BOOL r;
    blitlog("BitBlt", d, w, h, w, h);
    r = BitBlt(d, x, y, w, h, s, sx, sy, rop);
    if (s) SHADOW(BitBlt(g_shadow, x, y, w, h, s, sx, sy, rop));
    return r;
}
static BOOL WINAPI hb_StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop) {
    BOOL r;
    blitlog("StretchBlt", d, w, h, sw, sh);
    r = StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop);
    if (s) SHADOW(StretchBlt(g_shadow, x, y, w, h, s, sx, sy, sw, sh, rop));
    return r;
}
static int WINAPI hb_StretchDIBits(HDC d, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const void* bits,
                                   const BITMAPINFO* bi, UINT use, DWORD rop) {
    int r;
    blitlog("StretchDIBits", d, w, h, sw, sh);
    r = StretchDIBits(d, x, y, w, h, sx, sy, sw, sh, bits, bi, use, rop);
    /* DIB_PAL_COLORS indexes the DC's palette, which the shadow lacks */
    if (use == DIB_RGB_COLORS) SHADOW(StretchDIBits(g_shadow, x, y, w, h, sx, sy, sw, sh, bits, bi, use, rop));
    return r;
}
static int WINAPI hb_SetDIBitsToDevice(HDC d, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT start, UINT lines,
                                       const void* bits, const BITMAPINFO* bi, UINT use) {
    int r;
    blitlog("SetDIBitsToDevice", d, (int)w, (int)h, (int)w, (int)h);
    r = SetDIBitsToDevice(d, x, y, w, h, sx, sy, start, lines, bits, bi, use);
    if (use == DIB_RGB_COLORS) SHADOW(SetDIBitsToDevice(g_shadow, x, y, w, h, sx, sy, start, lines, bits, bi, use));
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
    native32_redirect("InvalidateRect", (void*)hb_InvalidateRect);
    native32_redirect("CreateDialogIndirectParamA", (void*)hb_CreateDialogIndirectParamA);
    native32_redirect("GetPrivateProfileIntA", (void*)hb_GetPrivateProfileIntA);
    native32_redirect("CreateDIBSection", (void*)hb_CreateDIBSection);
    if ((p_DirectDrawCreate = (void*)GetProcAddress(LoadLibraryA("ddraw.dll"), "DirectDrawCreate")))
        native32_redirect("DirectDrawCreate", (void*)hb_DirectDrawCreate);
    native32_redirect("DialogBoxParamA", (void*)hb_DialogBoxParamA);
    native32_redirect("GetVolumeInformationA", (void*)hb_GetVolumeInformationA);
    native32_redirect("GetDriveTypeA", (void*)hb_GetDriveTypeA);
}

/* ---- faults and the watchdog ---------------------------------------------- */

recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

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
    recomp_trace_flush();
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Where the game's first thread is when the watchdog fires (a thread blocked
 * in a native call, a modal loop or a wait, shows only here). */
static HANDLE g_main_thread;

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

static void main_thread_stack(void) {
    CONTEXT c = { 0 };
    HANDLE proc = GetCurrentProcess();
    if (!g_main_thread || SuspendThread(g_main_thread) == (DWORD)-1) return;
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (GetThreadContext(g_main_thread, &c)) {
        char dir[MAX_PATH], *slash;
        GetModuleFileNameA(NULL, dir, sizeof dir);   /* the .pdb beside the host */
        if ((slash = strrchr(dir, '\\'))) *slash = 0;
        SymInitialize(proc, dir, TRUE);
        fprintf(stderr, "  the game's first thread: eip=%08lX esp=%08lX\n", c.Eip, c.Esp);
        name_addr(proc, c.Eip);
        int n = 0;
        for (DWORD p = c.Esp; p < c.Esp + 0x8000 && n < 30; p += 4) {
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
    ResumeThread(g_main_thread);
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    main_thread_stack();
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X, last native call %s, %u indirect calls\n",
            g_watchdog_s, g_cur_func, g_cur_import, g_icall_count);
    native32_dump_icalls(8);
    recomp_trace_flush();
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

static int host_main(int argc, char** argv) {
    const char* game = "game";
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
    for (int i = 1; i < argc; i++) {
        int n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--mute")) ;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(argv[i], "--windowed")) g_windowed = 1;
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_shots < 32) {
            g_shot_s[g_shots] = strtoul(argv[++i], NULL, 0);
            strncpy(g_shot_file[g_shots++], argv[++i], MAX_PATH - 1);
        } else if (!strcmp(argv[i], "--key") && i + 1 < argc && strchr(argv[i + 1], '@') && g_ninput < 64) {
            g_input[g_ninput].vk = (WORD)strtoul(argv[++i], NULL, 0);
            g_input[g_ninput++].at = (DWORD)(atof(strchr(argv[i], '@') + 1) * 1000);
        }
        else {
            printf("usage: hellbender [--run] [--game DIR] [--headless] [--mute] [--watchdog S] [--native-trace]\n"
                   "       [--shot S FILE] [--key VK@S] [--windowed]\n");
            recomp_trace_help();
            return argv[i][1] == 'h' || argv[i][2] == 'h' ? 0 : 1;
        }
    }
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
    AddVectoredExceptionHandler(0, crash);
    printf("Hellbender recomp host\n  lifted functions in dispatch: %u\n", recomp_dispatch_count);
    SetDllDirectoryA(g_game_dir);   /* SMACKW32.DLL */
    if (native32_modules_map(g_game_dir, g_game_dir, g_mods, 1) != 1) {
        fprintf(stderr, "cannot map %s\\HELLBEND.EXE at 0x%08X\n", g_game_dir, EXE_BASE);
        return 1;
    }
    native32_shim_t shims[] = { { "MessageBoxA", shim_MessageBoxA } };
    int missing = native32_modules_bind(shims, 1);
    if (missing) fprintf(stderr, "warning: %d imports unresolved\n", missing);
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
    if (!native32_attach_imports(EXE_BASE)) return 1;
    printf("  entering 0x%08X\n\n", entry);
    g_t0 = GetTickCount();
    native32_call_guest(entry, 0, NULL);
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
