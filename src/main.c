#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "webview.h"
#include "history.h"
#include "home_ui.h"

#define TAB_BAR_H         36
#define ADDR_BAR_H        48
#define TOP_BAR_H         (TAB_BAR_H + ADDR_BAR_H)
#define MAX_TABS          16
#define HIBERNATE_MS      15000

#define IDC_URL_EDIT      102
#define TIMER_RAM         1
#define TIMER_HIBERNATE   2
#define TIMER_DIET        3

// Obsidian x LN4 Neon Lime (#D2FF00) x F1 Purple Sector (#A855F7)
#define COL_CARBON        RGB(6,   6,   8)
#define COL_SURFACE       RGB(13,  13,  17)
#define COL_ELEVATED      RGB(20,  20,  26)
#define COL_GRID          RGB(32,  32,  42)
#define COL_CHALK         RGB(244, 244, 240)
#define COL_MUTED         RGB(132, 132, 144)
#define COL_PURPLE        RGB(168, 85,  247)
#define COL_PURPLE_HOT    RGB(196, 128, 255)
#define COL_LN4           RGB(210, 255, 0)

typedef struct {
    int         id;
    char        url[2048];
    char        title[128];
    bool        is_home;
    bool        is_history;
    bool        is_sleeping;
    DWORD       last_active_tick;
    WebViewTab *wv;
} Tab;

static Tab      g_tabs[MAX_TABS];
static int      g_tab_count   = 0;
static int      g_active_tab  = 0;
static int      g_next_tab_id = 1;
static double   g_last_ram_mb = 0.0;
static int      g_hist_scroll = 0;

static HWND     g_hwnd           = NULL;
static HWND     g_url_edit       = NULL;
static WNDPROC  g_orig_edit_proc = NULL;
static HBRUSH   g_edit_brush     = NULL;

static HDC      g_back_dc  = NULL;
static HBITMAP  g_back_bmp = NULL;
static int      g_back_w   = 0;
static int      g_back_h   = 0;

static HMODULE  g_winmm_mod = NULL;
typedef UINT (WINAPI *TimePeriodFn)(UINT);
static TimePeriodFn g_time_end_period = NULL;

static HFONT    g_mono_sm   = NULL;
static HFONT    g_mono_md   = NULL;
static HFONT    g_mono_bold = NULL;
static HFONT    g_ui_title  = NULL;

static RECT     g_rc_back;
static RECT     g_rc_fwd;
static RECT     g_rc_reload;
static RECT     g_rc_home_btn;
static RECT     g_rc_hist_btn;
static RECT     g_rc_url_box;
static RECT     g_rc_go;
static RECT     g_rc_starve;
static RECT     g_rc_badge;
static RECT     g_rc_hist_clear;
static int      g_hover_ui = 0;

static void str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool is_home_url(const char *url)    { return url && strcmp(url, "diet://home") == 0; }
static bool is_history_url(const char *url) { return url && strcmp(url, "diet://history") == 0; }

static void enable_dark_titlebar(HWND hwnd) {
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    if (!dwm) return;
    typedef HRESULT (WINAPI *DwmSetAttrFn)(HWND, DWORD, LPCVOID, DWORD);
    DwmSetAttrFn fn = (DwmSetAttrFn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (fn) { BOOL dark = TRUE; fn(hwnd, 20, &dark, sizeof(dark)); }
    FreeLibrary(dwm);
}

static int collect_process_tree_pids(DWORD *pids, int max_pids) {
    int count = 0;
    pids[count++] = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32 pe;
        pe.dwSize = sizeof(pe);
        for (int pass = 0; pass < 3; pass++) {
            if (Process32First(snap, &pe)) {
                do {
                    bool parent_known = false, already = false;
                    for (int i = 0; i < count; i++) {
                        if (pids[i] == pe.th32ParentProcessID) parent_known = true;
                        if (pids[i] == pe.th32ProcessID)       already = true;
                    }
                    if (parent_known && !already && count < max_pids) {
                        pids[count++] = pe.th32ProcessID;
                    }
                } while (Process32Next(snap, &pe));
            }
        }
        CloseHandle(snap);
    }
    return count;
}

static double get_total_ram_mb(void) {
    DWORD pids[64];
    int count = collect_process_tree_pids(pids, 64);
    SIZE_T total_bytes = 0;
    for (int i = 0; i < count; i++) {
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pids[i]);
        if (hp) {
            PROCESS_MEMORY_COUNTERS pmc;
            if (GetProcessMemoryInfo(hp, &pmc, sizeof(pmc))) total_bytes += pmc.WorkingSetSize;
            CloseHandle(hp);
        }
    }
    return (double)total_bytes / (1024.0 * 1024.0);
}

