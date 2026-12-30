/* Proxy ddraw.dll: forwards to the system ddraw and works on the PC-98 floppy
 * images the game unpacks into its own memory. No CRT; the EXE is never touched.
 * Dump mode:  active when a file "uwtl_dump.on" sits beside the EXE.
 * Patch mode: active when "translation.dat" does (written by `uwtl build`). A disk is
 * changed only if its hash matches the original the translation was made for.
 * Timing: the game unpacks its disks, then draws its font with GDI, then boots the
 * emulated PC-98. All work happens once, on the game's own thread, at the first font call.
 * Built with -DDEV it can also press keys and take pictures of its own window. */
#define _ACRTIMP
#include <windows.h>

#define D88_MIN 0x10000u
#define D88_MAX 0x180000u  /* a standard 1.2MB 2HD image is 0x138FB0: 0x2B0 + 1232 * (16+1024) */
#define MAX_IMG   32

static char g_dir[MAX_PATH];
static HANDLE g_log = INVALID_HANDLE_VALUE;
static HMODULE g_real;
static DWORD g_t0;

void *memcpy(void *d, const void *s, size_t n) { char *a = d; const char *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, size_t n) { volatile char *a = d; while (n--) *a++ = (char)c; return d; }

static void path_for(char *out, const char *name) { wsprintfA(out, "%s%s", g_dir, name); }

static void logf_(const char *fmt, ...)
{
    char b[1024]; DWORD w; int n; va_list ap;
    if (g_log == INVALID_HANDLE_VALUE) return;
    n = wsprintfA(b, "[%6u ms] ", GetTickCount() - g_t0);
    va_start(ap, fmt); n += wvsprintfA(b + n, fmt, ap); va_end(ap);
    b[n++] = '\r'; b[n++] = '\n';
    WriteFile(g_log, b, n, &w, NULL);
}

static DWORD fnv(const BYTE *p, DWORD n) { DWORD h = 2166136261u; while (n--) h = (h ^ *p++) * 16777619u; return h; }

static BYTE *g_buf;      /* D88_MAX bytes: private copy of the image being looked at */

/* Returns the image size if p looks like a D88 header, else 0. avail = readable bytes. */
static DWORD d88_at(const BYTE *p, SIZE_T avail)
{
    DWORD sz = *(const DWORD *)(p + 0x1C), t0 = *(const DWORD *)(p + 0x20); const BYTE *s;
    if ((t0 != 0x2B0 && t0 != 0x2A0) || sz < D88_MIN || sz > D88_MAX || sz > avail) return 0;
    if (p[0x1B] != 0x00 && p[0x1B] != 0x10 && p[0x1B] != 0x20) return 0;
    s = p + t0;                              /* first sector header: C H R N, sector count */
    if (s[0] || s[1] || s[3] > 3 || !s[4] || s[4] > 40 || s[5]) return 0;
    return sz;
}

static void dump_image(BYTE *p, DWORD size)
{
    static int n; char name[64], path[MAX_PATH]; HANDLE f; DWORD w;
    wsprintfA(name, "uwtl_disk%d.d88", n); path_for(path, name);
    f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { logf_("cannot write %s", path); return; }
    if (WriteFile(f, g_buf, size, &w, NULL) && w == size) logf_("saved %s from %p, %u bytes, hash %08x", name, p, size, fnv(g_buf, size));
    CloseHandle(f); n++;
}

static void (*g_found)(BYTE *, DWORD);

/* Memory that may belong to other threads is only ever read and written through Read/WriteProcessMemory, which fail instead of faulting. */
#define CHUNK 0x40000u
#define HEAD  0x2C0u     /* bytes d88_at needs */

static BOOL peek(const BYTE *p, void *to, SIZE_T n)
{
    SIZE_T got;
    return ReadProcessMemory(GetCurrentProcess(), p, to, n, &got) && got == n;
}

static void scan(void)
{
    static BYTE *win; BYTE *a = (BYTE *)0x10000; MEMORY_BASIC_INFORMATION m;
    if (!win) win = VirtualAlloc(NULL, CHUNK + HEAD, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_buf) g_buf = VirtualAlloc(NULL, D88_MAX, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!win || !g_buf) return;
    while (VirtualQuery(a, &m, sizeof m) == sizeof m) {
        BYTE *b = m.BaseAddress, *e = b + m.RegionSize, *c;
        if (e <= b) break;
        if (m.State == MEM_COMMIT && m.Type == MEM_PRIVATE && m.RegionSize >= D88_MIN && b != win && b != g_buf &&
            (m.Protect == PAGE_READWRITE || m.Protect == PAGE_EXECUTE_READWRITE)) {
            for (c = b; c < e; c += CHUNK) {
                SIZE_T n = (SIZE_T)(e - c) < CHUNK + HEAD ? (SIZE_T)(e - c) : CHUNK + HEAD, i;
                if (n < HEAD || !peek(c, win, n)) break;
                for (i = 0; i + HEAD <= n && i < CHUNK; i += 4) {
                    DWORD size = d88_at(win + i, e - c - i);
                    if (size && peek(c + i, g_buf, size)) g_found(c + i, size);
                }
            }
        }
        a = e;
    }
}

