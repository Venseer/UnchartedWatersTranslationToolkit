/* Game controller: turns an XInput pad into the keys and mouse the games know.
 * XInput also covers Steam Input, which shows any controller to the game as an Xbox pad.
 * The pad is read from a window timer, so everything runs on the game's only thread and also
 * works while a menu or a dialog is open. What the buttons do is in uwtl.ini, [controller]. */

typedef struct { DWORD packet; WORD buttons; BYTE lt, rt; short lx, ly, rx, ry; } PADSTATE;

enum { P_UP, P_DOWN, P_LEFT, P_RIGHT, P_A, P_B, P_X, P_Y, P_LB, P_RB, P_LT, P_RT, P_BACK, P_START, P_LS, P_RS, P_COUNT };
enum { ACT_NONE, ACT_CLICK = 0x100, ACT_RCLICK, ACT_MENU, ACT_CONFIRM, ACT_CANCEL, ACT_NUMBER };     /* below 0x100: a virtual key */
#define PAD_TIMER 0x5557

static const struct { const char *name, *def; WORD mask; } g_btn[P_COUNT] = {
    {"up", "up", 1}, {"down", "down", 2}, {"left", "left", 4}, {"right", "right", 8},
    {"a", "confirm", 0x1000}, {"b", "cancel", 0x2000}, {"x", "click", 0x4000}, {"y", "y", 0x8000},
    {"lb", "number", 0x100}, {"rb", "n", 0x200}, {"lt", "rightclick", 0}, {"rt", "click", 0},
    {"back", "menu", 0x20}, {"start", "menu", 0x10}, {"ls", "none", 0x40}, {"rs", "click", 0x80}};
static const struct { const char *name; int act; } g_names[] = {
    {"none", ACT_NONE}, {"click", ACT_CLICK}, {"rightclick", ACT_RCLICK}, {"menu", ACT_MENU},
    {"confirm", ACT_CONFIRM}, {"cancel", ACT_CANCEL}, {"number", ACT_NUMBER}, {"enter", VK_RETURN}, {"esc", VK_ESCAPE},
    {"space", VK_SPACE}, {"tab", VK_TAB}, {"backspace", VK_BACK}, {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT}, {"right", VK_RIGHT}};
/* the left stick's eight directions, clockwise from up; the games know diagonals from the number pad */
static const BYTE g_dir8[8] = {VK_UP, VK_NUMPAD9, VK_RIGHT, VK_NUMPAD3, VK_DOWN, VK_NUMPAD1, VK_LEFT, VK_NUMPAD7};

static DWORD (WINAPI *g_xget)(DWORD, PADSTATE *);
static int g_padon, g_slot = -1, g_act[P_COUNT], g_speed, g_diag;
static BOOL g_pointing;                                 /* the pointer was used last, not the directions */
static int g_digit = -1;                                /* last digit entered with the number button, still changeable */
static struct held { int want, key; HWND to; DWORD next; } g_held[P_COUNT + 1];  /* the last one is the left stick */
static BOOL g_padmenu;                                  /* the pad opened the menu */
static BOOL g_ptr; static int g_px, g_py;               /* pointer moved by the pad, 1/256 pixels of the window */
static LPARAM g_real_at = -1;                           /* last position reported by the real mouse */
#ifdef DEV
static DWORD g_fake; static BOOL g_faking;
#endif

static int action(const char *s)
{
    unsigned i; char c = *s;
    for (i = 0; i < sizeof g_names / sizeof *g_names; i++) if (!lstrcmpiA(s, g_names[i].name)) return g_names[i].act;
    if (c && !s[1]) {
        if (c >= 'a' && c <= 'z') return c - 32;
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
    }
    if ((c == 'f' || c == 'F') && s[1] >= '1' && s[1] <= '9' && !s[2]) return VK_F1 + s[1] - '1';
    logf_("uwtl.ini: \"%s\" is not known, button unused", s);
    return ACT_NONE;
}

static void send_key(HWND to, int vk, BOOL down, BOOL again)
{
    LPARAM l = 1 | MapVirtualKeyA(vk, 0) << 16;
    if (vk >= VK_LEFT && vk <= VK_DOWN) l |= 0x1000000;
    if (!down) l |= 0xC0000000; else if (again) l |= 0x40000000;
    PostMessageA(to, down ? WM_KEYDOWN : WM_KEYUP, vk, l);
}