static void trim_process_tree_ram(void) {
    DWORD pids[64];
    int count = collect_process_tree_pids(pids, 64);
    for (int i = 0; i < count; i++) {
        HANDLE hp = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pids[i]);
        if (hp) { EmptyWorkingSet(hp); CloseHandle(hp); }
    }
}

static void push_home_telemetry(void) {
    Tab *t = &g_tabs[g_active_tab];
    if (t->is_home && t->wv) {
        char js[128];
        snprintf(js, sizeof(js), "if(window.updateTelemetry)updateTelemetry(%.1f,%d);",
                 g_last_ram_mb, wv_get_ads_blocked());
        wv_tab_exec_js(t->wv, js);
    }
}

static void draw_box(HDC dc, RECT r, COLORREF fill, COLORREF border) {
    HBRUSH br  = CreateSolidBrush(fill);
    HPEN   pen = CreatePen(PS_SOLID, 1, border);
    HBRUSH ob  = (HBRUSH)SelectObject(dc, br);
    HPEN   op  = (HPEN)SelectObject(dc, pen);
    Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
}

static void draw_line(HDC dc, int x1, int y1, int x2, int y2, COLORREF col, int width) {
    HPEN pen = CreatePen(PS_SOLID, width, col);
    HPEN op  = (HPEN)SelectObject(dc, pen);
    MoveToEx(dc, x1, y1, NULL);
    LineTo(dc, x2, y2);
    SelectObject(dc, op);
    DeleteObject(pen);
}

static void draw_nav_icon(HDC dc, int kind, RECT r, COLORREF col) {
    int cx = (r.left + r.right) / 2;
    int cy = (r.top + r.bottom) / 2;
    if (kind == 0) { // Back arrow
        draw_line(dc, cx + 5, cy, cx - 5, cy, col, 2);
        draw_line(dc, cx - 5, cy, cx, cy - 5, col, 2);
        draw_line(dc, cx - 5, cy, cx, cy + 5, col, 2);
    } else if (kind == 1) { // Forward arrow
        draw_line(dc, cx - 5, cy, cx + 5, cy, col, 2);
        draw_line(dc, cx + 5, cy, cx, cy - 5, col, 2);
        draw_line(dc, cx + 5, cy, cx, cy + 5, col, 2);
    } else { // Reload ring
        HPEN pen = CreatePen(PS_SOLID, 2, col);
        HBRUSH nb = (HBRUSH)GetStockObject(NULL_BRUSH);
        HPEN op = (HPEN)SelectObject(dc, pen);
        HBRUSH ob = (HBRUSH)SelectObject(dc, nb);
        Arc(dc, cx - 6, cy - 6, cx + 6, cy + 6, cx + 5, cy - 2, cx, cy - 6);
        SelectObject(dc, op); SelectObject(dc, ob);
        DeleteObject(pen);
        draw_line(dc, cx + 2, cy - 6, cx + 6, cy - 2, col, 2);
    }
}

