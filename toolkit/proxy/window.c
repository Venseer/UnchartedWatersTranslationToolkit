/* The game's window: translated texts, any size, full screen.
 * The game draws a fixed picture (640x400) and copies changed parts of it to the screen with
 * IDirectDrawSurface::Blt. That one call is taken over: the parts are collected in g_fb and
 * drawn at the size of the window. Mouse positions are converted back for the game.
 * The game has only one thread, so nothing here needs locking. */
#include <ddraw.h>

/* ---- texts: pairs "original\0translation\0" from translation.dat ---- */

static const WCHAR *tr(const WCHAR *s)
{
    const WCHAR *p = g_str, *e = g_str + g_strlen;
    while (p < e) {
        const WCHAR *to = p + lstrlenW(p) + 1;
        if (!lstrcmpW(p, s)) return to;
        p = to + lstrlenW(to) + 1;
    }
    return s;
}

/* The game's own texts are Shift-JIS, whatever the system's code page is. */
static const WCHAR *tr932(const char *s, WCHAR *buf, int n)
{
    if (!s || !MultiByteToWideChar(932, 0, s, -1, buf, n)) buf[0] = 0;
    return tr(buf);
}

/* ---- state ---- */
enum { SHAPE_PIXEL, SHAPE_4_3, SHAPE_STRETCH };
enum { ID_SIZE = 50000, ID_FULL = 50010, ID_SHAPE = 50020, ID_WHOLE = 50030, ID_SMOOTH, ID_PAD };
#define SIZES 6
#define MAXW 1024
#define MAXH 768
#define MAXOUT 8192

static HWND g_main; static HMENU g_menu, g_popup; static WNDPROC o_proc;
static int g_w, g_h;                    /* size of the game's picture */
static int g_shape, g_whole, g_smooth = 1, g_full, g_startfull, g_cw, g_ch;
static BOOL g_away;     /* full screen: the pointer has been away from the top edge */
static BOOL g_inmenu; static LONG g_style; static WINDOWPLACEMENT g_place;
static RECT g_view;                     /* where the picture is, in client coordinates */
static DWORD *g_fb;                     /* MAXW * g_h pixels */
static DWORD *g_out; static HDC g_outdc; static HBITMAP g_outbm; static int g_ow, g_oh;
static unsigned short g_xi[MAXOUT], g_xf[MAXOUT], g_yi[MAXOUT], g_yf[MAXOUT];

static int setting(const char *k, int def) { char p[MAX_PATH]; path_for(p, "uwtl.ini"); return GetPrivateProfileIntA("window", k, def, p); }
static void set_setting(const char *k, int v)
{
    char p[MAX_PATH], b[16]; path_for(p, "uwtl.ini"); wsprintfA(b, "%d", v);
    WritePrivateProfileStringA("window", k, b, p);
}
static void save_settings(void)
{
    set_setting("width", g_cw); set_setting("height", g_ch); set_setting("fullscreen", g_full);
    set_setting("shape", g_shape); set_setting("whole", g_whole); set_setting("smooth", g_smooth);
}

/* ---- drawing ---- */

/* For each of `out` pixels: the source pixel and how much (0-256) of the next one to mix in.
 * Smooth keeps pixels sharp and mixes only where a source edge falls inside an output pixel. */
static void make_map(unsigned short *idx, unsigned short *mix, int out, int in)
{
    int o, scale = MulDiv(out, 256, in);
    for (o = 0; o < out; o++) {
        int pos = MulDiv(2 * o + 1, in << 15, out), a, f = 0;
        if (g_smooth) {
            pos -= 32768;
            if (pos < 0) pos = 0;
            f = (int)(pos & 65535) - 32768;
            f = scale > 256 ? 128 + MulDiv(f, scale, 65536) : (f + 32768) >> 8;
            f = f < 0 ? 0 : f > 256 ? 256 : f;
        }
        a = pos >> 16;
        if (a >= in - 1) { a = in - 1; f = 0; }
        idx[o] = (unsigned short)a; mix[o] = (unsigned short)f;
    }
}