static LPARAM pointer(void) { return MAKELPARAM(g_px >> 8, g_py >> 8); }

static void send_mouse(UINT m)
{
    if (!g_ptr) {       /* start where the mouse is, or in the middle of the picture */
        g_px = (g_real_at != -1 ? (short)LOWORD(g_real_at) : (g_view.left + g_view.right) / 2) * 256;
        g_py = (g_real_at != -1 ? (short)HIWORD(g_real_at) : (g_view.top + g_view.bottom) / 2) * 256;
        g_ptr = TRUE;
        if (m != WM_MOUSEMOVE) send_mouse(WM_MOUSEMOVE);
    }
    SendMessageA(g_main, m, m == WM_LBUTTONDOWN ? MK_LBUTTON : m == WM_RBUTTONDOWN ? MK_RBUTTON : 0, pointer());
}

/* Called for each WM_MOUSEMOVE. The system also sends them when nothing moved; those must
 * not pull the pointer away from where the pad has put it. */
static LPARAM mouse_moved(LPARAM l)
{
    if (g_ptr && l == pointer()) return l;
    if (l == g_real_at && g_ptr) return pointer();
    g_real_at = l; g_ptr = FALSE;
    return l;
}

static void open_menu(void)
{
    if (g_inmenu) { send_key(g_main, VK_ESCAPE, TRUE, FALSE); send_key(g_main, VK_ESCAPE, TRUE, FALSE); return; }
    if (!GetMenu(g_main)) SetMenu(g_main, g_menu);
    g_padmenu = TRUE;
    PostMessageA(g_main, WM_SYSCOMMAND, SC_KEYMENU, 0);
    send_key(g_main, VK_DOWN, TRUE, FALSE);
}

/* Keys pressed one after the other: the emulated keyboard loses them if they come at once. */
static struct { HWND to; BYTE vk; BOOL down; } g_queue[64];
static unsigned g_qin, g_qout; static DWORD g_qnext;
static void tap(HWND to, int vk)
{
    int d;
    if (g_qin - g_qout > 62) return;
    for (d = 1; d >= 0; d--) { unsigned i = g_qin++ & 63; g_queue[i].to = to; g_queue[i].vk = (BYTE)vk; g_queue[i].down = d; }
}
static void run_queue(DWORD now)
{
    unsigned i = g_qout & 63;
    if (g_qin == g_qout || (int)(now - g_qnext) < 0) return;
    send_key(g_queue[i].to, g_queue[i].vk, g_queue[i].down, FALSE); g_qout++; g_qnext = now + 25;
}

/* While the number button is held: up and down change the digit, right goes to the next one, left deletes. */
static void number_key(HWND to, int vk)
{
    if (vk == VK_RIGHT) { g_digit = -1; return; }
    if (vk != VK_LEFT && vk != VK_UP && vk != VK_DOWN) return;
    if (vk == VK_LEFT || g_digit >= 0) tap(to, VK_BACK);
    if (vk == VK_LEFT) { g_digit = -1; return; }
    g_digit = g_digit < 0 ? (vk == VK_UP ? 1 : 9) : (g_digit + (vk == VK_UP ? 1 : 9)) % 10;
    tap(to, '0' + g_digit);
}

/* `key` is what button or stick number i should hold down now */
static void hold(int i, int key, HWND to, DWORD now, BOOL number)
{
    struct held *h = &g_held[i]; BOOL dirs = i <= P_RIGHT || i == P_COUNT;
    if (key != h->want) {
        h->want = key;
        if (h->key == ACT_CLICK) send_mouse(WM_LBUTTONUP);
        else if (h->key == ACT_RCLICK) send_mouse(WM_RBUTTONUP);
        else if (h->key && h->key < 0x100) send_key(h->to, h->key, FALSE, FALSE);
        if (dirs && key) {
            g_pointing = FALSE;
            if (number) { h->key = 0; number_key(to, key); return; }
        }
        if (key == ACT_CONFIRM) key = g_pointing ? ACT_CLICK : VK_RETURN;
        else if (key == ACT_CANCEL) key = g_pointing ? ACT_RCLICK : VK_ESCAPE;
        h->key = key; h->to = to; h->next = now + 400;
        if (g_inmenu || to != g_main) { if (key == ACT_CLICK) h->key = key = VK_RETURN; else if (key == ACT_RCLICK) h->key = key = VK_ESCAPE; }
        if (key == ACT_CLICK) send_mouse(WM_LBUTTONDOWN);
        else if (key == ACT_RCLICK) send_mouse(WM_RBUTTONDOWN);
        else if (key == ACT_MENU) open_menu();
        else if (key && key < 0x100) send_key(to, key, TRUE, FALSE);
    } else if (h->key && dirs && h->key < 0x100 && (int)(now - h->next) >= 0) {
        h->next = now + 60; send_key(h->to, h->key, TRUE, TRUE);     /* directions repeat, like on a keyboard */
    }
}