/* translation.dat, all little-endian:
 *   "UWTLPAT3", u32 fnv of everything after this field, u32 disk count, then per disk:
 *   u32 image size, u32 image fnv, u32 patch count, patches of u32 offset, u32 length, bytes
 * then u32 glyph count and 20-byte glyphs: u8 character code, u8 base character, u8 rows to
 * blank from the top, u8 flags (1 = turn the base upside down), 16 rows of pixels to add,
 * then u32 length in characters and the window's texts, see window.c */
typedef struct { BYTE code, base, clear, flags, rows[16]; } Glyph;
static Glyph *g_glyphs; static DWORD g_nglyphs;
static BYTE *g_pat;
static const WCHAR *g_str; static DWORD g_strlen;   /* the window's texts */

static BOOL load_patch(void)
{
    char p[MAX_PATH]; HANDLE f; DWORD n, got, pos, d, k, disks; BYTE *b;
    path_for(p, "translation.dat");
    f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    n = GetFileSize(f, NULL);
    b = n >= 16 && n < 0x4000000 ? VirtualAlloc(NULL, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) : NULL;
    if (!b || !ReadFile(f, b, n, &got, NULL) || got != n) { CloseHandle(f); logf_("translation.dat: cannot read"); return FALSE; }
    CloseHandle(f);
    if (*(DWORD *)b != 0x4C545755 || *(DWORD *)(b + 4) != 0x33544150 || *(DWORD *)(b + 8) != fnv(b + 12, n - 12)) {
        logf_("translation.dat: damaged or wrong version, ignored"); return FALSE;
    }
    /* check every length up front so that applying cannot fail half way */
    disks = *(DWORD *)(b + 12); pos = 16;
    for (d = 0; d < disks; d++) {
        DWORD size, cnt;
        if (n - pos < 12) goto bad;
        size = *(DWORD *)(b + pos); cnt = *(DWORD *)(b + pos + 8); pos += 12;
        for (k = 0; k < cnt; k++) {
            DWORD off, len;
            if (n - pos < 8) goto bad;
            off = *(DWORD *)(b + pos); len = *(DWORD *)(b + pos + 4); pos += 8;
            if (len > n - pos || off > size || len > size - off) goto bad;
            pos += len;
        }
    }
    if (n - pos < 4 || (n - pos - 4) / sizeof(Glyph) < (k = *(DWORD *)(b + pos))) goto bad;
    d = pos + 4 + k * sizeof(Glyph);
    if (n - d < 4 || (n - d - 4) % 2 || (n - d - 4) / 2 != *(DWORD *)(b + d)) goto bad;
    if (*(DWORD *)(b + d) && *(WCHAR *)(b + n - 2)) goto bad;      /* must end a string */
    g_nglyphs = k; g_glyphs = (Glyph *)(b + pos + 4);
    g_strlen = *(DWORD *)(b + d); g_str = (WCHAR *)(b + d + 4);
    g_pat = b;
    logf_("translation.dat loaded, %u disk(s), %u glyph(s)", disks, g_nglyphs);
    return TRUE;
bad:
    logf_("translation.dat: bad structure, ignored");
    return FALSE;
}

/* g_buf holds the current contents of the image at img */
static BOOL try_patch(BYTE *img, DWORD size)
{
    BYTE *b = g_pat; DWORD disks = *(DWORD *)(b + 12), pos = 16, d, k, h = 0; BOOL hashed = FALSE, ok = TRUE;
    for (d = 0; d < disks; d++) {
        DWORD sz = *(DWORD *)(b + pos), want = *(DWORD *)(b + pos + 4), cnt = *(DWORD *)(b + pos + 8); BOOL hit;
        pos += 12;
        if (sz == size && !hashed) { h = fnv(g_buf, size); hashed = TRUE; }
        hit = sz == size && h == want;
        for (k = 0; k < cnt; k++) {
            DWORD off = *(DWORD *)(b + pos), len = *(DWORD *)(b + pos + 4); pos += 8;
            if (hit) { SIZE_T w; ok &= WriteProcessMemory(GetCurrentProcess(), img + off, b + pos, len, &w) && w == len; }
            pos += len;
        }
        if (hit) { logf_("patched disk %u at %p, %u change(s)%s", d, img, cnt, ok ? "" : ", SOME FAILED"); return TRUE; }
    }
    return FALSE;
}