static DWORD blend(DWORD p, DWORD q, DWORD f)
{
    DWORD g = 256 - f;
    return ((((p & 0xFF00FF) * g + (q & 0xFF00FF) * f) >> 8) & 0xFF00FF) | ((((p & 0xFF00) * g + (q & 0xFF00) * f) >> 8) & 0xFF00);
}

static void layout(void)
{
    RECT c; int w, h, W, H, dx = 0, dy = 0;
    if (!g_w || IsIconic(g_main)) return;
    GetClientRect(g_main, &c); W = c.right; H = c.bottom;
    if (g_full) {       /* place the picture on the whole screen, even while the menu is shown */
        MONITORINFO mi; POINT o = {0, 0}; mi.cbSize = sizeof mi;
        GetMonitorInfoA(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &mi); ClientToScreen(g_main, &o);
        dx = mi.rcMonitor.left - o.x; dy = mi.rcMonitor.top - o.y;
        W = mi.rcMonitor.right - mi.rcMonitor.left; H = mi.rcMonitor.bottom - mi.rcMonitor.top;
    }
    if (W < 1) W = 1;
    if (H < 1) H = 1;
    if (g_shape == SHAPE_STRETCH) { w = W; h = H; }
    else {
        int aw = g_shape == SHAPE_4_3 ? 4 : g_w, ah = g_shape == SHAPE_4_3 ? 3 : g_h;
        w = W; h = MulDiv(W, ah, aw);
        if (h > H) { h = H; w = MulDiv(H, aw, ah); }
        if (g_whole && h >= g_h) { h -= h % g_h; w = MulDiv(h, aw, ah); }
    }
    w = w < 1 ? 1 : w > MAXOUT ? MAXOUT : w; h = h < 1 ? 1 : h > MAXOUT ? MAXOUT : h;
    g_view.left = dx + (W - w) / 2; g_view.top = dy + (H - h) / 2;
    g_view.right = g_view.left + w; g_view.bottom = g_view.top + h;
    if (w != g_ow || h != g_oh || !g_out) {
        BITMAPINFO bi; void *bits; HBITMAP bm;
        memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        if (!g_outdc) g_outdc = CreateCompatibleDC(NULL);
        bm = CreateDIBSection(g_outdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (!bm) { logf_("no memory for a %dx%d picture", w, h); return; }
        SelectObject(g_outdc, bm);
        if (g_outbm) DeleteObject(g_outbm);
        g_outbm = bm; g_out = bits; g_ow = w; g_oh = h;
        logf_("picture is now %dx%d in a %dx%d window", w, h, (int)c.right, (int)c.bottom);
    }
    make_map(g_xi, g_xf, w, g_w); make_map(g_yi, g_yf, h, g_h);
}

static void scale_row(DWORD *d, const DWORD *s)
{
    int x;
    for (x = 0; x < g_ow; x++) {
        DWORD p = s[g_xi[x]], f = g_xf[x];
        d[x] = f ? blend(p, s[g_xi[x] + 1], f) : p;
    }
}

#ifdef DEV
static LONGLONG g_time; static int g_draws;
#endif

/* Draws rows y0 to y1 of the game's picture into the window. */
static void draw(int y0, int y1)
{
#ifdef DEV
    LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
#endif
    static DWORD line[2][MAXOUT]; int have[2] = {-1, -1}, o0, o1, y, x; HDC dc;
    if (!g_out || !g_fb || IsIconic(g_main)) return;
    o0 = MulDiv(y0 - 1, g_oh, g_h) - 2; o1 = MulDiv(y1 + 1, g_oh, g_h) + 2;
    if (o0 < 0) o0 = 0;
    if (o1 > g_oh) o1 = g_oh;
    GdiFlush();
    for (y = o0; y < o1; y++) {
        DWORD *d = g_out + y * g_ow; int a = g_yi[y], f = g_yf[y], k, n;
        if (y > o0 && a == g_yi[y - 1] && f == g_yf[y - 1]) { memcpy(d, d - g_ow, g_ow * 4); continue; }
        for (k = 0; k <= (f != 0); k++) {
            n = a + k;
            if (have[n & 1] != n) { scale_row(line[n & 1], g_fb + n * MAXW); have[n & 1] = n; }
        }
        if (!f) memcpy(d, line[a & 1], g_ow * 4);
        else { const DWORD *p = line[a & 1], *q = line[(a + 1) & 1]; for (x = 0; x < g_ow; x++) d[x] = p[x] == q[x] ? p[x] : blend(p[x], q[x], f); }
    }
    dc = GetDC(g_main);
    BitBlt(dc, g_view.left, g_view.top + o0, g_ow, o1 - o0, g_outdc, 0, o0, SRCCOPY);
    ReleaseDC(g_main, dc);
#ifdef DEV
    QueryPerformanceCounter(&t1); g_time += t1.QuadPart - t0.QuadPart; g_draws++;
#endif
}

static void draw_all(void)
{
    RECT c, r; HDC dc; HBRUSH b = GetStockObject(BLACK_BRUSH);
    if (!g_w) return;
    layout(); GetClientRect(g_main, &c); dc = GetDC(g_main);
    SetRect(&r, 0, 0, c.right, g_view.top); if (r.bottom > 0) FillRect(dc, &r, b);
    SetRect(&r, 0, g_view.bottom, c.right, c.bottom); if (r.bottom > r.top) FillRect(dc, &r, b);
    SetRect(&r, 0, 0, g_view.left, c.bottom); if (r.right > 0) FillRect(dc, &r, b);
    SetRect(&r, g_view.right, 0, c.right, c.bottom); if (r.right > r.left) FillRect(dc, &r, b);
    ReleaseDC(g_main, dc);
    draw(0, g_h);
}

/* ---- DirectDraw ---- */
static void *g_primary;
static HRESULT (WINAPI *o_Blt)(IDirectDrawSurface *, RECT *, IDirectDrawSurface *, RECT *, DWORD, DDBLTFX *);
static HRESULT (WINAPI *o_CreateSurface)(IDirectDraw2 *, DDSURFACEDESC *, IDirectDrawSurface **, IUnknown *);

static void hook_slot(void *slot, void *repl, void **orig)
{
    DWORD old; void **s = slot;
    if (*s == repl || !VirtualProtect(s, sizeof *s, PAGE_EXECUTE_READWRITE, &old)) return;
    *orig = *s; *s = repl; VirtualProtect(s, sizeof *s, old, &old);
}

static void set_full(BOOL on);

static DWORD widen(DWORD v, DWORD mask)
{
    int up = 0, bits = 0; if (!mask) return 0;
    while (!((mask >> up) & 1)) up++;
    while ((up + bits) < 32 && ((mask >> (up + bits)) & 1)) bits++;
    v = (v & mask) >> up;
    return bits >= 8 ? v >> (bits - 8) : (v << (8 - bits)) | (v >> (2 * bits > 8 ? 2 * bits - 8 : 0));
}

static HRESULT WINAPI my_Blt(IDirectDrawSurface *self, RECT *dr, IDirectDrawSurface *src, RECT *sr, DWORD fl, DDBLTFX *fx)
{
    DDSURFACEDESC sd; HRESULT hr; POINT o = {0, 0}; int x0, y0, x1, y1, x, y, sx, sy, bpp; static BOOL odd;
    if ((void *)self != g_primary || !g_w || !g_fb) return o_Blt(self, dr, src, sr, fl, fx);
    if (!src) return DD_OK;                 /* blackens a margin; draw_all does that */
    if (!dr || !sr) return o_Blt(self, dr, src, sr, fl, fx);
    ClientToScreen(g_main, &o); o.x += g_view.left; o.y += g_view.top;   /* what the game was told is its corner */
    memset(&sd, 0, sizeof sd); sd.dwSize = sizeof sd;
    hr = IDirectDrawSurface_Lock(src, NULL, &sd, DDLOCK_WAIT | DDLOCK_READONLY, NULL);
    if (FAILED(hr)) return hr;
    bpp = sd.ddpfPixelFormat.dwRGBBitCount;
    x0 = dr->left - o.x; y0 = dr->top - o.y; x1 = dr->right - o.x; y1 = dr->bottom - o.y;
    sx = sr->left - x0; sy = sr->top - y0;  /* from picture to surface coordinates */
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g_w) x1 = g_w;
    if (y1 > g_h) y1 = g_h;
    if (x1 + sx > (int)sd.dwWidth) x1 = sd.dwWidth - sx;
    if (y1 + sy > (int)sd.dwHeight) y1 = sd.dwHeight - sy;
    if (x0 + sx < 0) x0 = -sx;
    if (y0 + sy < 0) y0 = -sy;
    if (bpp == 32 || bpp == 16)
        for (y = y0; y < y1; y++) {
            const BYTE *s = (const BYTE *)sd.lpSurface + (y + sy) * sd.lPitch; DWORD *d = g_fb + y * MAXW;
            if (bpp == 32) { if (x1 > x0) memcpy(d + x0, (const DWORD *)s + x0 + sx, (x1 - x0) * 4); }
            else for (x = x0; x < x1; x++) {
                DWORD v = ((const WORD *)s)[x + sx];
                d[x] = widen(v, sd.ddpfPixelFormat.dwRBitMask) << 16 | widen(v, sd.ddpfPixelFormat.dwGBitMask) << 8 | widen(v, sd.ddpfPixelFormat.dwBBitMask);
            }
        }
    IDirectDrawSurface_Unlock(src, NULL);
    if (bpp != 32 && bpp != 16) {           /* 256 colour desktop: let the system stretch */
        if (!odd) { odd = TRUE; logf_("screen has %d bits per pixel, drawing without own scaler", bpp); }
        x0 = dr->left - o.x; x1 = dr->right - o.x; y0 = dr->top - o.y; y1 = dr->bottom - o.y;
        { RECT r; SetRect(&r, o.x + MulDiv(x0, g_ow, g_w), o.y + MulDiv(y0, g_oh, g_h), o.x + MulDiv(x1, g_ow, g_w), o.y + MulDiv(y1, g_oh, g_h));
          return o_Blt(self, &r, src, sr, fl, fx); }
    }
    if (g_startfull) { g_startfull = 0; set_full(TRUE); }
    if (y1 > y0 && x1 > x0) draw(y0, y1);
    return DD_OK;
}