static BOOL read_pad(PADSTATE *s, DWORD now)
{
    static DWORD again; int i;
    memset(s, 0, sizeof *s);
#ifdef DEV
    if (g_faking) {
        s->buttons = (WORD)g_fake; s->lt = g_fake >> 24 & 1 ? 255 : 0; s->rt = g_fake >> 25 & 1 ? 255 : 0;
        s->lx = (g_fake >> 17 & 1) * 32000 - (g_fake >> 16 & 1) * 32000; s->ly = (g_fake >> 18 & 1) * 32000 - (g_fake >> 19 & 1) * 32000;
        s->rx = (g_fake >> 21 & 1) * 32000 - (g_fake >> 20 & 1) * 32000; s->ry = (g_fake >> 22 & 1) * 32000 - (g_fake >> 23 & 1) * 32000;
        return TRUE;
    }
#endif
    if (g_slot >= 0) {
        if (!g_xget(g_slot, s)) return TRUE;
        logf_("controller %d gone", g_slot); g_slot = -1; again = now + 1000; memset(s, 0, sizeof *s);
        return FALSE;
    }
    if ((int)(now - again) < 0) return FALSE;       /* asking for absent pads is slow, so not every time */
    again = now + 2000;
    for (i = 0; i < 4; i++) if (!g_xget(i, s)) { g_slot = i; logf_("controller %d found", i); return TRUE; }
    memset(s, 0, sizeof *s);
    return FALSE;
}

/* the direction 0-7 a stick points to, or -1; `was` keeps it steady at the borders */
static int stick_dir(int x, int y, int was)
{
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, high = ax > ay ? ax : ay, low = ax > ay ? ay : ax, diag;
    if (high < (was < 0 ? 16000 : 12000)) return -1;
    diag = g_diag && low * 100 > high * (was >= 0 && (was & 1) ? 50 : 62);
    if (diag) return x > 0 ? (y > 0 ? 1 : 3) : (y > 0 ? 7 : 5);
    if (was >= 0 && !(was & 1)) { if (was == 2 || was == 6) ax += ax / 5; else ay += ay / 5; }      /* no flicker between two */
    return ax > ay ? (x > 0 ? 2 : 6) : (y > 0 ? 0 : 4);
}

static int speed(int v, int dt)     /* stick position -> 1/256 pixels to move */
{
    int a = v < 0 ? -v : v;
    if (a < 6000) return 0;
    a = (a - 6000) >> 5; a = a * a / 700;           /* 0 to about 1000, slow near the middle */
    a = MulDiv(a * dt, g_ow * g_speed, 2 * 1000 * 100) * 256 / 1000;
    return v < 0 ? -a : a;
}

static BOOL is_down(const PADSTATE *s, int i)
{
    return i == P_LT ? s->lt > 100 : i == P_RT ? s->rt > 100 : (s->buttons & g_btn[i].mask) != 0;
}