static void patch_image(BYTE *p, DWORD size)
{
    if (!try_patch(p, size)) logf_("disk at %p unchanged, hash %08x not in translation", p, fnv(g_buf, size));
}

/* Replaces one imported function of the EXE. Returns the original, or NULL. */
static void *hook_import(const char *dll, const char *name, void *repl)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *d = (void *)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    void *target = (void *)GetProcAddress(GetModuleHandleA(dll), name);
    for (; target && d->Name; d++) {
        void **t = (void **)(base + d->FirstThunk);
        if (lstrcmpiA((char *)base + d->Name, dll)) continue;
        for (; *t; t++)
            if (*t == target) {
                DWORD old;
                if (!VirtualProtect(t, sizeof *t, PAGE_READWRITE, &old)) return NULL;
                *t = repl;
                VirtualProtect(t, sizeof *t, old, &old);
                return target;
            }
    }
    return NULL;
}

static HFONT (WINAPI *o_CreateFontA)(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPCSTR);
static BOOL (WINAPI *o_TextOutA)(HDC, int, int, LPCSTR, int);

static HFONT WINAPI my_CreateFontA(int h, int w, int e, int o, int wt, DWORD i, DWORD u, DWORD s, DWORD cs, DWORD op, DWORD cp, DWORD q, DWORD pf, LPCSTR face)
{
    static BOOL done;
    if (!done) { done = TRUE; scan(); logf_("disks handled"); }
    return o_CreateFontA(h, w, e, o, wt, i, u, s, cs, op, cp, q, pf, face);
}

/* The half-width font is drawn as one long row of 8x16 cells holding all single-byte
 * characters. Redraw the cells of codes the translation uses for its own letters. */
static BOOL WINAPI my_TextOutA(HDC dc, int x, int y, LPCSTR t, int n)
{
    BOOL ret = o_TextOutA(dc, x, y, t, n); int i, c, r; DWORD g; COLORREF fg, bg;
    if (n < 100 || (BYTE)t[0] >= 0x80) return ret;
    fg = GetTextColor(dc); bg = GetBkColor(dc);
    for (g = 0; g < g_nglyphs; g++) {
        const Glyph *k = &g_glyphs[g]; BYTE cell[16];
        for (i = 0; i < n && (BYTE)t[i] != k->code; i++) ;
        if (i == n) { logf_("glyph %02x: no such cell", k->code); continue; }
        o_TextOutA(dc, x + i * 8, y, (LPCSTR)&k->base, 1);
        for (r = 0; r < 16; r++)
            for (cell[r] = 0, c = 0; c < 8; c++)
                if (GetPixel(dc, x + i * 8 + c, y + r) != bg) cell[r] |= 0x80 >> c;
        for (r = 0; r < 16; r++) {
            BYTE row = r < k->clear ? 0 : cell[r];
            if (k->flags & 1) for (row = 0, c = 0; c < 8; c++) if (cell[15 - r] & (1 << c)) row |= 0x80 >> c;
            row |= k->rows[r];
            for (c = 0; c < 8; c++) SetPixelV(dc, x + i * 8 + c, y + r, row & (0x80 >> c) ? fg : bg);
        }
    }
    logf_("half-width font row: %d characters, %u redrawn", n, g_nglyphs);
    return ret;
}

#include "window.c"

#ifdef DEV
static HWND g_wnd;
static BOOL CALLBACK find_wnd(HWND w, LPARAM l)
{
    DWORD pid; RECT r; (void)l;
    GetWindowThreadProcessId(w, &pid); GetClientRect(w, &r);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w) && r.right >= 320) { g_wnd = w; return FALSE; }
    return TRUE;
}