static void init_fonts(void) {
    g_mono_sm   = CreateFontA(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
    g_mono_md   = CreateFontA(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
    g_mono_bold = CreateFontA(13, 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
    g_ui_title  = CreateFontA(20, 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_edit_brush = CreateSolidBrush(COL_SURFACE);
}

static void destroy_fonts(void) {
    if (g_mono_sm)    DeleteObject(g_mono_sm);
    if (g_mono_md)    DeleteObject(g_mono_md);
    if (g_mono_bold)  DeleteObject(g_mono_bold);
    if (g_ui_title)   DeleteObject(g_ui_title);
    if (g_edit_brush) DeleteObject(g_edit_brush);
}

static RECT get_web_bounds(HWND hwnd) {
    RECT rc; GetClientRect(hwnd, &rc);
    return (RECT){ 0, TOP_BAR_H, rc.right, rc.bottom };
}

static int find_tab_by_id(int id) {
    for (int i = 0; i < g_tab_count; i++) if (g_tabs[i].id == id) return i;
    return -1;
}

static void update_title(HWND hwnd) {
    Tab *t = &g_tabs[g_active_tab];
    char title_utf8[360];
    snprintf(title_utf8, sizeof(title_utf8),
             "DIET CHROME // %s  |  %d %s  |  %.1f MB  |  %d ADS BLOCKED",
             t->title, g_tab_count, (g_tab_count == 1 ? "TAB" : "TABS"),
             g_last_ram_mb, wv_get_ads_blocked());
    wchar_t wtitle[360];
    if (MultiByteToWideChar(CP_UTF8, 0, title_utf8, -1, wtitle, 360) > 0) SetWindowTextW(hwnd, wtitle);
}

static void open_new_tab(HWND hwnd, const char *url, bool focus_url);

static void cb_url_changed(void *user_data, const char *url) {
    int idx = find_tab_by_id((int)(intptr_t)user_data);
    if (idx < 0 || !url) return;
    if (url[0] == '\0' || strncmp(url, "about:blank", 11) == 0 || strncmp(url, "data:text/html", 14) == 0) {
        push_home_telemetry();
        return;
    }
    g_tabs[idx].is_home    = false;
    g_tabs[idx].is_history = false;
    str_copy(g_tabs[idx].url, sizeof(g_tabs[idx].url), url);
    history_record(url, g_tabs[idx].title);
    if (idx == g_active_tab && g_url_edit) SetWindowTextA(g_url_edit, url);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void cb_title_changed(void *user_data, const char *title) {
    int idx = find_tab_by_id((int)(intptr_t)user_data);
    if (idx < 0 || !title || title[0] == '\0') return;
    if (g_tabs[idx].is_home) {
        str_copy(g_tabs[idx].title, sizeof(g_tabs[idx].title), "HOME");
        push_home_telemetry();
    } else {
        str_copy(g_tabs[idx].title, sizeof(g_tabs[idx].title), title);
        history_record(g_tabs[idx].url, title);
    }
    if (idx == g_active_tab) update_title(g_hwnd);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void cb_new_window(void *user_data, const char *url) {
    (void)user_data;
    if (url && url[0] != '\0') open_new_tab(g_hwnd, url, false);
}

static void cb_ad_blocked(void *user_data, int total_blocked) {
    (void)user_data; (void)total_blocked;
    InvalidateRect(g_hwnd, &g_rc_badge, FALSE);
}

static void build_target_url(const char *raw, char *out, size_t cap) {
    while (*raw && isspace((unsigned char)*raw)) raw++;
    if (strcmp(raw, "diet://home") == 0 || strcmp(raw, "home") == 0)       { str_copy(out, cap, "diet://home"); return; }
    if (strcmp(raw, "diet://history") == 0 || strcmp(raw, "history") == 0) { str_copy(out, cap, "diet://history"); return; }
    if (strncmp(raw, "http://", 7) == 0 || strncmp(raw, "https://", 8) == 0) { str_copy(out, cap, raw); return; }

    bool has_dot = strchr(raw, '.') != NULL, has_space = strchr(raw, ' ') != NULL;
    if (has_dot && !has_space) { snprintf(out, cap, "https://%.2030s", raw); return; }

    const char *prefix = "https://duckduckgo.com/?q=";
    size_t pos = strlen(prefix);
    if (pos >= cap) return;
    memcpy(out, prefix, pos);
    for (size_t i = 0; raw[i] && pos + 4 < cap; i++) {
        unsigned char c = (unsigned char)raw[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[pos++] = (char)c;
        else if (c == ' ') out[pos++] = '+';
        else pos += (size_t)snprintf(out + pos, cap - pos, "%%%02X", c);
    }
    out[pos] = '\0';
}

static void layout_chrome_controls(HWND hwnd) {
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int y = TAB_BAR_H + 7;
    int h = 34;

    int x = 12;
    g_rc_back     = (RECT){ x, y, x + 34, y + h }; x += 38;
    g_rc_fwd      = (RECT){ x, y, x + 34, y + h }; x += 38;
    g_rc_reload   = (RECT){ x, y, x + 34, y + h }; x += 38;
    g_rc_home_btn = (RECT){ x, y, x + 56, y + h }; x += 60;
    g_rc_hist_btn = (RECT){ x, y, x + 54, y + h }; x += 60;

    int badge_w = 212, starve_w = 74, go_w = 60, right_x = w - 12;
    g_rc_badge  = (RECT){ right_x - badge_w, y, right_x, y + h }; right_x -= (badge_w + 6);
    g_rc_starve = (RECT){ right_x - starve_w, y, right_x, y + h }; right_x -= (starve_w + 6);
    g_rc_go     = (RECT){ right_x - go_w, y, right_x, y + h };

    int url_w = g_rc_go.left - x;
    if (url_w < 120) url_w = 120;
    g_rc_url_box = (RECT){ x, y, x + url_w, y + h };
    if (g_url_edit) MoveWindow(g_url_edit, g_rc_url_box.left + 12, g_rc_url_box.top + 9, url_w - 24, 18, TRUE);
}

static void starve_background_tabs(HWND hwnd, bool force_now) {
    DWORD now = GetTickCount();
    bool starved_any = false;
    for (int i = 0; i < g_tab_count; i++) {
        if (i == g_active_tab) continue;
        Tab *t = &g_tabs[i];
        if (t->wv && (force_now || (now - t->last_active_tick) >= HIBERNATE_MS)) {
            wv_tab_destroy(t->wv);
            t->wv = NULL;
            t->is_sleeping = true;
            starved_any = true;
        }
    }
    if (starved_any || force_now) {
        trim_process_tree_ram();
        g_last_ram_mb = get_total_ram_mb();
        push_home_telemetry();
        update_title(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

static void sync_active_tab_view(HWND hwnd) {
    for (int i = 0; i < g_tab_count; i++) {
        if (g_tabs[i].wv) wv_tab_show(g_tabs[i].wv, (i == g_active_tab && !g_tabs[i].is_history));
    }

    Tab *t = &g_tabs[g_active_tab];
    t->last_active_tick = GetTickCount();
    if (g_url_edit) SetWindowTextA(g_url_edit, t->is_home ? "" : t->url);

    if (!t->is_history) {
        RECT wb = get_web_bounds(hwnd);
        if (!t->wv) {
            t->is_sleeping = false;
            if (t->is_home) t->wv = wv_tab_create(hwnd, wb, NULL, DIET_HOME_HTML, (void *)(intptr_t)t->id);
            else            t->wv = wv_tab_create(hwnd, wb, t->url, NULL, (void *)(intptr_t)t->id);
        } else {
            wv_tab_resize(t->wv, wb);
            wv_tab_show(t->wv, true);
            wv_tab_focus(t->wv);
        }
    }

    trim_process_tree_ram();
    push_home_telemetry();
    update_title(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void navigate_to(HWND hwnd, const char *raw_input) {
    if (!raw_input || raw_input[0] == '\0') return;
    Tab *t = &g_tabs[g_active_tab];

    char target[2048];
    build_target_url(raw_input, target, sizeof(target));
    str_copy(t->url, sizeof(t->url), target);

    if (is_home_url(target)) {
        t->is_home = true; t->is_history = false; t->is_sleeping = false;
        str_copy(t->title, sizeof(t->title), "HOME");
        if (t->wv) wv_tab_load_html(t->wv, DIET_HOME_HTML);
        else       t->wv = wv_tab_create(hwnd, get_web_bounds(hwnd), NULL, DIET_HOME_HTML, (void *)(intptr_t)t->id);
    } else if (is_history_url(target)) {
        t->is_home = false; t->is_history = true; t->is_sleeping = false;
        g_hist_scroll = 0;
        str_copy(t->title, sizeof(t->title), "HISTORY");
        if (t->wv) { wv_tab_destroy(t->wv); t->wv = NULL; }
    } else {
        t->is_home = false; t->is_history = false; t->is_sleeping = false;
        str_copy(t->title, sizeof(t->title), target);
        if (t->wv) wv_tab_navigate(t->wv, target);
        else       t->wv = wv_tab_create(hwnd, get_web_bounds(hwnd), target, NULL, (void *)(intptr_t)t->id);
    }
    sync_active_tab_view(hwnd);
}

static void open_new_tab(HWND hwnd, const char *url, bool focus_url) {
    if (g_tab_count >= MAX_TABS) return;
    g_tabs[g_active_tab].last_active_tick = GetTickCount();

    int idx = g_tab_count++;
    memset(&g_tabs[idx], 0, sizeof(Tab));
    g_tabs[idx].id = g_next_tab_id++;
    g_tabs[idx].last_active_tick = GetTickCount();
    g_active_tab = idx;

    navigate_to(hwnd, url);
    if (focus_url && !is_home_url(url) && g_url_edit) {
        SetFocus(g_url_edit);
        SendMessageA(g_url_edit, EM_SETSEL, 0, -1);
    }
}

static void switch_tab(HWND hwnd, int idx) {
    if (idx < 0 || idx >= g_tab_count || idx == g_active_tab) return;
    g_tabs[g_active_tab].last_active_tick = GetTickCount();
    g_active_tab = idx;
    sync_active_tab_view(hwnd);
}

static void close_tab(HWND hwnd, int idx) {
    if (g_tab_count <= 1 || idx < 0 || idx >= g_tab_count) return;
    if (g_tabs[idx].wv) { wv_tab_destroy(g_tabs[idx].wv); g_tabs[idx].wv = NULL; }
    for (int i = idx; i < g_tab_count - 1; i++) g_tabs[i] = g_tabs[i + 1];
    g_tab_count--;
    if (g_active_tab >= g_tab_count) g_active_tab = g_tab_count - 1;
    sync_active_tab_view(hwnd);
}

static void navigate_from_edit(HWND hwnd) {
    char buf[2048] = {0};
    GetWindowTextA(g_url_edit, buf, sizeof(buf));
    if (buf[0] != '\0') { navigate_to(hwnd, buf); SetFocus(hwnd); }
}

static LRESULT CALLBACK url_edit_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CONTEXTMENU) {
        SetFocus(hwnd); SendMessageA(hwnd, EM_SETSEL, 0, -1); SendMessageA(hwnd, WM_PASTE, 0, 0);
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) { navigate_from_edit(g_hwnd); return 0; }
    if (msg == WM_CHAR && wParam == '\r') return 0;
    return CallWindowProcA(g_orig_edit_proc, hwnd, msg, wParam, lParam);
}

static int get_tab_width(int win_w) {
    int avail = win_w - 44;
    int tw = (g_tab_count > 0) ? (avail / g_tab_count) : 210;
    if (tw > 220) tw = 220;
    if (tw < 96)  tw = 96;
    return tw;
}

static void paint_history_page(HDC mem_dc, int w, int h) {
    int pad_x = (w > 1000) ? 80 : 32;
    int top_y = TOP_BAR_H + 28;

    SelectObject(mem_dc, g_ui_title);
    SetTextColor(mem_dc, COL_LN4);
    RECT hdr = { pad_x, top_y, w - pad_x - 150, top_y + 32 };
    DrawTextA(mem_dc, "LOCAL BROWSING HISTORY  (ZERO CLOUD SYNC)", -1, &hdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    g_rc_hist_clear = (RECT){ w - pad_x - 130, top_y, w - pad_x, top_y + 32 };
    bool chov = (g_hover_ui == 20);
    draw_box(mem_dc, g_rc_hist_clear, chov ? COL_PURPLE : COL_ELEVATED, COL_PURPLE);
    SelectObject(mem_dc, g_mono_bold);
    SetTextColor(mem_dc, chov ? COL_CARBON : COL_CHALK);
    DrawTextA(mem_dc, "CLEAR ALL", -1, &g_rc_hist_clear, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    draw_line(mem_dc, pad_x, top_y + 44, w - pad_x, top_y + 44, COL_GRID, 1);

    int cnt = history_count();
    if (cnt == 0) {
        SelectObject(mem_dc, g_mono_md);
        SetTextColor(mem_dc, COL_MUTED);
        RECT empty = { pad_x, top_y + 70, w - pad_x, top_y + 100 };
        DrawTextA(mem_dc, "No browsing history saved yet.", -1, &empty, DT_LEFT | DT_SINGLELINE);
        return;
    }

    int y = top_y + 56 - g_hist_scroll;
    for (int i = 0; i < cnt; i++) {
        if (y + 52 >= TOP_BAR_H && y <= h) {
            const HistoryEntry *e = history_get(i);
            RECT row = { pad_x, y, w - pad_x, y + 48 };
            draw_box(mem_dc, row, COL_SURFACE, COL_GRID);
            SelectObject(mem_dc, g_mono_bold); SetTextColor(mem_dc, COL_CHALK);
            RECT trc = { row.left + 14, row.top + 6, row.right - 150, row.top + 24 };
            DrawTextA(mem_dc, e->title, -1, &trc, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(mem_dc, g_mono_sm); SetTextColor(mem_dc, COL_PURPLE_HOT);
            RECT urc = { row.left + 14, row.top + 25, row.right - 150, row.top + 43 };
            DrawTextA(mem_dc, e->url, -1, &urc, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            SetTextColor(mem_dc, COL_MUTED);
            RECT drc = { row.right - 144, row.top, row.right - 12, row.bottom };
            DrawTextA(mem_dc, e->timestamp, -1, &drc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        y += 54;
    }
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) { EndPaint(hwnd, &ps); return; }

    if (!g_back_dc || g_back_w != w || g_back_h != h) {
        if (g_back_bmp) DeleteObject(g_back_bmp);
        if (g_back_dc)  DeleteDC(g_back_dc);
        g_back_dc  = CreateCompatibleDC(hdc);
        g_back_bmp = CreateCompatibleBitmap(hdc, w, h);
        SelectObject(g_back_dc, g_back_bmp);
        g_back_w = w; g_back_h = h;
    }
    HDC mem_dc = g_back_dc;

    HBRUSH bg = CreateSolidBrush(COL_CARBON);
    FillRect(mem_dc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem_dc, TRANSPARENT);

    if (g_tabs[g_active_tab].is_history) {
        paint_history_page(mem_dc, w, h);
    } else if (!wv_is_available()) {
        SelectObject(mem_dc, g_mono_bold); SetTextColor(mem_dc, COL_LN4);
        RECT err = { 48, TOP_BAR_H + 40, w - 48, TOP_BAR_H + 120 };
        DrawTextA(mem_dc, "WebView2Loader.dll not found next to diet_chrome.exe!", -1, &err, DT_LEFT | DT_WORDBREAK);
    }

    // Tab strip
    RECT tab_strip = { 0, 0, w, TAB_BAR_H };
    HBRUSH strip_br = CreateSolidBrush(COL_CARBON);
    FillRect(mem_dc, &tab_strip, strip_br);
    DeleteObject(strip_br);

    SelectObject(mem_dc, g_mono_sm);
    int tw = get_tab_width(w);
    for (int i = 0; i < g_tab_count; i++) {
        int tx = i * tw;
        RECT tr = { tx, 0, tx + tw, TAB_BAR_H };
        bool active = (i == g_active_tab);
        draw_box(mem_dc, tr, active ? COL_SURFACE : COL_CARBON, COL_GRID);
        if (active) {
            RECT top_acc = { tx, 0, tx + tw, 2 };
            HBRUSH abr = CreateSolidBrush(COL_PURPLE);
            FillRect(mem_dc, &top_acc, abr);
            DeleteObject(abr);
        }

        char label[160];
        if (g_tabs[i].is_sleeping) snprintf(label, sizeof(label), "[ZZZ] %s", g_tabs[i].title);
        else                       snprintf(label, sizeof(label), "%02d // %s", i + 1, g_tabs[i].title);

        SetTextColor(mem_dc, active ? COL_CHALK : (g_tabs[i].is_sleeping ? COL_LN4 : COL_MUTED));
        RECT label_rc = { tx + 10, 2, tx + tw - (g_tab_count > 1 ? 24 : 8), TAB_BAR_H };
        wchar_t wtab[160];
        if (MultiByteToWideChar(CP_UTF8, 0, label, -1, wtab, 160) > 0) {
            DrawTextW(mem_dc, wtab, -1, &label_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        if (g_tab_count > 1) {
            RECT x_rc = { tx + tw - 22, 2, tx + tw - 4, TAB_BAR_H };
            SetTextColor(mem_dc, COL_MUTED);
            DrawTextA(mem_dc, "x", 1, &x_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    if (g_tab_count < MAX_TABS) {
        int plus_x = g_tab_count * tw;
        RECT pr = { plus_x, 0, plus_x + 34, TAB_BAR_H };
        bool ph = (g_hover_ui == 5);
        draw_box(mem_dc, pr, ph ? COL_LN4 : COL_CARBON, COL_GRID);
        SetTextColor(mem_dc, ph ? COL_CARBON : COL_CHALK);
        DrawTextA(mem_dc, "+", 1, &pr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Address & Telemetry Bar
    RECT addr_bar = { 0, TAB_BAR_H, w, TOP_BAR_H };
    HBRUSH addr_br = CreateSolidBrush(COL_SURFACE);
    FillRect(mem_dc, &addr_bar, addr_br);
    DeleteObject(addr_br);
    draw_line(mem_dc, 0, TOP_BAR_H - 1, w, TOP_BAR_H - 1, COL_GRID, 1);

    const RECT *nav_r[3] = { &g_rc_back, &g_rc_fwd, &g_rc_reload };
    int nav_ids[3]       = { 1, 6, 7 };
    for (int i = 0; i < 3; i++) {
        bool hov = (g_hover_ui == nav_ids[i]);
        draw_box(mem_dc, *nav_r[i], hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
        draw_nav_icon(mem_dc, i, *nav_r[i], hov ? COL_CARBON : COL_CHALK);
    }

    SelectObject(mem_dc, g_mono_bold);
    bool h_hov = (g_hover_ui == 11), hi_hov = (g_hover_ui == 8);
    draw_box(mem_dc, g_rc_home_btn, h_hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
    SetTextColor(mem_dc, h_hov ? COL_CARBON : COL_CHALK);
    DrawTextA(mem_dc, "HOME", 4, &g_rc_home_btn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    draw_box(mem_dc, g_rc_hist_btn, hi_hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
    SetTextColor(mem_dc, hi_hov ? COL_CARBON : COL_CHALK);
    DrawTextA(mem_dc, "HIST", 4, &g_rc_hist_btn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    draw_box(mem_dc, g_rc_url_box, COL_SURFACE, COL_GRID);

    bool go_hov = (g_hover_ui == 2);
    draw_box(mem_dc, g_rc_go, go_hov ? COL_PURPLE : COL_LN4, go_hov ? COL_PURPLE : COL_LN4);
    SetTextColor(mem_dc, COL_CARBON);
    DrawTextA(mem_dc, "GO ->", 5, &g_rc_go, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool st_hov = (g_hover_ui == 9);
    draw_box(mem_dc, g_rc_starve, st_hov ? COL_LN4 : COL_ELEVATED, COL_PURPLE);
    SetTextColor(mem_dc, st_hov ? COL_CARBON : COL_PURPLE_HOT);
    DrawTextA(mem_dc, "STARVE", 6, &g_rc_starve, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    draw_box(mem_dc, g_rc_badge, COL_CARBON, COL_GRID);
    RECT dot = { g_rc_badge.left + 10, (g_rc_badge.top + g_rc_badge.bottom) / 2 - 3,
                 g_rc_badge.left + 16, (g_rc_badge.top + g_rc_badge.bottom) / 2 + 3 };
    HBRUSH dbr = CreateSolidBrush(COL_LN4);
    FillRect(mem_dc, &dot, dbr);
    DeleteObject(dbr);

    SetTextColor(mem_dc, COL_CHALK);
    char badge[64];
    snprintf(badge, sizeof(badge), "%d ADS // %.0f MB", wv_get_ads_blocked(), g_last_ram_mb);
    RECT badge_txt = { g_rc_badge.left + 24, g_rc_badge.top, g_rc_badge.right - 6, g_rc_badge.bottom };
    DrawTextA(mem_dc, badge, -1, &badge_txt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    BitBlt(hdc, 0, 0, w, h, mem_dc, 0, 0, SRCCOPY);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;

        case WM_CTLCOLOREDIT: {
            HDC edit_dc = (HDC)wParam;
            SetTextColor(edit_dc, COL_CHALK);
            SetBkColor(edit_dc, COL_SURFACE);
            return (LRESULT)g_edit_brush;
        }

        case WM_SIZE:
            layout_chrome_controls(hwnd);
            if (g_tabs[g_active_tab].wv) wv_tab_resize(g_tabs[g_active_tab].wv, get_web_bounds(hwnd));
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;

        case WM_MOUSEMOVE: {
            int mx = (int)(short)LOWORD(lParam), my = (int)(short)HIWORD(lParam);
            POINT pt = { mx, my };
            int new_ui = 0;
            if      (PtInRect(&g_rc_back, pt))     new_ui = 1;
            else if (PtInRect(&g_rc_fwd, pt))      new_ui = 6;
            else if (PtInRect(&g_rc_reload, pt))   new_ui = 7;
            else if (PtInRect(&g_rc_home_btn, pt)) new_ui = 11;
            else if (PtInRect(&g_rc_hist_btn, pt)) new_ui = 8;
            else if (PtInRect(&g_rc_go, pt))       new_ui = 2;
            else if (PtInRect(&g_rc_starve, pt))   new_ui = 9;
            else if (my < TAB_BAR_H && g_tab_count < MAX_TABS) {
                RECT rc; GetClientRect(hwnd, &rc);
                int tw = get_tab_width(rc.right - rc.left);
                int px = g_tab_count * tw;
                if (mx >= px && mx <= px + 34) new_ui = 5;
            } else if (g_tabs[g_active_tab].is_history && PtInRect(&g_rc_hist_clear, pt)) {
                new_ui = 20;
            }
            if (new_ui != g_hover_ui) { g_hover_ui = new_ui; InvalidateRect(hwnd, NULL, FALSE); }
            return 0;
        }

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT && g_hover_ui != 0) { SetCursor(LoadCursor(NULL, IDC_HAND)); return TRUE; }
            break;

        case WM_LBUTTONDOWN: {
            int mx = (int)(short)LOWORD(lParam), my = (int)(short)HIWORD(lParam);
            POINT pt = { mx, my };
            SetFocus(hwnd);

            if (my < TAB_BAR_H) {
                RECT rc; GetClientRect(hwnd, &rc);
                int tw = get_tab_width(rc.right - rc.left);
                for (int i = 0; i < g_tab_count; i++) {
                    int tx = i * tw;
                    if (mx >= tx && mx <= tx + tw) {
                        if (g_tab_count > 1 && mx >= tx + tw - 22) close_tab(hwnd, i);
                        else switch_tab(hwnd, i);
                        return 0;
                    }
                }
                int px = g_tab_count * tw;
                if (g_tab_count < MAX_TABS && mx >= px && mx <= px + 34) open_new_tab(hwnd, "diet://home", false);
                return 0;
            }

            Tab *t = &g_tabs[g_active_tab];
            if (PtInRect(&g_rc_back, pt))     { if (t->wv) wv_tab_go_back(t->wv); return 0; }
            if (PtInRect(&g_rc_fwd, pt))      { if (t->wv) wv_tab_go_forward(t->wv); return 0; }
            if (PtInRect(&g_rc_reload, pt))   { if (t->wv) wv_tab_reload(t->wv); return 0; }
            if (PtInRect(&g_rc_home_btn, pt)) { navigate_to(hwnd, "diet://home"); return 0; }
            if (PtInRect(&g_rc_hist_btn, pt)) { navigate_to(hwnd, "diet://history"); return 0; }
            if (PtInRect(&g_rc_go, pt))       { navigate_from_edit(hwnd); return 0; }
            if (PtInRect(&g_rc_url_box, pt))  { SetFocus(g_url_edit); return 0; }
            if (PtInRect(&g_rc_starve, pt))   { starve_background_tabs(hwnd, true); return 0; }

            if (t->is_history) {
                if (PtInRect(&g_rc_hist_clear, pt)) {
                    history_clear(); g_hist_scroll = 0; InvalidateRect(hwnd, NULL, FALSE); return 0;
                }
                RECT rc; GetClientRect(hwnd, &rc);
                int w = rc.right - rc.left, pad_x = (w > 1000) ? 80 : 32;
                int top_y = TOP_BAR_H + 28 + 56 - g_hist_scroll;
                for (int i = 0; i < history_count(); i++) {
                    RECT row = { pad_x, top_y + i * 54, w - pad_x, top_y + i * 54 + 48 };
                    if (PtInRect(&row, pt)) {
                        const HistoryEntry *e = history_get(i);
                        if (e) navigate_to(hwnd, e->url);
                        return 0;
                    }
                }
            }
            return 0;
        }

        case WM_MOUSEWHEEL:
            if (g_tabs[g_active_tab].is_history) {
                g_hist_scroll -= (GET_WHEEL_DELTA_WPARAM(wParam) * 2) / 3;
                if (g_hist_scroll < 0) g_hist_scroll = 0;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            break;

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && wParam == 'T') { open_new_tab(hwnd, "diet://home", false); return 0; }
            if (ctrl && wParam == 'W') { close_tab(hwnd, g_active_tab); return 0; }
            if (ctrl && wParam == 'H') { navigate_to(hwnd, "diet://history"); return 0; }
            if (ctrl && wParam == 'L') { SetFocus(g_url_edit); SendMessageA(g_url_edit, EM_SETSEL, 0, -1); return 0; }
            if (wParam == VK_F5 && g_tabs[g_active_tab].wv) { wv_tab_reload(g_tabs[g_active_tab].wv); return 0; }
            break;
        }

        case WM_PAINT: paint_window(hwnd); return 0;

        case WM_TIMER:
            if (wParam == TIMER_RAM) {
                g_last_ram_mb = get_total_ram_mb();
                push_home_telemetry();
                update_title(hwnd);
                InvalidateRect(hwnd, &g_rc_badge, FALSE);
            } else if (wParam == TIMER_HIBERNATE) {
                starve_background_tabs(hwnd, false);
            } else if (wParam == TIMER_DIET) {
                trim_process_tree_ram();
            }
            return 0;

        case WM_DESTROY:
            for (int i = 0; i < g_tab_count; i++) {
                if (g_tabs[i].wv) { wv_tab_destroy(g_tabs[i].wv); g_tabs[i].wv = NULL; }
            }
            if (g_back_bmp) DeleteObject(g_back_bmp);
            if (g_back_dc)  DeleteDC(g_back_dc);
            destroy_fonts();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int main(int argc, char **argv) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    g_winmm_mod = LoadLibraryA("winmm.dll");
    if (g_winmm_mod) {
        TimePeriodFn begin_fn = (TimePeriodFn)(void *)GetProcAddress(g_winmm_mod, "timeBeginPeriod");
        g_time_end_period     = (TimePeriodFn)(void *)GetProcAddress(g_winmm_mod, "timeEndPeriod");
        if (begin_fn) begin_fn(1);
    }

    history_init();
    WebViewCallbacks cbs = { cb_url_changed, cb_title_changed, cb_new_window, cb_ad_blocked };
    wv_system_init(&cbs);

    init_fonts();
    g_last_ram_mb = get_total_ram_mb();

    HINSTANCE hInst = GetModuleHandleA(NULL);
    WNDCLASSA wc = {0};
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = hInst;
    wc.lpszClassName = "DietChromeWindow";
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);

    g_hwnd = CreateWindowExA(
        0, wc.lpszClassName, "DIET CHROME",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1340, 860,
        NULL, NULL, hInst, NULL
    );
    enable_dark_titlebar(g_hwnd);

    g_url_edit = CreateWindowExA(
        0, "EDIT", "",
        WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
        120, TAB_BAR_H + 16, 600, 18,
        g_hwnd, (HMENU)(INT_PTR)IDC_URL_EDIT, hInst, NULL
    );
    SendMessageA(g_url_edit, WM_SETFONT, (WPARAM)g_mono_md, TRUE);
    g_orig_edit_proc = (WNDPROC)SetWindowLongPtrA(g_url_edit, GWLP_WNDPROC, (LONG_PTR)url_edit_proc);

    layout_chrome_controls(g_hwnd);
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    SetTimer(g_hwnd, TIMER_RAM, 1500, NULL);
    SetTimer(g_hwnd, TIMER_HIBERNATE, 5000, NULL);
    SetTimer(g_hwnd, TIMER_DIET, 4000, NULL);

    open_new_tab(g_hwnd, (argc > 1) ? argv[1] : "diet://home", false);

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    wv_system_shutdown();
    if (g_time_end_period) g_time_end_period(1);
    if (g_winmm_mod) FreeLibrary(g_winmm_mod);
    CoUninitialize();
    return 0;
}