static void CALLBACK pad_tick(HWND h, UINT m, UINT_PTR id, DWORD now)
{
    static DWORD last; static int dir = -1; PADSTATE s; HWND f, to; int i, dt; BOOL ours, on, number = FALSE; (void)h; (void)m; (void)id;
    now = GetTickCount(); dt = (int)(now - last); last = now;
    if (dt > 50) dt = 50;
    on = g_padon && read_pad(&s, now);
    f = GetForegroundWindow(); ours = f && GetWindowThreadProcessId(f, NULL) == GetCurrentThreadId();
#ifdef DEV
    if (g_faking && !ours) { f = GetLastActivePopup(g_main); ours = TRUE; }
#endif
    if (!on || !ours) { memset(&s, 0, sizeof s); f = g_main; }
    run_queue(now);
    to = g_main;
    if (f != g_main && !g_inmenu) { to = GetFocus(); if (!to) to = f; }     /* a dialog is open */
    for (i = 0; i < P_COUNT; i++) if (g_act[i] == ACT_NUMBER && is_down(&s, i)) number = TRUE;
    if (!number) g_digit = -1;
    for (i = 0; i < P_COUNT; i++) hold(i, is_down(&s, i) ? g_act[i] : 0, to, now, number);
    dir = stick_dir(s.lx, s.ly, dir);
    i = dir < 0 ? 0 : g_dir8[dir];
    if (dir > 0 && (dir & 1) && (g_inmenu || to != g_main)) i = 0;          /* no diagonals in menus */
    hold(P_COUNT, i, to, now, number);
    if (to == g_main && !g_inmenu && g_ow) {
        int x = speed(s.rx, dt), y = -speed(s.ry, dt);
        if (x || y) {
            if (!g_ptr) send_mouse(WM_MOUSEMOVE);
            g_px += x; g_py += y; g_pointing = TRUE;
            if (g_px < g_view.left * 256) g_px = g_view.left * 256;
            if (g_py < g_view.top * 256) g_py = g_view.top * 256;
            if (g_px > g_view.right * 256 - 256) g_px = g_view.right * 256 - 256;
            if (g_py > g_view.bottom * 256 - 256) g_py = g_view.bottom * 256 - 256;
            send_mouse(WM_MOUSEMOVE);
        }
    }
}

static void menu_closed(void)       /* the menu bar was shown for the pad only */
{
    if (g_padmenu && g_full) SetMenu(g_main, NULL);
    g_padmenu = FALSE;
}

/* Only the second game has a use for diagonals: sailing. */
static BOOL own_name_has_2(void)
{
    char p[MAX_PATH]; int i = GetModuleFileNameA(NULL, p, MAX_PATH);
    while (i > 0 && p[i] != '.') i--;
    return i > 0 && p[i - 1] == '2';
}

/* The game's own support for old joysticks would answer to the same pad. */
static UINT WINAPI no_joysticks(void) { return 0; }
static UINT WINAPI no_joystick(UINT id, void *info) { (void)id; (void)info; return 0xA7; }

static void pad_start(void)
{
    static const char *dll[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
    char p[MAX_PATH], b[32]; int i; HMODULE x = NULL;
    path_for(p, "uwtl.ini");
    g_padon = !!GetPrivateProfileIntA("controller", "on", 1, p);
    g_speed = GetPrivateProfileIntA("controller", "pointer_speed", 100, p);
    g_diag = GetPrivateProfileIntA("controller", "diagonals", own_name_has_2(), p) != 0;
    if (g_speed < 10 || g_speed > 500) g_speed = 100;
    for (i = 0; i < P_COUNT; i++) {
        GetPrivateProfileStringA("controller", g_btn[i].name, "", b, sizeof b, p);
        if (!*b) { lstrcpyA(b, g_btn[i].def); WritePrivateProfileStringA("controller", g_btn[i].name, b, p); }  /* so it can be found and changed */
        g_act[i] = action(b);
    }
    WritePrivateProfileStringA("controller", "on", g_padon ? "1" : "0", p);
    WritePrivateProfileStringA("controller", "diagonals", g_diag ? "1" : "0", p);
    wsprintfA(b, "%d", g_speed); WritePrivateProfileStringA("controller", "pointer_speed", b, p);
    for (i = 0; i < 3 && !x; i++) x = LoadLibraryA(dll[i]);
    g_xget = x ? (void *)GetProcAddress(x, "XInputGetState") : NULL;
    if (!g_xget) { logf_("no XInput, controllers cannot be used"); return; }
    hook_import("WINMM.dll", "joyGetNumDevs", (void *)no_joysticks);
    hook_import("WINMM.dll", "joyGetPos", (void *)no_joystick);
    SetTimer(g_main, PAD_TIMER, 15, pad_tick);
}

static void pad_toggle(void)
{
    char p[MAX_PATH]; path_for(p, "uwtl.ini"); g_padon = !g_padon;
    WritePrivateProfileStringA("controller", "on", g_padon ? "1" : "0", p);
}