static void shot(const char *name, HWND g_wnd, BOOL whole)
{
    RECT r; HDC dc, m; HBITMAP bm; void *bits; BITMAPINFO bi; BITMAPFILEHEADER fh; HANDLE f; DWORD w, sz; char p[MAX_PATH];
    if (whole) { GetWindowRect(g_wnd, &r); r.right -= r.left; r.bottom -= r.top; dc = GetWindowDC(g_wnd); }
    else { GetClientRect(g_wnd, &r); dc = GetDC(g_wnd); }
    m = CreateCompatibleDC(dc);
    memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = r.right;
    bi.bmiHeader.biHeight = r.bottom; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    bm = CreateDIBSection(m, &bi, DIB_RGB_COLORS, &bits, NULL, 0); SelectObject(m, bm);
    BitBlt(m, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY); GdiFlush();
    sz = r.right * r.bottom * 4; memset(&fh, 0, sizeof fh); fh.bfType = 0x4D42; fh.bfOffBits = 54; fh.bfSize = 54 + sz;
    path_for(p, name); f = CreateFileA(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    WriteFile(f, &fh, 14, &w, NULL); WriteFile(f, &bi, 40, &w, NULL); WriteFile(f, bits, sz, &w, NULL); CloseHandle(f);
    DeleteDC(m); DeleteObject(bm); ReleaseDC(g_wnd, dc); logf_("shot %s %dx%d", name, r.right, r.bottom);
}

static void list_menu(HMENU m, int depth)
{
    int i, n = GetMenuItemCount(m);
    for (i = 0; i < n; i++) {
        char t[128]; HMENU sub = GetSubMenu(m, i);
        GetMenuStringA(m, i, t, sizeof t, MF_BYPOSITION);
        logf_("menu %d.%d id %d %s", depth, i, GetMenuItemID(m, i), t);
        if (sub) list_menu(sub, depth + 1);
    }
}

/* uwtl_dev.txt, one command per line: l (list window menu) | m ID (choose menu item) | w MS | k HEXVK | c X Y (click) | r X Y (right click) | s FILE | h HEXVK MS (hold) | g HEX (controller) | q
   Afterwards the same commands are taken from uwtl_cmd.txt whenever it appears; the file is deleted when read. */
static DWORD WINAPI dev_thread(void *arg)
{
    static char b[8192]; char p[MAX_PATH]; HANDLE f; DWORD n = 0; char *q = b; (void)arg;
    path_for(p, "uwtl_dev.txt"); f = CreateFileA(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    while (!g_wnd) { EnumWindows(find_wnd, 0); Sleep(50); }
    path_for(p, "uwtl_cmd.txt");
next:
    ReadFile(f, b, sizeof b - 1, &n, NULL); CloseHandle(f); b[n] = 0; q = b; DeleteFileA(p);
    while (*q) {
        char cmd = *q++, arg1[64]; int a[2] = {0, 0}, i = 0, k = 0;
        while (*q == ' ') q++;
        while (*q && *q != '\n') {
            char c = *q++; if (i < 63) arg1[i++] = c;
            if (c == ' ') k = 1;
            else if (k < 2) a[k] = cmd == 'k' || (cmd == 'h' && !k) || cmd == 'g' ? a[k] * 16 + (c <= '9' ? c - '0' : (c | 32) - 'a' + 10) : a[k] * 10 + c - '0';
        }
        arg1[i] = 0; if (*q) q++;
        if (cmd == 'w') Sleep(a[0]);
        else if (cmd == 'l') {
            WCHAR t[128]; LARGE_INTEGER q; list_menu(g_menu, 0); QueryPerformanceFrequency(&q);
            DefWindowProcW(g_wnd, WM_GETTEXT, 128, (LPARAM)t);
            logf_("title %ls, %d draws, %d us each", t, g_draws, g_draws ? MulDiv((int)g_time, 1000000 / g_draws, (int)q.QuadPart) : 0); g_draws = 0; g_time = 0;
        }
        else if (cmd == 'm') PostMessageA(g_wnd, WM_COMMAND, a[0], 0);
        else if (cmd == 'k') { UINT sc = MapVirtualKeyA(a[0], 0); PostMessageA(g_wnd, WM_KEYDOWN, a[0], 1 | sc << 16); Sleep(80); PostMessageA(g_wnd, WM_KEYUP, a[0], 0xC0000001 | sc << 16); Sleep(80); }
        else if (cmd == 'h') { UINT sc = MapVirtualKeyA(a[0], 0); PostMessageA(g_wnd, WM_KEYDOWN, a[0], 1 | sc << 16); Sleep(a[1]); PostMessageA(g_wnd, WM_KEYUP, a[0], 0xC0000001 | sc << 16); Sleep(80); }
        else if (cmd == 'c' || cmd == 'r') { LPARAM l = MAKELPARAM(a[0], a[1]); BOOL L = cmd == 'c'; PostMessageA(g_wnd, WM_MOUSEMOVE, 0, l); Sleep(80);
            PostMessageA(g_wnd, L ? WM_LBUTTONDOWN : WM_RBUTTONDOWN, L ? 1 : 2, l); Sleep(80); PostMessageA(g_wnd, L ? WM_LBUTTONUP : WM_RBUTTONUP, 0, l); Sleep(80); }
        else if (cmd == 'g') { g_fake = a[0]; g_faking = TRUE; Sleep(60); }     /* controller state: XInput buttons | sticks and triggers from bit 16 */
        else if (cmd == 's') shot(arg1, g_wnd, FALSE);
        else if (cmd == 'f') shot(arg1, g_wnd, TRUE);                       /* with the menu bar */
        else if (cmd == 'p') { HWND d = GetLastActivePopup(g_wnd); shot(arg1, d, TRUE); }   /* an open dialog */
        else if (cmd == 'z') SetWindowPos(g_wnd, NULL, 0, 0, a[0], a[1], SWP_NOMOVE | SWP_NOZORDER);
        else if (cmd == 'x') PostMessageA(GetLastActivePopup(g_wnd), WM_COMMAND, a[0], 0);
        else if (cmd == 'd') {      /* the program's unpacked code, to study it */
            BYTE *m = (BYTE *)GetModuleHandleA(NULL); MEMORY_BASIC_INFORMATION mi; DWORD w, o = 0; HANDLE o_;
            IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(m + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
            path_for(p, arg1); o_ = CreateFileA(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
            while (o < nt->OptionalHeader.SizeOfImage && VirtualQuery(m + o, &mi, sizeof mi)) {
                SetFilePointer(o_, o, NULL, FILE_BEGIN); WriteFile(o_, m + o, mi.RegionSize, &w, NULL); o += mi.RegionSize;
            }
            CloseHandle(o_); path_for(p, "uwtl_cmd.txt"); logf_("dumped %u bytes at %p", o, m);
        }
        else if (cmd == 'q') { logf_("dev quit"); ExitProcess(0); }
    }
    while ((f = CreateFileA(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL)) == INVALID_HANDLE_VALUE) Sleep(100);
    n = 0; goto next;
}
#endif

static FARPROC real(const char *name)
{
    if (!g_real) {
        char p[MAX_PATH]; UINT n = GetSystemDirectoryA(p, MAX_PATH - 12);
        lstrcpyA(p + n, "\\ddraw.dll");
        g_real = LoadLibraryA(p);
        logf_("system ddraw %s -> %p", p, g_real);
    }
    return g_real ? GetProcAddress(g_real, name) : NULL;
}

HRESULT WINAPI DirectDrawCreate(GUID *g, IDirectDraw **dd, IUnknown *o)
{
    HRESULT (WINAPI *f)(GUID *, IDirectDraw **, IUnknown *) = (void *)real("DirectDrawCreate"); HRESULT hr;
    logf_("DirectDrawCreate from %p", __builtin_return_address(0));
    hr = f ? f(g, dd, o) : E_FAIL;
    if (SUCCEEDED(hr)) hook_ddraw(*dd);
    return hr;
}

HRESULT WINAPI DirectDrawCreateEx(GUID *g, void **dd, REFIID iid, IUnknown *o)
{
    HRESULT (WINAPI *f)(GUID *, void **, const IID *, IUnknown *) = (void *)real("DirectDrawCreateEx");
    return f ? f(g, dd, iid, o) : E_FAIL;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, void *res)
{
    (void)res;
    if (why == DLL_PROCESS_ATTACH) {
        char p[MAX_PATH]; int i;
        DisableThreadLibraryCalls(inst);
        g_t0 = GetTickCount();
        GetModuleFileNameA(NULL, g_dir, MAX_PATH);
        for (i = lstrlenA(g_dir); i > 0 && g_dir[i - 1] != '\\'; i--) ;
        g_dir[i] = 0;
        path_for(p, "uwtl.log");
        g_log = CreateFileA(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
        logf_("proxy loaded in %s", g_dir);
        path_for(p, "uwtl_dump.on");
        if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { logf_("dump mode"); g_found = dump_image; }
        else if (load_patch()) g_found = patch_image;
        if (g_found) {
            o_TextOutA = hook_import("GDI32.dll", "TextOutA", (void *)my_TextOutA);
            o_CreateFontA = hook_import("GDI32.dll", "CreateFontA", (void *)my_CreateFontA);
            if (!o_TextOutA || !o_CreateFontA) logf_("font functions not found, nothing will be changed");
        }
        hook_window();
#ifdef DEV
        CloseHandle(CreateThread(NULL, 0, dev_thread, NULL, 0, NULL));
#endif
    }
    return TRUE;
}