static HRESULT WINAPI my_CreateSurface(IDirectDraw2 *self, DDSURFACEDESC *d, IDirectDrawSurface **out, IUnknown *u)
{
    HRESULT hr = o_CreateSurface(self, d, out, u);
    if (SUCCEEDED(hr) && d && (d->dwFlags & DDSD_CAPS) && (d->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) {
        g_primary = *out;
        hook_slot(&(*out)->lpVtbl->Blt, (void *)my_Blt, (void **)&o_Blt);
    }
    return hr;
}

static void hook_ddraw(IDirectDraw *dd)
{
    static const GUID iid2 = {0xB3A6F3E0, 0x2B43, 0x11CF, {0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56}};
    IDirectDraw2 *d2;
    if (!g_main || FAILED(IDirectDraw_QueryInterface(dd, &iid2, (void **)&d2))) return;
    hook_slot(&d2->lpVtbl->CreateSurface, (void *)my_CreateSurface, (void **)&o_CreateSurface);
    IDirectDraw2_Release(d2);
}

/* ---- window size ---- */
static void work_area(RECT *r)
{
    MONITORINFO mi; mi.cbSize = sizeof mi;
    GetMonitorInfoA(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &mi); *r = mi.rcWork;
}

static void frame_size(int *w, int *h)
{
    RECT a, c; GetWindowRect(g_main, &a); GetClientRect(g_main, &c);
    *w = a.right - a.left - c.right; *h = a.bottom - a.top - c.bottom;
}

/* Gives the window a client area of w x h, kept inside the screen. */
static void resize(int x, int y, int w, int h)
{
    int i, fw, fh; RECT a;
    work_area(&a);
    for (i = 0; i < 2; i++) {       /* twice: the menu may take more or fewer rows afterwards */
        int W, H;
        frame_size(&fw, &fh); W = w + fw; H = h + fh;
        if (W > a.right - a.left) W = a.right - a.left;
        if (H > a.bottom - a.top) H = a.bottom - a.top;
        if (x + W > a.right) x = a.right - W;
        if (y + H > a.bottom) y = a.bottom - H;
        if (x < a.left) x = a.left;
        if (y < a.top) y = a.top;
        SetWindowPos(g_main, NULL, x, y, W, H, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

static void size_for(int k, int *w, int *h) { *w = g_w * k; *h = g_shape == SHAPE_4_3 ? *w * 3 / 4 : g_h * k; }

static void set_full(BOOL on)
{
    if (!!on == g_full) return;
    if (on) {
        MONITORINFO mi; mi.cbSize = sizeof mi;
        g_place.length = sizeof g_place; GetWindowPlacement(g_main, &g_place);
        g_style = GetWindowLongA(g_main, GWL_STYLE);
        GetMonitorInfoA(MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST), &mi);
        g_full = 1; g_away = FALSE;
        SetMenu(g_main, NULL);
        SetWindowLongA(g_main, GWL_STYLE, (g_style & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZE)) | WS_POPUP);
        SetWindowPos(g_main, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongA(g_main, GWL_STYLE, g_style);
        SetMenu(g_main, g_menu);
        SetWindowPlacement(g_main, &g_place);
        SetWindowPos(g_main, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        g_full = 0;
    }
    draw_all(); save_settings();
}

static int g_padon;
static void update_popup(void)
{
    RECT a, c; int k, w, h, fw, fh;
    work_area(&a); frame_size(&fw, &fh); GetClientRect(g_main, &c);
    if (g_full) fw = fh = 0;
    for (k = 1; k <= SIZES; k++) {
        size_for(k, &w, &h);
        EnableMenuItem(g_popup, ID_SIZE + k, k == 1 || (w + fw <= a.right - a.left && h + fh <= a.bottom - a.top) ? MF_ENABLED : MF_GRAYED);
        CheckMenuItem(g_popup, ID_SIZE + k, !g_full && c.right == w && c.bottom == h ? MF_CHECKED : MF_UNCHECKED);
    }
    CheckMenuItem(g_popup, ID_FULL, g_full ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuRadioItem(g_popup, ID_SHAPE, ID_SHAPE + 2, ID_SHAPE + g_shape, MF_BYCOMMAND);
    CheckMenuItem(g_popup, ID_WHOLE, g_whole ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(g_popup, ID_SMOOTH, g_smooth ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(g_popup, ID_PAD, g_padon ? MF_CHECKED : MF_UNCHECKED);
}

static HMENU make_popup(void)
{
    WCHAR b[128]; int k; HMENU m = CreatePopupMenu();
    for (k = 1; k <= SIZES; k++) { wsprintfW(b, tr(L"Size x%d"), k); AppendMenuW(m, MF_STRING, ID_SIZE + k, b); }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    wsprintfW(b, L"%s\tAlt+Enter", tr(L"&Full screen")); AppendMenuW(m, MF_STRING, ID_FULL, b);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_SHAPE + SHAPE_PIXEL, tr(L"Square pixels (8:5)"));
    AppendMenuW(m, MF_STRING, ID_SHAPE + SHAPE_4_3, tr(L"Old monitor (4:3)"));
    AppendMenuW(m, MF_STRING, ID_SHAPE + SHAPE_STRETCH, tr(L"Stretch to the window"));
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_WHOLE, tr(L"Whole multiples only"));
    AppendMenuW(m, MF_STRING, ID_SMOOTH, tr(L"Smooth edges"));
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_PAD, tr(L"Use a controller"));
    return m;
}

static void pad_toggle(void);
static void command(int id)
{
    int w, h; RECT r;
    if (id > ID_SIZE && id <= ID_SIZE + SIZES) {
        set_full(FALSE);
        if (IsZoomed(g_main)) ShowWindow(g_main, SW_RESTORE);
        size_for(id - ID_SIZE, &w, &h); GetWindowRect(g_main, &r); resize(r.left, r.top, w, h);
    }
    else if (id == ID_FULL) set_full(!g_full);
    else if (id >= ID_SHAPE && id <= ID_SHAPE + 2) g_shape = id - ID_SHAPE;
    else if (id == ID_WHOLE) g_whole = !g_whole;
    else if (id == ID_SMOOTH) g_smooth = !g_smooth;
    else if (id == ID_PAD) { pad_toggle(); return; }
    draw_all(); save_settings();
}

/* window position -> position in the game's picture */
static LPARAM to_game(LPARAM l)
{
    int x = (short)LOWORD(l) - g_view.left, y = (short)HIWORD(l) - g_view.top;
    if (!g_w || !g_ow) return l;
    x = x < 0 ? 0 : x >= g_ow ? g_w - 1 : x * g_w / g_ow;
    y = y < 0 ? 0 : y >= g_oh ? g_h - 1 : y * g_h / g_oh;
    return MAKELPARAM(x, y);
}

#include "pad.c"

static LRESULT CALLBACK my_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    LRESULT r;
#ifdef DEV
    if (m == WM_ENTERMENULOOP || m == WM_EXITMENULOOP || m == WM_COMMAND || m == WM_SYSCOMMAND || m == WM_MENUSELECT) logf_("message %x %x %x", m, w, l);
#endif
    switch (m) {
    case WM_ERASEBKGND: if (g_w) return 1; break;
    case WM_PAINT: r = CallWindowProcA(o_proc, h, m, w, l); draw_all(); return r;
    case WM_SIZE:
        r = CallWindowProcA(o_proc, h, m, w, l);
        if (w != SIZE_MINIMIZED && g_w) {
            if (!g_full && w != SIZE_MAXIMIZED) { g_cw = LOWORD(l); g_ch = HIWORD(l); }
            draw_all();
        }
        return r;
    case WM_EXITSIZEMOVE: save_settings(); break;
    case WM_MOVE: if (g_full) return 0; break;      /* the game remembers its position */
    case WM_ENTERMENULOOP: g_inmenu = TRUE; break;
    case WM_EXITMENULOOP: g_inmenu = FALSE; menu_closed(); break;
    case WM_INITMENUPOPUP: if ((HMENU)w == g_popup) { update_popup(); return 0; } break;
    case WM_COMMAND: if (LOWORD(w) > ID_SIZE && LOWORD(w) <= ID_PAD) { command(LOWORD(w)); return 0; } break;
    case WM_SYSKEYDOWN:
        if (w == VK_RETURN) { if (!(l & 0x40000000)) set_full(!g_full); return 0; }
        break;
    case WM_SYSKEYUP: case WM_SYSCHAR: if (w == VK_RETURN) return 0; break;
    case WM_MOUSEMOVE:
        l = mouse_moved(l);
        if (g_full && !g_inmenu) {      /* the menu bar appears at the top edge */
            POINT p; RECT c; BOOL shown = GetMenu(h) != NULL;
            GetCursorPos(&p); GetWindowRect(h, &c);
            if (p.y > c.top + 1) g_away = TRUE;
            if (!shown && g_away && PtInRect(&c, p) && p.y <= c.top + 1) {
                SetMenu(h, g_menu);
#ifdef DEV
                logf_("menu bar shown, pointer at %d,%d", (int)p.x, (int)p.y);
#endif
            }
#ifdef DEV
            else if (!shown && !g_away) logf_("menu bar held back, pointer at %d,%d", (int)p.x, (int)p.y);
#endif
            else if (shown && p.y > c.top + 60) SetMenu(h, NULL);
        }
        /* fall through */
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK: case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        l = to_game(l); break;
    }
    return CallWindowProcA(o_proc, h, m, w, l);
}

/* ---- functions the game imports ---- */
static HMENU (WINAPI *o_GetMenu)(HWND);
static HWND (WINAPI *o_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
static LONG (WINAPI *o_SetWindowLongA)(HWND, int, LONG);
static BOOL (WINAPI *o_MoveWindow)(HWND, int, int, int, int, BOOL);
static BOOL (WINAPI *o_ClientToScreen)(HWND, POINT *);
static BOOL (WINAPI *o_AppendMenuA)(HMENU, UINT, UINT_PTR, LPCSTR);
static BOOL (WINAPI *o_InsertMenuA)(HMENU, UINT, UINT, UINT_PTR, LPCSTR);
static int (WINAPI *o_MessageBoxA)(HWND, LPCSTR, LPCSTR, UINT);
static HWND (WINAPI *o_CreateDialogParamA)(HINSTANCE, LPCSTR, HWND, DLGPROC, LPARAM);

static HWND WINAPI my_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD st, int x, int y, int w, int h, HWND par, HMENU mn, HINSTANCE in, LPVOID p)
{
    HWND wnd = o_CreateWindowExA(ex, cls, title, st, x, y, w, h, par, mn, in, p); WCHAR b[256]; int i;
    if (g_main || !wnd || par || !title || !GetMenu(wnd)) return wnd;
    g_main = wnd; g_menu = GetMenu(wnd);
    g_shape = setting("shape", SHAPE_PIXEL); if (g_shape < 0 || g_shape > 2) g_shape = 0;
    g_whole = !!setting("whole", 0); g_smooth = !!setting("smooth", 1); g_startfull = !!setting("fullscreen", 0);
    g_cw = setting("width", 0); g_ch = setting("height", 0);
    DefWindowProcW(wnd, WM_SETTEXT, 0, (LPARAM)tr932(title, b, 256));   /* W version: any letter works */
    /* The game finds its drive menus by position, so the first item is replaced, not added to. */
    g_popup = make_popup();
    ModifyMenuW(g_menu, 0, MF_BYPOSITION | MF_POPUP | MF_STRING, (UINT_PTR)g_popup, tr(L"&Screen"));
    for (i = 1; i < GetMenuItemCount(g_menu); i++) {
        MENUITEMINFOW mi; memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi; mi.fMask = MIIM_STRING;
        if (GetMenuStringW(g_menu, i, b, 256, MF_BYPOSITION)) { mi.dwTypeData = (WCHAR *)tr(b); SetMenuItemInfoW(g_menu, i, TRUE, &mi); }
    }
    o_proc = (WNDPROC)SetWindowLongA(wnd, GWL_WNDPROC, (LONG)my_proc);
    logf_("window taken over");
    pad_start();
    return wnd;
}

static LONG WINAPI my_SetWindowLongA(HWND h, int i, LONG v)
{
    if (h == g_main && h && i == GWL_STYLE) v |= WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX;
    return o_SetWindowLongA(h, i, v);
}

/* The game sizes its window for the plain picture. That tells how big the picture is. */
static BOOL WINAPI my_MoveWindow(HWND h, int x, int y, int w, int ht, BOOL rp)
{
    int fw, fh; RECT a;
    if (h != g_main || !h) return o_MoveWindow(h, x, y, w, ht, rp);
    if (!g_w) {
        frame_size(&fw, &fh); w -= fw; ht -= fh;
        if (w < 64 || ht < 64 || w > MAXW || ht > MAXH) { logf_("unexpected size %dx%d, not scaling", w, ht); return o_MoveWindow(h, x, y, w + fw, ht + fh, rp); }
        g_fb = VirtualAlloc(NULL, MAXW * MAXH * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_w = w; g_h = ht; logf_("the game's picture is %dx%d", w, ht);
        if (g_cw < 160 || g_ch < 100) {     /* first start: twice the size if the screen has room */
            work_area(&a); size_for(2, &g_cw, &g_ch);
            if (g_cw + fw > a.right - a.left || g_ch + fh > a.bottom - a.top) size_for(1, &g_cw, &g_ch);
        }
    }
    resize(x, y, g_cw, g_ch); layout();
    return TRUE;
}

/* Used to find the window's corner and to put the mouse pointer on a spot of the picture. */
static BOOL WINAPI my_ClientToScreen(HWND h, POINT *p)
{
    if (h == g_main && h && g_w && g_ow) {
        p->x = g_view.left + MulDiv(p->x, g_ow, g_w); p->y = g_view.top + MulDiv(p->y, g_oh, g_h);
    }
    return o_ClientToScreen(h, p);
}

static HMENU WINAPI my_GetMenu(HWND h) { return h == g_main && h ? g_menu : o_GetMenu(h); }
static BOOL WINAPI my_AppendMenuA(HMENU m, UINT f, UINT_PTR id, LPCSTR s) { WCHAR b[256]; return AppendMenuW(m, f, id, tr932(s, b, 256)); }
static BOOL WINAPI my_InsertMenuA(HMENU m, UINT pos, UINT f, UINT_PTR id, LPCSTR s) { WCHAR b[256]; return InsertMenuW(m, pos, f, id, tr932(s, b, 256)); }

static HHOOK g_cbt;
static LRESULT CALLBACK cbt(int code, WPARAM w, LPARAM l)
{
    if (code == HCBT_ACTIVATE) {        /* the system words its buttons in its own language */
        if (GetDlgItem((HWND)w, IDOK)) SetDlgItemTextW((HWND)w, IDOK, tr(L"OK"));
        if (GetDlgItem((HWND)w, IDCANCEL)) SetDlgItemTextW((HWND)w, IDCANCEL, tr(L"Cancel"));
    }
    return CallNextHookEx(g_cbt, code, w, l);
}

static int WINAPI my_MessageBoxA(HWND h, LPCSTR text, LPCSTR cap, UINT ty)
{
    WCHAR a[512], b[128]; const WCHAR *t = tr932(text, a, 512), *c = tr932(cap, b, 128); int r;
    if (ty & 0xF) g_cbt = SetWindowsHookExW(WH_CBT, cbt, NULL, GetCurrentThreadId());
    r = MessageBoxW(h, t, c, ty);
    if (g_cbt) { UnhookWindowsHookEx(g_cbt); g_cbt = NULL; }
    return r;
}

static BOOL CALLBACK tr_child(HWND h, LPARAM l)
{
    WCHAR b[256]; const WCHAR *t; (void)l;
    if (GetWindowTextW(h, b, 256) && (t = tr(b)) != b) {
        char cls[16]; SetWindowTextW(h, t);
        GetClassNameA(h, cls, sizeof cls);
        if (!lstrcmpiA(cls, "Static") && (GetWindowLongA(h, GWL_STYLE) & SS_TYPEMASK) == SS_LEFT) {   /* make room */
            HDC dc = GetDC(h); HGDIOBJ f = (HGDIOBJ)SendMessageA(h, WM_GETFONT, 0, 0), old = SelectObject(dc, f); SIZE z; RECT c;
            GetTextExtentPoint32W(dc, t, lstrlenW(t), &z); SelectObject(dc, old); ReleaseDC(h, dc); GetClientRect(h, &c);
            if (z.cx > c.right && z.cy < 2 * c.bottom) SetWindowPos(h, NULL, 0, 0, z.cx + 2, c.bottom, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    return TRUE;
}

static HWND WINAPI my_CreateDialogParamA(HINSTANCE in, LPCSTR id, HWND par, DLGPROC proc, LPARAM l)
{
    HWND h = o_CreateDialogParamA(in, id, par, proc, l);
    if (h) { tr_child(h, 0); EnumChildWindows(h, tr_child, 0); }
    return h;
}

static void hook_window(void)
{
    static const struct { const char *name; void *repl, **orig; } t[] = {
        {"CreateWindowExA", (void *)my_CreateWindowExA, (void **)&o_CreateWindowExA}, {"SetWindowLongA", (void *)my_SetWindowLongA, (void **)&o_SetWindowLongA},
        {"MoveWindow", (void *)my_MoveWindow, (void **)&o_MoveWindow}, {"ClientToScreen", (void *)my_ClientToScreen, (void **)&o_ClientToScreen},
        {"GetMenu", (void *)my_GetMenu, (void **)&o_GetMenu}, {"AppendMenuA", (void *)my_AppendMenuA, (void **)&o_AppendMenuA},
        {"InsertMenuA", (void *)my_InsertMenuA, (void **)&o_InsertMenuA}, {"MessageBoxA", (void *)my_MessageBoxA, (void **)&o_MessageBoxA},
        {"CreateDialogParamA", (void *)my_CreateDialogParamA, (void **)&o_CreateDialogParamA}};
    unsigned i;
    /* the main one last: without it the others leave everything as it is */
    for (i = sizeof t / sizeof *t; i--; )
        if (!(*t[i].orig = hook_import("USER32.dll", t[i].name, t[i].repl))) { logf_("%s not found, window stays as it is", t[i].name); return; }
}
