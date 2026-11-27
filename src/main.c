#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arena.h"
#include "net.h"
#include "html.h"
#include "layout.h"
#include "image.h"
#include "video.h"

#define TAB_BAR_H         36
#define ADDR_BAR_H        50
#define TOP_BAR_H         (TAB_BAR_H + ADDR_BAR_H)
#define SCROLLBAR_W       12
#define VID_BEZEL_H       60

#define IDC_URL_EDIT      102
#define IDC_HOME_EDIT     105
#define TIMER_RAM         1
#define TIMER_AUTOSCROLL  2
#define TIMER_VIDEO_UI    3
#define TIMER_HOME_ANIM   4
#define TIMER_LOAD_ANIM   5
#define TIMER_SCROLL_ANIM 6
#define WM_LOAD_DONE      (WM_USER + 1)

#define MAX_TABS          16
#define MAX_HISTORY       12
#define MAX_IMG_REFS      12
#define MAX_RAW_IMG_CACHE 24
#define MAX_VIDEO_CACHE   16
#define RAM_HIST_LEN      48
#define MAX_HN_STORIES    35

// LN4 Neon Lime (#D2FF00) x F1 Purple Sector (#A855F7) on Carbon (#09090B)
#define COL_CARBON        RGB(9,   9,   11)
#define COL_SURFACE       RGB(15,  15,  18)
#define COL_ELEVATED      RGB(22,  22,  26)
#define COL_GRID          RGB(34,  34,  42)
#define COL_GRID_FAINT    RGB(20,  20,  24)
#define COL_CHALK         RGB(244, 244, 240)
#define COL_MUTED         RGB(132, 132, 144)
#define COL_PURPLE        RGB(168, 85,  247)
#define COL_PURPLE_HOT    RGB(196, 128, 255)
#define COL_PURPLE_DIM    RGB(62,  32,  96)
#define COL_LN4           RGB(210, 255, 0)
#define COL_LN4_DIM       RGB(62,  76,  12)
#define COL_SCRUB_TRK     RGB(38,  38,  46)

// Authentic Hacker News palette
#define COL_HN_ORANGE     RGB(255, 102, 0)
#define COL_HN_BG         RGB(246, 246, 239)
#define COL_HN_INK        RGB(0,   0,   0)
#define COL_HN_SUB        RGB(130, 130, 130)

typedef struct {
    char      url[2048];
    char      title[128];
    int       scroll_y;
    char      history[MAX_HISTORY][512];
    int       history_count;
    char     *cached_html;
    size_t    cached_html_len;
    bool      is_home;
    bool      is_video;
    bool      is_hn;
    VideoMeta video_meta;
    int       selected_qual; // -1 = AUTO (max available), else index into video_meta.quals
    double    video_pos;
    double    pending_seek;
} Tab;

typedef struct {
    char      url[2048];
    VideoMeta meta;
} VideoCacheEntry;

typedef struct {
    uint32_t job_id;
    int      tab_idx;
    bool     is_video;
    char     url[2048];
} LoadJob;

typedef struct {
    uint32_t  job_id;
    int       tab_idx;
    bool      is_video;
    bool      ok;
    int       status_code;
    char     *html;
    size_t    html_len;
    VideoMeta video;
} LoadResult;

typedef struct {
    char rank[8];
    char title[256];
    char href[512];
    char site[96];
    char sub[192];
    char comments_href[256];
    RECT rc_title;
    RECT rc_comments;
} HnStory;

typedef struct {
    char url[2048];
    int  img_id;
    int  w;
    int  h;
} ImageRef;

typedef struct {
    char     url[512];
    uint8_t *bytes;
    size_t   len;
} RawImgCacheEntry;

static Arena            g_page_arena;
static size_t           g_layout_mark = 0;
static HttpResponse     g_resp;
static DomTree          g_dom;
static DisplayList      g_dl;

static HnStory          g_hn_stories[MAX_HN_STORIES];
static int              g_hn_count     = 0;
static int              g_hn_content_h = 0;

static ImageRef         g_img_refs[MAX_IMG_REFS];
static int              g_img_ref_count = 0;

static RawImgCacheEntry g_raw_img_cache[MAX_RAW_IMG_CACHE];
static int              g_raw_img_next = 0;

static VideoCacheEntry  g_vid_cache[MAX_VIDEO_CACHE];
static int              g_vid_cache_next = 0;

static Tab              g_tabs[MAX_TABS];
static int              g_tab_count   = 0;
static int              g_active_tab  = 0;
static char             g_hover_url[2048] = "";

static uint32_t         g_active_job_id = 0;
static bool             g_is_loading    = false;
static int              g_load_phase    = 0;
static char             g_load_status[160] = "";

static double           g_ram_hist[RAM_HIST_LEN];
static int              g_ram_hist_count = 0;

static float            g_anim_mx   = 0.0f;
static float            g_anim_my   = 0.0f;
static int              g_mouse_x   = 600;
static int              g_mouse_y   = 400;

static int              g_scroll_target_y = 0;
static float            g_scroll_curr_f   = 0.0f;
static bool             g_scroll_anim     = false;

static const float      SPEEDS[]    = { 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };
static int              g_speed_idx = 2;
static bool             g_fullscreen  = false;
static bool             g_scrubbing   = false;
static LONG             g_saved_style = 0;
static WINDOWPLACEMENT  g_saved_wp    = {0};

static HWND             g_hwnd       = NULL;
static HWND             g_url_edit   = NULL;
static HWND             g_home_edit  = NULL;
static HWND             g_video_hwnd = NULL;
static HWND             g_qual_popup = NULL;
static int              g_popup_hover = -2;
static WNDPROC          g_orig_edit_proc  = NULL;
static WNDPROC          g_orig_home_proc  = NULL;
static WNDPROC          g_orig_video_proc = NULL;
static HBRUSH           g_edit_brush = NULL;

// Persistent 120 FPS backbuffer (eliminates per-frame GDI allocations)
static HDC              g_back_dc  = NULL;
static HBITMAP          g_back_bmp = NULL;
static int              g_back_w   = 0;
static int              g_back_h   = 0;

static HMODULE          g_winmm_mod = NULL;
typedef UINT (WINAPI *TimePeriodFn)(UINT);
static TimePeriodFn     g_time_end_period = NULL;

static HFONT            g_fonts[8];
static HFONT            g_mono_sm     = NULL;
static HFONT            g_mono_md     = NULL;
static HFONT            g_mono_bold   = NULL;
static HFONT            g_display_xl  = NULL;
static HFONT            g_display_num = NULL;
static HFONT            g_search_font = NULL;
static HFONT            g_hn_title_f  = NULL;
static HFONT            g_hn_sub_f    = NULL;
static HFONT            g_hn_bold_f   = NULL;

static RECT             g_rc_back;
static RECT             g_rc_home_btn;
static RECT             g_rc_url_box;
static RECT             g_rc_go;
static RECT             g_rc_badge;
static RECT             g_rc_sb_track;
static RECT             g_rc_sb_thumb;
static RECT             g_rc_vid_bezel;
static RECT             g_rc_vid_scrub;
static RECT             g_rc_vid_pause;
static RECT             g_rc_vid_mute;
static RECT             g_rc_vid_speed;
static RECT             g_rc_vid_qual;
static RECT             g_rc_vid_fs;
static RECT             g_rc_home_box;
static RECT             g_rc_home_go;
static RECT             g_rc_short[4];

static int              g_hover_ui         = 0;
static bool             g_dragging_sb      = false;
static int              g_drag_offset      = 0;
static bool             g_pan_dragging     = false;
static int              g_pan_start_y      = 0;
static int              g_pan_start_scroll = 0;
static bool             g_autoscroll       = false;
static int              g_auto_x           = 0;
static int              g_auto_y           = 0;

static void layout_chrome_controls(HWND hwnd);
static void layout_video_surface(HWND hwnd);
static void layout_home_controls(HWND hwnd);
static void load_active_tab(HWND hwnd, int restore_scroll, bool force_network);
static LRESULT CALLBACK video_surface_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

static void str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void format_time(double sec, char *out, size_t cap) {
    if (sec < 0.0) sec = 0.0;
    int total = (int)sec;
    int hrs   = total / 3600;
    int mins  = (total % 3600) / 60;
    int secs  = total % 60;
    if (hrs > 0) snprintf(out, cap, "%d:%02d:%02d", hrs, mins, secs);
    else         snprintf(out, cap, "%d:%02d", mins, secs);
}

static void enable_dark_titlebar(HWND hwnd) {
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    if (!dwm) return;
    typedef HRESULT (WINAPI *DwmSetAttrFn)(HWND, DWORD, LPCVOID, DWORD);
    DwmSetAttrFn fn = (DwmSetAttrFn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (fn) {
        BOOL dark = TRUE;
        fn(hwnd, 20, &dark, sizeof(dark));
    }
    FreeLibrary(dwm);
}

static double get_ram_mb(void) {
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return (double)pmc.WorkingSetSize / (1024.0 * 1024.0);
    }
    return 0.0;
}

static void record_ram_sample(void) {
    double mb = get_ram_mb();
    if (g_ram_hist_count < RAM_HIST_LEN) {
        g_ram_hist[g_ram_hist_count++] = mb;
    } else {
        memmove(&g_ram_hist[0], &g_ram_hist[1], (RAM_HIST_LEN - 1) * sizeof(double));
        g_ram_hist[RAM_HIST_LEN - 1] = mb;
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

static void draw_round_box(HDC dc, RECT r, int rad, COLORREF fill, COLORREF border) {
    HBRUSH br  = CreateSolidBrush(fill);
    HPEN   pen = CreatePen(PS_SOLID, 1, border);
    HBRUSH ob  = (HBRUSH)SelectObject(dc, br);
    HPEN   op  = (HPEN)SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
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

static void init_fonts(void) {
    g_fonts[FONT_BODY]   = CreateFontA(19, 0, 0, 0, FW_NORMAL,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_fonts[FONT_H1]     = CreateFontA(38, 0, 0, 0, FW_HEAVY,     FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Bahnschrift");
    g_fonts[FONT_H2]     = CreateFontA(26, 0, 0, 0, FW_BOLD,      FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Bahnschrift");
    g_fonts[FONT_H3]     = CreateFontA(21, 0, 0, 0, FW_SEMIBOLD,  FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Bahnschrift");
    g_fonts[FONT_BOLD]   = CreateFontA(19, 0, 0, 0, FW_BOLD,      FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_fonts[FONT_ITALIC] = CreateFontA(19, 0, 0, 0, FW_NORMAL,    TRUE,  FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_fonts[FONT_LINK]   = CreateFontA(19, 0, 0, 0, FW_NORMAL,    FALSE, TRUE,  FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_fonts[FONT_MONO]   = CreateFontA(15, 0, 0, 0, FW_NORMAL,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");

    g_mono_sm            = CreateFontA(13, 0, 0, 0, FW_NORMAL,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
    g_mono_md            = CreateFontA(14, 0, 0, 0, FW_NORMAL,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
    g_mono_bold          = CreateFontA(14, 0, 0, 0, FW_BOLD,      FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");
    g_display_xl         = CreateFontA(106,0, 0, 0, FW_HEAVY,     FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Impact");
    g_display_num        = CreateFontA(52, 0, 0, 0, FW_BOLD,      FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Bahnschrift");
    g_search_font        = CreateFontA(18, 0, 0, 0, FW_NORMAL,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Consolas");

    g_hn_title_f         = CreateFontA(16, 0, 0, 0, FW_NORMAL,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Verdana");
    g_hn_sub_f           = CreateFontA(12, 0, 0, 0, FW_NORMAL,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Verdana");
    g_hn_bold_f          = CreateFontA(15, 0, 0, 0, FW_BOLD,      FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Verdana");
    g_edit_brush         = CreateSolidBrush(COL_SURFACE);
}

static void destroy_fonts(void) {
    for (int i = 0; i < 8; i++) {
        if (g_fonts[i]) DeleteObject(g_fonts[i]);
    }
    if (g_mono_sm)     DeleteObject(g_mono_sm);
    if (g_mono_md)     DeleteObject(g_mono_md);
    if (g_mono_bold)   DeleteObject(g_mono_bold);
    if (g_display_xl)  DeleteObject(g_display_xl);
    if (g_display_num) DeleteObject(g_display_num);
    if (g_search_font) DeleteObject(g_search_font);
    if (g_hn_title_f)  DeleteObject(g_hn_title_f);
    if (g_hn_sub_f)    DeleteObject(g_hn_sub_f);
    if (g_hn_bold_f)   DeleteObject(g_hn_bold_f);
    if (g_edit_brush)  DeleteObject(g_edit_brush);
}

static void recreate_video_surface(HWND hwnd) {
    if (g_video_hwnd) {
        DestroyWindow(g_video_hwnd);
        g_video_hwnd = NULL;
    }
    HINSTANCE hInst = GetModuleHandleA(NULL);
    g_video_hwnd = CreateWindowExA(
        0, "STATIC", "",
        WS_CHILD | SS_BLACKRECT | SS_NOTIFY,
        100, TOP_BAR_H + 18, 854, 480,
        hwnd, NULL, hInst, NULL
    );
    g_orig_video_proc = (WNDPROC)SetWindowLongPtrA(g_video_hwnd, GWLP_WNDPROC, (LONG_PTR)video_surface_proc);
}

static void close_qual_popup(void) {
    if (g_qual_popup) {
        DestroyWindow(g_qual_popup);
        g_qual_popup = NULL;
        g_popup_hover = -2;
    }
}

static const VideoMeta *vid_cache_find(const char *url) {
    for (int i = 0; i < MAX_VIDEO_CACHE; i++) {
        if (g_vid_cache[i].meta.ok && strcmp(g_vid_cache[i].url, url) == 0) {
            return &g_vid_cache[i].meta;
        }
    }
    return NULL;
}

static void vid_cache_put(const char *url, const VideoMeta *meta) {
    if (!url || !meta || !meta->ok) return;
    for (int i = 0; i < MAX_VIDEO_CACHE; i++) {
        if (g_vid_cache[i].meta.ok && strcmp(g_vid_cache[i].url, url) == 0) {
            g_vid_cache[i].meta = *meta;
            return;
        }
    }
    VideoCacheEntry *slot = &g_vid_cache[g_vid_cache_next];
    g_vid_cache_next = (g_vid_cache_next + 1) % MAX_VIDEO_CACHE;
    str_copy(slot->url, sizeof(slot->url), url);
    slot->meta = *meta;
}

static DWORD g_vid_start_tick = 0;
static int   g_vid_playing_idx = 0;

static bool play_tab_quality(HWND hwnd, Tab *t) {
    if (!t->video_meta.ok || t->video_meta.qual_count <= 0) return false;

    int start_idx = (t->selected_qual >= 0 && t->selected_qual < t->video_meta.qual_count)
                    ? t->selected_qual : 0;

    for (int i = start_idx; i < t->video_meta.qual_count; i++) {
        recreate_video_surface(hwnd);
        layout_video_surface(hwnd);
        ShowWindow(g_video_hwnd, SW_SHOW);
        UpdateWindow(g_video_hwnd);
        const VideoQuality *q = &t->video_meta.quals[i];
        if (video_play(g_video_hwnd, q->video_url, q->audio_url)) {
            if (SPEEDS[g_speed_idx] != 1.0f) video_set_rate(SPEEDS[g_speed_idx]);
            t->pending_seek  = t->video_pos;
            g_vid_start_tick = GetTickCount();
            g_vid_playing_idx = i;
            SetTimer(hwnd, TIMER_VIDEO_UI, 100, NULL);
            if (t->selected_qual >= 0) t->selected_qual = i;
            return true;
        }
    }
    ShowWindow(g_video_hwnd, SW_HIDE);
    return false;
}

static bool is_home_url(const char *url) {
    return url && strcmp(url, "diet://home") == 0;
}

static bool is_hn_frontpage(const char *url) {
    if (!url) return false;
    return strstr(url, "news.ycombinator.com") != NULL && strstr(url, "item?id=") == NULL;
}

static DWORD WINAPI loader_thread_proc(LPVOID param) {
    LoadJob *job = (LoadJob *)param;
    LoadResult *res = (LoadResult *)calloc(1, sizeof(LoadResult));
    if (res) {
        res->job_id   = job->job_id;
        res->tab_idx  = job->tab_idx;
        res->is_video = job->is_video;

        if (job->is_video) {
            res->video = video_resolve_all(job->url);
            res->ok    = res->video.ok;
        } else {
            res->ok = http_get_malloc(job->url, &res->html, &res->html_len, &res->status_code);
        }

        if (!PostMessageA(g_hwnd, WM_LOAD_DONE, (WPARAM)job->job_id, (LPARAM)res)) {
            free(res->html);
            free(res);
        }
    }
    free(job);
    return 0;
}

static void start_async_load(HWND hwnd, int tab_idx, bool is_video, const char *url) {
    LoadJob *job = (LoadJob *)calloc(1, sizeof(LoadJob));
    if (!job) return;
    job->job_id   = ++g_active_job_id;
    job->tab_idx  = tab_idx;
    job->is_video = is_video;
    str_copy(job->url, sizeof(job->url), url);

    g_is_loading = true;
    g_load_phase = 0;
    snprintf(g_load_status, sizeof(g_load_status),
             is_video ? "RESOLVING MAX HD STREAM // %.100s" : "FETCHING // %.115s", url);

    SetTimer(hwnd, TIMER_LOAD_ANIM, 8, NULL);
    HANDLE th = CreateThread(NULL, 0, loader_thread_proc, job, 0, NULL);
    if (th) {
        CloseHandle(th);
    } else {
        free(job);
        g_is_loading = false;
        KillTimer(hwnd, TIMER_LOAD_ANIM);
    }
}

static void parse_hn_stories(void) {
    g_hn_count = 0;
    int cur = -1;

    for (uint32_t i = 0; i < g_dom.count; i++) {
        const DomNode *n = &g_dom.nodes[i];
        if (n->type == NODE_TEXT) {
            char txt[256];
            size_t len = html_decode_text(n->text, txt, sizeof(txt));
            if (len == 0) continue;

            if (len >= 2 && len <= 4 && txt[len - 1] == '.') {
                bool all_digits = true;
                for (size_t k = 0; k < len - 1; k++) {
                    if (!isdigit((unsigned char)txt[k])) { all_digits = false; break; }
                }
                if (all_digits && g_hn_count < MAX_HN_STORIES) {
                    cur = g_hn_count++;
                    memset(&g_hn_stories[cur], 0, sizeof(HnStory));
                    str_copy(g_hn_stories[cur].rank, sizeof(g_hn_stories[cur].rank), txt);
                    continue;
                }
            }

            if (cur >= 0) {
                HnStory *st = &g_hn_stories[cur];
                int32_t p = n->parent;
                const DomNode *pn = (p >= 0) ? &g_dom.nodes[p] : NULL;

                if (st->title[0] == '\0' && pn && pn->type == NODE_ELEMENT && pn->tag == TAG_A && pn->href.len > 0) {
                    if (strncmp(pn->href.ptr, "vote?", 5) != 0) {
                        str_copy(st->title, sizeof(st->title), txt);
                        url_resolve("https://news.ycombinator.com/", pn->href, st->href, sizeof(st->href));
                        continue;
                    }
                }

                if (st->title[0] != '\0' && st->site[0] == '\0' && pn && pn->tag == TAG_A &&
                    pn->href.len > 5 && strncmp(pn->href.ptr, "from?", 5) == 0) {
                    snprintf(st->site, sizeof(st->site), "(%.90s)", txt);
                    continue;
                }

                if (st->title[0] != '\0') {
                    if (strstr(txt, "point") || strstr(txt, "ago") || strstr(txt, "comment") || strcmp(txt, "discuss") == 0) {
                        size_t slen = strlen(st->sub);
                        if (slen > 0 && slen + 4 < sizeof(st->sub)) strcat(st->sub, "  |  ");
                        size_t rem = sizeof(st->sub) - strlen(st->sub) - 1;
                        strncat(st->sub, txt, rem);
                    }
                    if (pn && pn->tag == TAG_A && pn->href.len > 8 && strncmp(pn->href.ptr, "item?id=", 8) == 0) {
                        url_resolve("https://news.ycombinator.com/", pn->href, st->comments_href, sizeof(st->comments_href));
                    }
                }
            }
        }
    }
    g_hn_content_h = TOP_BAR_H + 64 + g_hn_count * 50 + 40;
}

static void build_target_url(const char *raw, char *out, size_t cap) {
    while (*raw && isspace((unsigned char)*raw)) raw++;
    if (strcmp(raw, "diet://home") == 0 || strcmp(raw, "home") == 0) {
        str_copy(out, cap, "diet://home");
        return;
    }

    char tmp[2048];
    if (strncmp(raw, "http://", 7) == 0 || strncmp(raw, "https://", 8) == 0) {
        str_copy(tmp, sizeof(tmp), raw);
    } else {
        bool has_dot   = strchr(raw, '.') != NULL;
        bool has_space = strchr(raw, ' ') != NULL;
        if (has_dot && !has_space) {
            snprintf(tmp, sizeof(tmp), "https://%.2030s", raw);
        } else {
            const char *prefix = "https://html.duckduckgo.com/html/?q=";
            size_t pos = strlen(prefix);
            if (pos >= cap) return;
            memcpy(out, prefix, pos);
            for (size_t i = 0; raw[i] && pos + 4 < cap; i++) {
                unsigned char c = (unsigned char)raw[i];
                if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
                    out[pos++] = (char)c;
                } else if (c == ' ') {
                    out[pos++] = '+';
                } else {
                    pos += (size_t)snprintf(out + pos, cap - pos, "%%%02X", c);
                }
            }
            out[pos] = '\0';
            return;
        }
    }

    if (strncmp(tmp, "https://www.reddit.com", 22) == 0) {
        snprintf(out, cap, "https://old.reddit.com%.2000s", tmp + 22);
    } else if (strncmp(tmp, "https://reddit.com", 18) == 0) {
        snprintf(out, cap, "https://old.reddit.com%.2000s", tmp + 18);
    } else {
        str_copy(out, cap, tmp);
    }
}

static void save_active_video_pos(void) {
    Tab *t = &g_tabs[g_active_tab];
    if (t->is_video) {
        double p = video_get_position();
        if (p > 0.5) t->video_pos = p;
    }
}

static void toggle_fullscreen(HWND hwnd) {
    if (!g_tabs[g_active_tab].is_video && !g_fullscreen) return;
    close_qual_popup();

    if (!g_fullscreen) {
        g_saved_style = GetWindowLongA(hwnd, GWL_STYLE);
        g_saved_wp.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(hwnd, &g_saved_wp);

        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);

        ShowWindow(g_url_edit, SW_HIDE);
        ShowWindow(g_home_edit, SW_HIDE);
        SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPos(
            hwnd, HWND_TOP,
            mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        );
        g_fullscreen = true;
    } else {
        g_fullscreen = false;
        SetWindowLongA(hwnd, GWL_STYLE, g_saved_style);
        SetWindowPlacement(hwnd, &g_saved_wp);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        ShowWindow(g_url_edit, SW_SHOW);
        layout_chrome_controls(hwnd);
    }
    layout_video_surface(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
}

static LRESULT CALLBACK video_surface_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND) {
        HDC dc = (HDC)wParam;
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(COL_CARBON);
        FillRect(dc, &rc, br);
        DeleteObject(br);
        return 1;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(COL_CARBON);
        FillRect(dc, &rc, br);
        DeleteObject(br);
        video_update_rect();
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_LBUTTONDOWN) {
        close_qual_popup();
        SetFocus(g_hwnd);
        video_toggle_pause();
        InvalidateRect(g_hwnd, NULL, FALSE);
        return 0; 
    }
    if (msg == WM_LBUTTONDBLCLK) {
        toggle_fullscreen(g_hwnd);
        return 0;
    }
    if (msg == WM_SETCURSOR) {
        SetCursor(LoadCursor(NULL, IDC_HAND));
        return TRUE;
    }
    return CallWindowProcA(g_orig_video_proc, hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK qual_popup_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Tab *t = &g_tabs[g_active_tab];
    int total_rows = 1 + t->video_meta.qual_count; // Row 0 = AUTO, Rows 1..N = quals[0..N-1]
    int row_h = 32;

    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_KILLFOCUS:
            close_qual_popup();
            return 0;

        case WM_MOUSEMOVE: {
            int my = (int)(short)HIWORD(lParam);
            int r  = my / row_h;
            if (r < 0 || r >= total_rows) r = -2;
            if (r != g_popup_hover) {
                g_popup_hover = r;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            int my = (int)(short)HIWORD(lParam);
            int r  = my / row_h;
            if (r >= 0 && r < total_rows) {
                int new_sel = (r == 0) ? -1 : (r - 1);
                if (new_sel != t->selected_qual) {
                    save_active_video_pos();
                    t->selected_qual = new_sel;
                    close_qual_popup();
                    play_tab_quality(g_hwnd, t);
                    InvalidateRect(g_hwnd, NULL, FALSE);
                } else {
                    close_qual_popup();
                }
            } else {
                close_qual_popup();
            }
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            draw_box(hdc, rc, COL_SURFACE, COL_PURPLE);
            SetBkMode(hdc, TRANSPARENT);
            SelectObject(hdc, g_mono_bold);

            for (int r = 0; r < total_rows; r++) {
                RECT row = { 2, r * row_h + 2, rc.right - 2, (r + 1) * row_h };
                bool active = (r == 0 && t->selected_qual < 0) || (r > 0 && t->selected_qual == r - 1);
                bool hov    = (g_popup_hover == r);

                if (hov)         draw_box(hdc, row, COL_LN4, COL_LN4);
                else if (active) draw_box(hdc, row, COL_ELEVATED, COL_PURPLE);

                char lbl[40];
                if (r == 0) {
                    snprintf(lbl, sizeof(lbl), "AUTO (%s)",
                             t->video_meta.qual_count > 0 ? t->video_meta.quals[0].label : "MAX");
                } else {
                    snprintf(lbl, sizeof(lbl), "%s", t->video_meta.quals[r - 1].label);
                }

                SetTextColor(hdc, hov ? COL_CARBON : (active ? COL_LN4 : COL_CHALK));
                RECT trc = { row.left + 12, row.top, row.right - 10, row.bottom };
                DrawTextA(hdc, lbl, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

static void open_qual_popup(HWND hwnd) {
    Tab *t = &g_tabs[g_active_tab];
    if (!t->video_meta.ok || t->video_meta.qual_count <= 0) return;
    if (g_qual_popup) {
        close_qual_popup();
        return;
    }

    int rows = 1 + t->video_meta.qual_count;
    int pw   = 152;
    int ph   = rows * 32 + 4;

    POINT pt = { g_rc_vid_qual.right - pw, g_rc_vid_qual.top - ph - 6 };
    ClientToScreen(hwnd, &pt);

    g_popup_hover = -2;
    g_qual_popup = CreateWindowExA(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        "DietQualPopup", "",
        WS_POPUP | WS_VISIBLE,
        pt.x, pt.y, pw, ph,
        hwnd, NULL, GetModuleHandleA(NULL), NULL
    );
    SetFocus(g_qual_popup);
}

static void seek_from_mouse_x(int mx) {
    int left  = g_rc_vid_scrub.left;
    int width = g_rc_vid_scrub.right - g_rc_vid_scrub.left;
    double dur = video_get_duration();
    if (width <= 0 || dur <= 0.0) return;

    double frac = (double)(mx - left) / (double)width;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    double target = frac * dur;
    video_seek(target);
    g_tabs[g_active_tab].video_pos = target;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void clear_raw_img_cache(void) {
    for (int i = 0; i < MAX_RAW_IMG_CACHE; i++) {
        free(g_raw_img_cache[i].bytes);
        g_raw_img_cache[i].bytes  = NULL;
        g_raw_img_cache[i].len    = 0;
        g_raw_img_cache[i].url[0] = '\0';
    }
}

static const RawImgCacheEntry *raw_img_cache_find(const char *url) {
    for (int i = 0; i < MAX_RAW_IMG_CACHE; i++) {
        if (g_raw_img_cache[i].bytes && strcmp(g_raw_img_cache[i].url, url) == 0) {
            return &g_raw_img_cache[i];
        }
    }
    return NULL;
}

static void raw_img_cache_put(const char *url, const uint8_t *bytes, size_t len) {
    if (len == 0 || len > 512 * 1024) return;
    RawImgCacheEntry *slot = &g_raw_img_cache[g_raw_img_next];
    g_raw_img_next = (g_raw_img_next + 1) % MAX_RAW_IMG_CACHE;
    free(slot->bytes);
    slot->bytes = (uint8_t *)malloc(len);
    if (slot->bytes) {
        memcpy(slot->bytes, bytes, len);
        slot->len = len;
        str_copy(slot->url, sizeof(slot->url), url);
    } else {
        slot->len    = 0;
        slot->url[0] = '\0';
    }
}

static int win32_measure_text(void *ctx, FontStyle style, const char *text, int len, int *out_height) {
    HDC hdc = (HDC)ctx;
    wchar_t wbuf[2048];
    int wlen = MultiByteToWideChar(CP_UTF8, 0, text, len, wbuf, 2048);
    if (wlen <= 0) {
        if (out_height) *out_height = 20;
        return 0;
    }
    HFONT old = (HFONT)SelectObject(hdc, g_fonts[style]);
    SIZE sz = {0, 0};
    GetTextExtentPoint32W(hdc, wbuf, wlen, &sz);
    SelectObject(hdc, old);
    if (out_height) *out_height = (int)sz.cy + 4;
    return (int)sz.cx;
}

static bool has_svg_ext(const char *url) {
    size_t n = strlen(url);
    return n >= 4 && (strcmp(url + n - 4, ".svg") == 0 || strcmp(url + n - 4, ".SVG") == 0);
}

static int win32_resolve_image(void *ctx, StrSlice src, int *out_w, int *out_h) {
    (void)ctx;
    char resolved[2048];
    if (!url_resolve(g_tabs[g_active_tab].url, src, resolved, sizeof(resolved))) {
        return -1;
    }

    for (int i = 0; i < g_img_ref_count; i++) {
        if (strcmp(g_img_refs[i].url, resolved) == 0) {
            if (out_w) *out_w = g_img_refs[i].w;
            if (out_h) *out_h = g_img_refs[i].h;
            return g_img_refs[i].img_id;
        }
    }

    if (g_img_ref_count >= MAX_IMG_REFS || has_svg_ext(resolved)) {
        return -1;
    }

    int w = 0, h = 0, id = -1;
    const RawImgCacheEntry *cached = raw_img_cache_find(resolved);
    if (cached) {
        id = image_load_from_memory(cached->bytes, cached->len, &w, &h);
    } else {
        size_t mark = g_page_arena.offset;
        HttpResponse img_resp = http_get(&g_page_arena, resolved);
        if (img_resp.ok && img_resp.status_code == 200 && img_resp.length > 0) {
            id = image_load_from_memory((const uint8_t *)img_resp.data, img_resp.length, &w, &h);
            if (id >= 0) {
                raw_img_cache_put(resolved, (const uint8_t *)img_resp.data, img_resp.length);
            }
        }
        g_page_arena.offset = mark;
    }

    ImageRef *ref = &g_img_refs[g_img_ref_count++];
    str_copy(ref->url, sizeof(ref->url), resolved);
    ref->img_id = id;
    ref->w      = w;
    ref->h      = h;

    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return id;
}

static void extract_title(int32_t idx, char *out_title, size_t cap) {
    if (idx < 0 || (uint32_t)idx >= g_dom.count) return;
    DomNode *n = &g_dom.nodes[idx];
    if (n->type == NODE_ELEMENT && n->tag == TAG_TITLE && n->first_child >= 0) {
        DomNode *child = &g_dom.nodes[n->first_child];
        if (child->type == NODE_TEXT) {
            html_decode_text(child->text, out_title, cap);
            return;
        }
    }
    for (int32_t c = n->first_child; c >= 0; c = g_dom.nodes[c].next_sibling) {
        extract_title(c, out_title, cap);
    }
}

static void update_title(HWND hwnd) {
    Tab *t = &g_tabs[g_active_tab];
    char title_utf8[360];
    snprintf(
        title_utf8, sizeof(title_utf8),
        "DIET CHROME // %s  |  %d %s  |  %.2f MB",
        t->title,
        g_tab_count, (g_tab_count == 1 ? "TAB" : "TABS"),
        get_ram_mb()
    );
    wchar_t wtitle[360];
    if (MultiByteToWideChar(CP_UTF8, 0, title_utf8, -1, wtitle, 360) > 0) {
        SetWindowTextW(hwnd, wtitle);
    }
}

static void stop_autoscroll(HWND hwnd) {
    if (g_autoscroll) {
        g_autoscroll = false;
        KillTimer(hwnd, TIMER_AUTOSCROLL);
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

static int get_content_height(void) {
    Tab *t = &g_tabs[g_active_tab];
    if (t->is_hn) return g_hn_content_h;
    return g_dl.content_height;
}

static int get_max_scroll(HWND hwnd) {
    Tab *t = &g_tabs[g_active_tab];
    if (t->is_video || t->is_home) return 0;
    RECT rc;
    GetClientRect(hwnd, &rc);
    int view_h = (rc.bottom - rc.top) - TOP_BAR_H;
    int max_s  = (get_content_height() - TOP_BAR_H) - view_h;
    return (max_s > 0) ? max_s : 0;
}

static void clamp_scroll(HWND hwnd) {
    int max_scroll = get_max_scroll(hwnd);
    Tab *t = &g_tabs[g_active_tab];
    if (t->scroll_y < 0) t->scroll_y = 0;
    if (t->scroll_y > max_scroll) t->scroll_y = max_scroll;
}

static void compute_scrollbar_rects(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    g_rc_sb_track = (RECT){ w - SCROLLBAR_W, TOP_BAR_H, w, h };

    int track_h = h - TOP_BAR_H;
    int max_s   = get_max_scroll(hwnd);
    if (track_h <= 0 || max_s <= 0) {
        SetRectEmpty(&g_rc_sb_thumb);
        return;
    }

    int total_h = get_content_height() - TOP_BAR_H;
    int thumb_h = (int)((double)track_h * track_h / (double)total_h);
    if (thumb_h < 36) thumb_h = 36;
    if (thumb_h > track_h) thumb_h = track_h;

    int scroll_y = g_tabs[g_active_tab].scroll_y;
    int travel   = track_h - thumb_h;
    int thumb_y  = TOP_BAR_H + (travel > 0 ? (int)((double)scroll_y / (double)max_s * travel) : 0);

    g_rc_sb_thumb = (RECT){ w - SCROLLBAR_W + 2, thumb_y + 1, w - 2, thumb_y + thumb_h - 1 };
}

static void scroll_from_thumb_y(HWND hwnd, int desired_thumb_top) {
    int track_h = g_rc_sb_track.bottom - g_rc_sb_track.top;
    int thumb_h = (g_rc_sb_thumb.bottom - g_rc_sb_thumb.top) + 2;
    int travel  = track_h - thumb_h;
    int max_s   = get_max_scroll(hwnd);
    if (travel <= 0 || max_s <= 0) return;

    int rel = desired_thumb_top - TOP_BAR_H;
    if (rel < 0) rel = 0;
    if (rel > travel) rel = travel;

    g_tabs[g_active_tab].scroll_y = (int)((double)rel / (double)travel * max_s);
    clamp_scroll(hwnd);
    g_scroll_target_y = g_tabs[g_active_tab].scroll_y;
    g_scroll_curr_f   = (float)g_scroll_target_y;
    InvalidateRect(hwnd, NULL, FALSE);
}

static void layout_home_controls(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    int pad_x = (w > 1100) ? 72 : 36;
    int bar_w = w - pad_x * 2;
    if (bar_w < 340) bar_w = 340;
    int btn_w = 148;

    int block_h = 52 + 22 + 56;
    int bar_y   = TOP_BAR_H + ((h - TOP_BAR_H) - block_h) / 2 + 24;
    if (bar_y < TOP_BAR_H + 310) bar_y = TOP_BAR_H + 310;

    g_rc_home_box = (RECT){ pad_x, bar_y, pad_x + bar_w - btn_w, bar_y + 52 };
    g_rc_home_go  = (RECT){ g_rc_home_box.right, bar_y, pad_x + bar_w, bar_y + 52 };

    if (g_home_edit) {
        MoveWindow(g_home_edit, g_rc_home_box.left + 18, g_rc_home_box.top + 16,
                   (g_rc_home_box.right - g_rc_home_box.left) - 36, 22, TRUE);
    }

    int sy  = bar_y + 74;
    int gap = 16;
    int sw  = (bar_w - gap * 3) / 4;
    for (int i = 0; i < 4; i++) {
        int sx = pad_x + i * (sw + gap);
        g_rc_short[i] = (RECT){ sx, sy, sx + sw, sy + 56 };
    }
}

static void layout_video_surface(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    int vx, vy, vw, vh;
    if (g_fullscreen) {
        vx = 0; vy = 0; vw = w; vh = h - VID_BEZEL_H;
        if (vh < 120) vh = 120;
    } else {
        vw = w - 120;
        if (vw > 960) vw = 960;
        if (vw < 360) vw = 360;
        vh = (vw * 9) / 16;
        int avail_h = h - TOP_BAR_H - 40;
        int extra_h = VID_BEZEL_H + 74;
        if (vh + extra_h > avail_h && avail_h > 260) {
            vh = avail_h - extra_h;
            vw = (vh * 16) / 9;
        }
        vx = (w - vw) / 2;
        int total_block = vh + extra_h;
        vy = TOP_BAR_H + ((h - TOP_BAR_H) - total_block) / 2;
        if (vy < TOP_BAR_H + 16) vy = TOP_BAR_H + 16;
    }

    if (g_video_hwnd) {
        MoveWindow(g_video_hwnd, vx, vy, vw, vh, TRUE);
        video_update_rect();
    }

    int by = vy + vh;
    g_rc_vid_bezel = (RECT){ vx, by, vx + vw, by + VID_BEZEL_H };
    g_rc_vid_scrub = (RECT){ vx + 12, by + 4, vx + vw - 12, by + 18 };

    int btn_y = by + 23;
    int btn_h = 30;
    g_rc_vid_pause = (RECT){ vx + 12,  btn_y, vx + 90,  btn_y + btn_h };
    g_rc_vid_mute  = (RECT){ vx + 98,  btn_y, vx + 174, btn_y + btn_h };

    int rx = vx + vw - 12;
    g_rc_vid_fs    = (RECT){ rx - 98, btn_y, rx, btn_y + btn_h };
    rx -= 106;
    g_rc_vid_qual  = (RECT){ rx - 108, btn_y, rx, btn_y + btn_h };
    rx -= 116;
    g_rc_vid_speed = (RECT){ rx - 64, btn_y, rx, btn_y + btn_h };
}

static void relayout(HWND hwnd) {
    Tab *t = &g_tabs[g_active_tab];
    if (t->is_home)  { layout_home_controls(hwnd); return; }
    if (t->is_video) { layout_video_surface(hwnd); return; }
    if (t->is_hn)    { clamp_scroll(hwnd); compute_scrollbar_rects(hwnd); return; }

    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = (rc.right - rc.left) - SCROLLBAR_W;
    if (w <= 0) return;

    g_page_arena.offset = g_layout_mark;

    HDC hdc = GetDC(hwnd);
    g_dl = layout_build(
        &g_page_arena, &g_dom, w, TOP_BAR_H + 28,
        true,
        win32_measure_text, hdc,
        win32_resolve_image, NULL
    );
    ReleaseDC(hwnd, hdc);

    clamp_scroll(hwnd);
    compute_scrollbar_rects(hwnd);
}

static void handle_load_done(HWND hwnd, LoadResult *res) {
    if (!res) return;

    if (res->job_id != g_active_job_id || res->tab_idx != g_active_tab) {
        free(res->html);
        free(res);
        return;
    }

    g_is_loading = false;
    KillTimer(hwnd, TIMER_LOAD_ANIM);

    Tab *t = &g_tabs[g_active_tab];

    if (res->is_video) {
        t->video_meta = res->video;
        if (res->ok) {
            vid_cache_put(t->url, &t->video_meta);
            str_copy(t->title, sizeof(t->title), t->video_meta.title);
            if (!play_tab_quality(hwnd, t)) {
                str_copy(t->video_meta.error, sizeof(t->video_meta.error),
                         "Windows Media Foundation failed to start playback.");
            }
        } else {
            str_copy(t->title, sizeof(t->title), "VIDEO ERR");
            recreate_video_surface(hwnd);
        }
    } else {
        free(t->cached_html);
        t->cached_html     = NULL;
        t->cached_html_len = 0;

        if (res->ok && res->html && res->html_len > 0) {
            t->cached_html     = res->html;
            t->cached_html_len = res->html_len;
            res->html          = NULL;

            char *copy = (char *)arena_alloc(&g_page_arena, t->cached_html_len + 1, 1);
            if (copy) {
                memcpy(copy, t->cached_html, t->cached_html_len + 1);
                g_resp.data        = copy;
                g_resp.length      = t->cached_html_len;
                g_resp.status_code = res->status_code;
                g_resp.ok          = true;
                g_dom = html_parse(&g_page_arena, g_resp.data, g_resp.length);
                str_copy(t->title, sizeof(t->title), t->url);
                extract_title(0, t->title, sizeof(t->title));
            }
            if (t->is_hn) parse_hn_stories();
        } else {
            str_copy(t->title, sizeof(t->title), "FAILED");
        }

        g_layout_mark = g_page_arena.offset;
        relayout(hwnd);
        g_scroll_target_y = t->scroll_y;
        g_scroll_curr_f   = (float)t->scroll_y;
    }

    free(res->html);
    free(res);
    update_title(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void load_active_tab(HWND hwnd, int restore_scroll, bool force_network) {
    Tab *t = &g_tabs[g_active_tab];
    g_active_job_id++;
    g_is_loading = false;
    g_scroll_anim = false;
    close_qual_popup();
    KillTimer(hwnd, TIMER_LOAD_ANIM);
    KillTimer(hwnd, TIMER_VIDEO_UI);
    KillTimer(hwnd, TIMER_HOME_ANIM);
    KillTimer(hwnd, TIMER_SCROLL_ANIM);
    stop_autoscroll(hwnd);
    video_stop();
    recreate_video_surface(hwnd); // Guarantees ZERO stale frame from previous video!

    if (g_fullscreen && !video_is_supported_url(t->url)) {
        toggle_fullscreen(hwnd);
    }

    if (g_url_edit) {
        SetWindowTextA(g_url_edit, is_home_url(t->url) ? "" : t->url);
    }

    g_resp          = (HttpResponse){0};
    g_dom           = (DomTree){0};
    g_dl            = (DisplayList){0};
    g_hn_count      = 0;
    g_hover_url[0]  = '\0';
    g_img_ref_count = 0;

    image_cache_clear();
    arena_decommit(&g_page_arena);
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    // 1. Kinetic Home Page
    if (is_home_url(t->url)) {
        t->is_home  = true;
        t->is_video = false;
        t->is_hn    = false;
        str_copy(t->title, sizeof(t->title), "HOME");
        layout_home_controls(hwnd);
        SetWindowTextA(g_home_edit, "");
        ShowWindow(g_home_edit, SW_SHOW);
        SetFocus(g_home_edit);
        SetTimer(hwnd, TIMER_HOME_ANIM, 8, NULL);
        update_title(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    t->is_home = false;
    ShowWindow(g_home_edit, SW_HIDE);

    // 2. Native Video Mode (Instant from RAM cache, or Async background resolve)
    if (video_is_supported_url(t->url)) {
        t->is_video = true;
        t->is_hn    = false;

        if (!t->video_meta.ok || force_network) {
            const VideoMeta *cached = vid_cache_find(t->url);
            if (cached) t->video_meta = *cached;
        }

        if (t->video_meta.ok) {
            str_copy(t->title, sizeof(t->title), t->video_meta.title);
            if (play_tab_quality(hwnd, t)) {
                update_title(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return;
            }
        }

        str_copy(t->title, sizeof(t->title), "RESOLVING...");
        t->video_meta.error[0] = '\0';
        start_async_load(hwnd, g_active_tab, true, t->url);
        update_title(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    // 3. Normal Web Page / Hacker News Mode
    t->is_video = false;
    t->is_hn    = is_hn_frontpage(t->url);

    if (!force_network && t->cached_html && t->cached_html_len > 0) {
        char *copy = (char *)arena_alloc(&g_page_arena, t->cached_html_len + 1, 1);
        if (copy) {
            memcpy(copy, t->cached_html, t->cached_html_len + 1);
            g_resp.data   = copy;
            g_resp.length = t->cached_html_len;
            g_resp.ok     = true;
            g_dom = html_parse(&g_page_arena, g_resp.data, g_resp.length);
            if (t->is_hn) parse_hn_stories();
        }
        g_layout_mark = g_page_arena.offset;
        t->scroll_y   = restore_scroll;
        relayout(hwnd);
        g_scroll_target_y = t->scroll_y;
        g_scroll_curr_f   = (float)t->scroll_y;
        update_title(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }

    str_copy(t->title, sizeof(t->title), "LOADING...");
    t->scroll_y       = 0;
    g_scroll_target_y = 0;
    g_scroll_curr_f   = 0.0f;
    start_async_load(hwnd, g_active_tab, false, t->url);
    update_title(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void navigate_to(HWND hwnd, const char *raw_input, bool push_history) {
    if (!raw_input || raw_input[0] == '\0') return;
    save_active_video_pos();
    Tab *t = &g_tabs[g_active_tab];

    char target[2048];
    build_target_url(raw_input, target, sizeof(target));

    if (push_history && t->url[0] != '\0' && strcmp(t->url, target) != 0) {
        if (t->history_count < MAX_HISTORY) {
            str_copy(t->history[t->history_count++], sizeof(t->history[0]), t->url);
        }
    }

    str_copy(t->url, sizeof(t->url), target);
    memset(&t->video_meta, 0, sizeof(VideoMeta));
    t->selected_qual = -1;
    t->video_pos     = 0.0;
    t->pending_seek  = 0.0;
    load_active_tab(hwnd, 0, true);
}

static void open_new_tab(HWND hwnd, const char *url, bool focus_url_bar) {
    if (g_tab_count >= MAX_TABS) return;
    save_active_video_pos();
    if (g_fullscreen) toggle_fullscreen(hwnd);
    int idx = g_tab_count++;
    memset(&g_tabs[idx], 0, sizeof(Tab));
    t_init:
    str_copy(g_tabs[idx].url, sizeof(g_tabs[idx].url), url);
    str_copy(g_tabs[idx].title, sizeof(g_tabs[idx].title), "HOME");
    g_tabs[idx].selected_qual = -1;
    g_active_tab = idx;
    load_active_tab(hwnd, 0, true);
    if (focus_url_bar && !is_home_url(url) && g_url_edit) {
        SetFocus(g_url_edit);
        SendMessageA(g_url_edit, EM_SETSEL, 0, -1);
    }
    return;
    goto t_init;
}

static void switch_tab(HWND hwnd, int idx) {
    if (idx < 0 || idx >= g_tab_count || idx == g_active_tab) return;
    save_active_video_pos();
    g_active_tab = idx;
    load_active_tab(hwnd, g_tabs[idx].scroll_y, false);
}

static void close_tab(HWND hwnd, int idx) {
    if (g_tab_count <= 1 || idx < 0 || idx >= g_tab_count) return;
    if (g_fullscreen) toggle_fullscreen(hwnd);
    free(g_tabs[idx].cached_html);
    for (int i = idx; i < g_tab_count - 1; i++) {
        g_tabs[i] = g_tabs[i + 1];
    }
    g_tab_count--;
    if (g_active_tab >= g_tab_count) {
        g_active_tab = g_tab_count - 1;
    }
    load_active_tab(hwnd, g_tabs[g_active_tab].scroll_y, false);
}

static void navigate_from_edit(HWND hwnd, HWND edit_ctrl) {
    char buf[2048] = {0};
    GetWindowTextA(edit_ctrl, buf, sizeof(buf));
    if (buf[0] != '\0') {
        navigate_to(hwnd, buf, true);
        SetFocus(hwnd);
    }
}

static LRESULT CALLBACK url_edit_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CONTEXTMENU) {
        SetFocus(hwnd);
        SendMessageA(hwnd, EM_SETSEL, 0, -1);
        SendMessageA(hwnd, WM_PASTE, 0, 0);
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        navigate_from_edit(g_hwnd, g_url_edit);
        return 0;
    }
    if (msg == WM_CHAR && wParam == '\r') return 0;
    return CallWindowProcA(g_orig_edit_proc, hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK home_edit_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CONTEXTMENU) {
        SetFocus(hwnd);
        SendMessageA(hwnd, EM_SETSEL, 0, -1);
        SendMessageA(hwnd, WM_PASTE, 0, 0);
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        navigate_from_edit(g_hwnd, g_home_edit);
        return 0;
    }
    if (msg == WM_CHAR && wParam == '\r') return 0;
    return CallWindowProcA(g_orig_home_proc, hwnd, msg, wParam, lParam);
}

static int get_tab_width(int win_w) {
    int avail = win_w - 44;
    int tw = (g_tab_count > 0) ? (avail / g_tab_count) : 200;
    if (tw > 210) tw = 210;
    if (tw < 92)  tw = 92;
    return tw;
}

static void layout_chrome_controls(HWND hwnd) {
    if (g_fullscreen) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int y = TAB_BAR_H + 8;
    int h = 34;

    int badge_w = 180;
    int go_w    = 66;
    int back_w  = 38;
    int home_w  = 62;
    int url_x   = 12 + back_w + home_w + 10;
    int url_w   = w - url_x - go_w - badge_w - 22;
    if (url_w < 140) url_w = 140;

    g_rc_back     = (RECT){ 12, y, 12 + back_w, y + h };
    g_rc_home_btn = (RECT){ g_rc_back.right + 4, y, g_rc_back.right + 4 + home_w, y + h };
    g_rc_url_box  = (RECT){ url_x, y, url_x + url_w, y + h };
    g_rc_go       = (RECT){ g_rc_url_box.right, y, g_rc_url_box.right + go_w, y + h };
    g_rc_badge    = (RECT){ w - badge_w - 12, y, w - 12, y + h };

    MoveWindow(g_url_edit, g_rc_url_box.left + 12, g_rc_url_box.top + 9, url_w - 24, 18, TRUE);
}

static void draw_app_logo(HDC dc, int idx, int cx, int cy) {
    if (idx == 0) {
        RECT yt = { cx - 16, cy - 11, cx + 16, cy + 11 };
        draw_round_box(dc, yt, 6, RGB(230, 33, 23), RGB(230, 33, 23));
        POINT tri[3] = { { cx - 4, cy - 5 }, { cx - 4, cy + 5 }, { cx + 6, cy } };
        HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
        HPEN   wp = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
        HBRUSH ob = (HBRUSH)SelectObject(dc, wb);
        HPEN   op = (HPEN)SelectObject(dc, wp);
        Polygon(dc, tri, 3);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(wb); DeleteObject(wp);
    } else if (idx == 1) {
        RECT hn = { cx - 13, cy - 13, cx + 13, cy + 13 };
        draw_box(dc, hn, COL_HN_ORANGE, COL_HN_ORANGE);
        SelectObject(dc, g_hn_bold_f);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextA(dc, "Y", 1, &hn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (idx == 2) {
        RECT xb = { cx - 13, cy - 13, cx + 13, cy + 13 };
        draw_box(dc, xb, RGB(0, 0, 0), COL_GRID);
        draw_line(dc, cx - 7, cy - 7, cx + 7, cy + 7, COL_CHALK, 3);
        draw_line(dc, cx + 7, cy - 7, cx - 7, cy + 7, COL_CHALK, 2);
    } else if (idx == 3) {
        RECT ig = { cx - 13, cy - 13, cx + 13, cy + 13 };
        draw_round_box(dc, ig, 8, RGB(214, 41, 118), RGB(245, 96, 64));
        HBRUSH nb = (HBRUSH)GetStockObject(NULL_BRUSH);
        HPEN   wp = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
        HBRUSH ob = (HBRUSH)SelectObject(dc, nb);
        HPEN   op = (HPEN)SelectObject(dc, wp);
        Ellipse(dc, cx - 5, cy - 5, cx + 5, cy + 5);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(wp);
        RECT dot = { cx + 5, cy - 9, cx + 8, cy - 6 };
        HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(dc, &dot, wb);
        DeleteObject(wb);
    }
}

static void paint_home_page(HDC mem_dc, int w, int h) {
    int pad_x = (w > 1100) ? 72 : 36;

    int ox = (int)(g_anim_mx * 18.0f);
    int oy = (int)(g_anim_my * 14.0f);
    for (int gx = (ox % 64) - 64; gx < w; gx += 64) {
        draw_line(mem_dc, gx, TOP_BAR_H, gx, h, COL_GRID_FAINT, 1);
    }
    for (int gy = TOP_BAR_H + (oy % 64) - 64; gy < h; gy += 64) {
        if (gy >= TOP_BAR_H) draw_line(mem_dc, 0, gy, w, gy, COL_GRID_FAINT, 1);
    }

    int stripe_x = w - 250 + (int)(g_anim_mx * 36.0f);
    draw_line(mem_dc, stripe_x, TOP_BAR_H, stripe_x - 210, h, COL_PURPLE_DIM, 2);
    draw_line(mem_dc, stripe_x + 18, TOP_BAR_H, stripe_x - 192, h, COL_LN4_DIM, 2);

    int top_y = TOP_BAR_H + 28;
    SelectObject(mem_dc, g_mono_bold);
    SetTextColor(mem_dc, COL_LN4);
    RECT tag1 = { pad_x, top_y, pad_x + 560, top_y + 20 };
    DrawTextA(mem_dc, "PURELY HARD CODED IN RAW LOW LEVEL C", -1, &tag1, DT_LEFT | DT_SINGLELINE);

    SelectObject(mem_dc, g_display_xl);
    SetTextColor(mem_dc, COL_CHALK);
    TextOutA(mem_dc, pad_x - 4, top_y + 26, "DIET", 4);
    SetTextColor(mem_dc, COL_PURPLE);
    TextOutA(mem_dc, pad_x - 4, top_y + 116, "CHROME.", 7);

    SelectObject(mem_dc, g_mono_md);
    SetTextColor(mem_dc, COL_MUTED);
    RECT sub_rc = { pad_x, top_y + 228, pad_x + 620, top_y + 252 };
    DrawTextA(mem_dc, "BROWSERS ARE RAM HUNGRY , SO MAKING SURE THEY STARVE", -1, &sub_rc, DT_LEFT | DT_SINGLELINE);

    if (w >= 860) {
        int pw = 320;
        int px = w - pad_x - pw;
        int py = top_y + 26;
        RECT panel = { px, py, px + pw, py + 224 };
        draw_box(mem_dc, panel, COL_SURFACE, COL_GRID);

        RECT bar_l = { px, py, px + pw / 2, py + 3 };
        RECT bar_r = { px + pw / 2, py, px + pw, py + 3 };
        HBRUSH bl = CreateSolidBrush(COL_LN4);
        HBRUSH br = CreateSolidBrush(COL_PURPLE);
        FillRect(mem_dc, &bar_l, bl);
        FillRect(mem_dc, &bar_r, br);
        DeleteObject(bl); DeleteObject(br);

        SelectObject(mem_dc, g_mono_sm);
        SetTextColor(mem_dc, COL_MUTED);
        RECT plbl = { px + 18, py + 16, px + pw - 18, py + 34 };
        DrawTextA(mem_dc, "LIVE MEMORY TELEMETRY // WORKING SET", -1, &plbl, DT_LEFT | DT_SINGLELINE);

        char ram_big[32];
        snprintf(ram_big, sizeof(ram_big), "%.1f MB", get_ram_mb());
        SelectObject(mem_dc, g_display_num);
        SetTextColor(mem_dc, COL_LN4);
        RECT rnum = { px + 16, py + 36, px + pw - 16, py + 94 };
        DrawTextA(mem_dc, ram_big, -1, &rnum, DT_LEFT | DT_SINGLELINE);

        SelectObject(mem_dc, g_mono_sm);
        SetTextColor(mem_dc, COL_PURPLE_HOT);
        RECT vs_rc = { px + 18, py + 94, px + pw - 18, py + 114 };
        DrawTextA(mem_dc, "VS CHROME AVG ~950 MB  [-98%]", -1, &vs_rc, DT_LEFT | DT_SINGLELINE);

        RECT gbox = { px + 18, py + 124, px + pw - 18, py + 202 };
        draw_box(mem_dc, gbox, COL_CARBON, COL_GRID);

        if (g_ram_hist_count >= 2) {
            double max_v = 40.0;
            for (int i = 0; i < g_ram_hist_count; i++) {
                if (g_ram_hist[i] > max_v) max_v = g_ram_hist[i] * 1.25;
            }
            int gw = (gbox.right - gbox.left) - 8;
            int gh = (gbox.bottom - gbox.top) - 12;
            HPEN spen = CreatePen(PS_SOLID, 2, COL_PURPLE);
            HPEN op   = (HPEN)SelectObject(mem_dc, spen);
            for (int i = 0; i < g_ram_hist_count; i++) {
                int sx = gbox.left + 4 + (int)((double)i / (double)(RAM_HIST_LEN - 1) * gw);
                int sy = gbox.bottom - 6 - (int)(g_ram_hist[i] / max_v * gh);
                if (i == 0) MoveToEx(mem_dc, sx, sy, NULL);
                else        LineTo(mem_dc, sx, sy);
            }
            SelectObject(mem_dc, op);
            DeleteObject(spen);
        }
    }

    SelectObject(mem_dc, g_mono_sm);
    SetTextColor(mem_dc, COL_MUTED);
    RECT hint = { g_rc_home_box.left, g_rc_home_box.top - 22, g_rc_home_go.right, g_rc_home_box.top - 4 };
    DrawTextA(mem_dc, "COMMAND // ENTER URL, YOUTUBE/X/IG LINK, OR SEARCH  (RIGHT-CLICK TO PASTE)", -1, &hint, DT_LEFT | DT_SINGLELINE);

    draw_box(mem_dc, g_rc_home_box, COL_SURFACE, COL_PURPLE);

    bool go_hov = (g_hover_ui == 12);
    draw_box(mem_dc, g_rc_home_go, go_hov ? COL_PURPLE : COL_LN4, go_hov ? COL_PURPLE : COL_LN4);
    SelectObject(mem_dc, g_mono_bold);
    SetTextColor(mem_dc, COL_CARBON);
    DrawTextA(mem_dc, "LAUNCH ->", -1, &g_rc_home_go, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    const char *names[4] = { "YOUTUBE", "HACKER NEWS", "X VIDEO", "IG REELS" };
    for (int i = 0; i < 4; i++) {
        RECT r = g_rc_short[i];
        bool hov = (g_hover_ui == 13 + i);
        draw_box(mem_dc, r, hov ? COL_ELEVATED : COL_SURFACE, hov ? COL_LN4 : COL_GRID);
        draw_app_logo(mem_dc, i, r.left + 28, (r.top + r.bottom) / 2);

        SelectObject(mem_dc, g_mono_bold);
        SetTextColor(mem_dc, hov ? COL_LN4 : COL_CHALK);
        RECT lbl = { r.left + 52, r.top, r.right - 10, r.bottom };
        DrawTextA(mem_dc, names[i], -1, &lbl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
}

static void paint_hn_page(HDC mem_dc, int w, int h) {
    int scroll_y = g_tabs[g_active_tab].scroll_y;
    int sheet_w  = (w > 1060) ? 960 : (w - 40);
    if (sheet_w < 360) sheet_w = 360;
    int sx = (w - SCROLLBAR_W - sheet_w) / 2;
    if (sx < 12) sx = 12;

    RECT sheet = { sx, TOP_BAR_H + 10 - scroll_y, sx + sheet_w, g_hn_content_h - scroll_y };
    HBRUSH sbr = CreateSolidBrush(COL_HN_BG);
    FillRect(mem_dc, &sheet, sbr);
    DeleteObject(sbr);

    int hy = TOP_BAR_H + 10 - scroll_y;
    RECT hbar = { sx, hy, sx + sheet_w, hy + 30 };
    if (hbar.bottom >= TOP_BAR_H && hbar.top <= h) {
        HBRUSH obr = CreateSolidBrush(COL_HN_ORANGE);
        FillRect(mem_dc, &hbar, obr);
        DeleteObject(obr);

        RECT ybox = { sx + 6, hy + 5, sx + 26, hy + 25 };
        draw_box(mem_dc, ybox, COL_HN_ORANGE, RGB(255, 255, 255));
        SelectObject(mem_dc, g_hn_bold_f);
        SetTextColor(mem_dc, RGB(255, 255, 255));
        DrawTextA(mem_dc, "Y", 1, &ybox, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        SetTextColor(mem_dc, COL_HN_INK);
        RECT htitle = { sx + 34, hy, sx + 160, hy + 30 };
        DrawTextA(mem_dc, "Hacker News", -1, &htitle, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        SelectObject(mem_dc, g_hn_sub_f);
        RECT hnav = { sx + 158, hy, sx + sheet_w - 10, hy + 30 };
        DrawTextA(mem_dc, "new  |  past  |  comments  |  ask  |  show  |  jobs  |  submit", -1, &hnav, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    int y = TOP_BAR_H + 52;
    for (int i = 0; i < g_hn_count; i++) {
        HnStory *st = &g_hn_stories[i];
        int sy = y - scroll_y;

        st->rc_title    = (RECT){ sx + 54, y, sx + sheet_w - 18, y + 22 };
        st->rc_comments = (RECT){ sx + 54, y + 22, sx + sheet_w - 18, y + 40 };

        if (sy + 48 >= TOP_BAR_H && sy <= h) {
            SelectObject(mem_dc, g_hn_title_f);
            SetTextColor(mem_dc, COL_HN_SUB);
            RECT rrc = { sx + 6, sy, sx + 34, sy + 22 };
            DrawTextA(mem_dc, st->rank, -1, &rrc, DT_RIGHT | DT_SINGLELINE);

            POINT tri[3] = { { sx + 43, sy + 5 }, { sx + 38, sy + 13 }, { sx + 48, sy + 13 } };
            HBRUSH gb = CreateSolidBrush(COL_HN_SUB);
            HPEN   gp = CreatePen(PS_SOLID, 1, COL_HN_SUB);
            HBRUSH ob = (HBRUSH)SelectObject(mem_dc, gb);
            HPEN   op = (HPEN)SelectObject(mem_dc, gp);
            Polygon(mem_dc, tri, 3);
            SelectObject(mem_dc, ob); SelectObject(mem_dc, op);
            DeleteObject(gb); DeleteObject(gp);

            SetTextColor(mem_dc, COL_HN_INK);
            wchar_t wtitle[256];
            int wlen = MultiByteToWideChar(CP_UTF8, 0, st->title, -1, wtitle, 256);
            RECT trc = { sx + 54, sy, sx + sheet_w - 18, sy + 22 };
            if (wlen > 0) DrawTextW(mem_dc, wtitle, -1, &trc, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

            SelectObject(mem_dc, g_hn_sub_f);
            SetTextColor(mem_dc, COL_HN_SUB);
            char meta[320];
            if (st->site[0] != '\0') snprintf(meta, sizeof(meta), "%s   %s", st->site, st->sub);
            else                     str_copy(meta, sizeof(meta), st->sub);
            RECT src = { sx + 54, sy + 22, sx + sheet_w - 18, sy + 40 };
            DrawTextA(mem_dc, meta, -1, &src, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        y += 50;
    }
}

static void paint_video_bezel(HDC mem_dc, Tab *t) {
    draw_box(mem_dc, g_rc_vid_bezel, COL_SURFACE, COL_GRID);

    double pos  = video_get_position();
    double dur  = video_get_duration();
    double frac = (dur > 0.0) ? (pos / dur) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;

    int bar_cy = (g_rc_vid_scrub.top + g_rc_vid_scrub.bottom) / 2;
    int bar_h  = (g_hover_ui == 16 || g_scrubbing) ? 6 : 4;
    RECT trk = { g_rc_vid_scrub.left, bar_cy - bar_h / 2, g_rc_vid_scrub.right, bar_cy + bar_h / 2 };
    HBRUSH tbr = CreateSolidBrush(COL_SCRUB_TRK);
    FillRect(mem_dc, &trk, tbr);
    DeleteObject(tbr);

    int fill_x = g_rc_vid_scrub.left + (int)((double)(g_rc_vid_scrub.right - g_rc_vid_scrub.left) * frac);
    if (fill_x > g_rc_vid_scrub.left) {
        RECT fill_rc = { g_rc_vid_scrub.left, trk.top, fill_x, trk.bottom };
        HBRUSH fbr = CreateSolidBrush(COL_PURPLE);
        FillRect(mem_dc, &fill_rc, fbr);
        DeleteObject(fbr);
    }

    int r = (g_hover_ui == 16 || g_scrubbing) ? 6 : 4;
    RECT knob = { fill_x - r, bar_cy - r, fill_x + r, bar_cy + r };
    draw_box(mem_dc, knob, COL_LN4, COL_PURPLE);

    SelectObject(mem_dc, g_mono_bold);

    bool p_hov = (g_hover_ui == 6);
    draw_box(mem_dc, g_rc_vid_pause, p_hov ? COL_LN4 : COL_PURPLE, p_hov ? COL_LN4 : COL_PURPLE);
    SetTextColor(mem_dc, COL_CARBON);
    DrawTextA(mem_dc, video_is_playing() ? "|| PAUSE" : "> PLAY", -1, &g_rc_vid_pause, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool m_hov = (g_hover_ui == 7);
    draw_box(mem_dc, g_rc_vid_mute, m_hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
    SetTextColor(mem_dc, m_hov ? COL_CARBON : COL_CHALK);
    DrawTextA(mem_dc, video_is_muted() ? "UNMUTE" : "MUTE", -1, &g_rc_vid_mute, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    char t_pos[16], t_dur[16], t_label[40];
    format_time(pos, t_pos, sizeof(t_pos));
    format_time(dur, t_dur, sizeof(t_dur));
    snprintf(t_label, sizeof(t_label), "%s / %s", t_pos, t_dur);
    SelectObject(mem_dc, g_mono_md);
    SetTextColor(mem_dc, COL_MUTED);
    RECT time_rc = { g_rc_vid_mute.right + 14, g_rc_vid_mute.top, g_rc_vid_speed.left - 10, g_rc_vid_mute.bottom };
    DrawTextA(mem_dc, t_label, -1, &time_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(mem_dc, g_mono_bold);

    char spd[16];
    snprintf(spd, sizeof(spd), "%.2gX", SPEEDS[g_speed_idx]);
    bool s_hov = (g_hover_ui == 8);
    draw_box(mem_dc, g_rc_vid_speed, s_hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
    SetTextColor(mem_dc, s_hov ? COL_CARBON : COL_CHALK);
    DrawTextA(mem_dc, spd, -1, &g_rc_vid_speed, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    char qual[32];
    if (t->selected_qual < 0) {
        snprintf(qual, sizeof(qual), "AUTO %s",
                 t->video_meta.qual_count > 0 ? t->video_meta.quals[0].label : "");
    } else if (t->selected_qual < t->video_meta.qual_count) {
        snprintf(qual, sizeof(qual), "%s ^", t->video_meta.quals[t->selected_qual].label);
    } else {
        snprintf(qual, sizeof(qual), "AUTO ^");
    }
    bool q_hov = (g_hover_ui == 9 || g_qual_popup != NULL);
    draw_box(mem_dc, g_rc_vid_qual, q_hov ? COL_LN4 : COL_ELEVATED, COL_PURPLE);
    SetTextColor(mem_dc, q_hov ? COL_CARBON : COL_CHALK);
    DrawTextA(mem_dc, qual, -1, &g_rc_vid_qual, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool f_hov = (g_hover_ui == 10);
    draw_box(mem_dc, g_rc_vid_fs, f_hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
    SetTextColor(mem_dc, f_hov ? COL_CARBON : COL_CHALK);
    DrawTextA(mem_dc, g_fullscreen ? "EXIT FS" : "FULLSCREEN", -1, &g_rc_vid_fs, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);

    RECT rc;
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        EndPaint(hwnd, &ps);
        return;
    }

    compute_scrollbar_rects(hwnd);

    if (!g_back_dc || g_back_w != w || g_back_h != h) {
        if (g_back_bmp) DeleteObject(g_back_bmp);
        if (g_back_dc)  DeleteDC(g_back_dc);
        g_back_dc  = CreateCompatibleDC(hdc);
        g_back_bmp = CreateCompatibleBitmap(hdc, w, h);
        SelectObject(g_back_dc, g_back_bmp);
        g_back_w = w;
        g_back_h = h;
    }
    HDC mem_dc = g_back_dc;

    HBRUSH bg = CreateSolidBrush(COL_CARBON);
    FillRect(mem_dc, &rc, bg);
    DeleteObject(bg);

    SetBkMode(mem_dc, TRANSPARENT);
    SetStretchBltMode(mem_dc, HALFTONE);

    HFONT old_font = (HFONT)SelectObject(mem_dc, g_fonts[FONT_BODY]);
    Tab *active_t = &g_tabs[g_active_tab];

    if (g_is_loading) {
        int top_offset = g_fullscreen ? 0 : TOP_BAR_H;
        int cx = w / 2;
        int cy = top_offset + (h - top_offset) / 2;
        RECT card = { cx - 260, cy - 42, cx + 260, cy + 42 };
        draw_box(mem_dc, card, COL_SURFACE, COL_GRID);

        SelectObject(mem_dc, g_mono_bold);
        SetTextColor(mem_dc, COL_LN4);
        RECT st_rc = { card.left + 18, card.top + 16, card.right - 18, card.top + 38 };
        DrawTextA(mem_dc, g_load_status, -1, &st_rc, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

        RECT trk = { card.left + 18, card.top + 52, card.right - 18, card.top + 58 };
        HBRUSH tbr = CreateSolidBrush(COL_GRID);
        FillRect(mem_dc, &trk, tbr);
        DeleteObject(tbr);

        int tw = trk.right - trk.left;
        int seg = tw / 3;
        int pos = (g_load_phase * 7) % (tw + seg) - seg;
        int x1 = trk.left + (pos < 0 ? 0 : pos);
        int x2 = trk.left + ((pos + seg > tw) ? tw : (pos + seg));
        if (x2 > x1) {
            RECT fill = { x1, trk.top, x2, trk.bottom };
            HBRUSH fbr = CreateSolidBrush(COL_PURPLE);
            FillRect(mem_dc, &fill, fbr);
            DeleteObject(fbr);
        }
    } else if (active_t->is_home) {
        paint_home_page(mem_dc, w, h);
    } else if (active_t->is_video) {
        if (active_t->video_meta.error[0] != '\0') {
            RECT err_box = { 60, TOP_BAR_H + 40, w - 60, TOP_BAR_H + 130 };
            draw_box(mem_dc, err_box, COL_SURFACE, COL_PURPLE);
            SelectObject(mem_dc, g_mono_bold);
            SetTextColor(mem_dc, COL_CHALK);
            RECT inner = { err_box.left + 20, err_box.top + 20, err_box.right - 20, err_box.bottom - 20 };
            DrawTextA(mem_dc, active_t->video_meta.error, -1, &inner, DT_LEFT | DT_WORDBREAK);
        } else {
            paint_video_bezel(mem_dc, active_t);
            if (!g_fullscreen) {
                SelectObject(mem_dc, g_fonts[FONT_H2]);
                SetTextColor(mem_dc, COL_CHALK);
                RECT title_rc = { g_rc_vid_bezel.left, g_rc_vid_bezel.bottom + 14, g_rc_vid_bezel.right, g_rc_vid_bezel.bottom + 46 };
                wchar_t wtitle[256];
                if (MultiByteToWideChar(CP_UTF8, 0, active_t->title, -1, wtitle, 256) > 0) {
                    DrawTextW(mem_dc, wtitle, -1, &title_rc, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
                }

                SelectObject(mem_dc, g_mono_sm);
                SetTextColor(mem_dc, COL_MUTED);
                char sub[256];
                snprintf(sub, sizeof(sub), "%s  //  CLICK VIDEO: PAUSE  //  DRAG PURPLE BAR OR ARROWS: SEEK  //  F: FULLSCREEN",
                         active_t->video_meta.channel);
                RECT ch_rc = { g_rc_vid_bezel.left, g_rc_vid_bezel.bottom + 48, g_rc_vid_bezel.right, g_rc_vid_bezel.bottom + 68 };
                DrawTextA(mem_dc, sub, -1, &ch_rc, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
        }
    } else if (active_t->is_hn) {
        paint_hn_page(mem_dc, w, h);
    } else {
        FontStyle active_style = FONT_BODY;
        HDC img_dc = CreateCompatibleDC(mem_dc);
        int scroll_y = active_t->scroll_y;

        for (uint32_t i = 0; i < g_dl.count; i++) {
            const LayoutItem *it = &g_dl.items[i];
            int screen_y = it->y - scroll_y;
            if (screen_y + it->h < TOP_BAR_H) continue;
            if (screen_y > h) break;

            if (it->type == ITEM_HR) {
                draw_line(mem_dc, it->x, screen_y, it->x + it->w, screen_y, COL_GRID, 1);
                continue;
            }

            if (it->type == ITEM_IMAGE) {
                void *hbmp_ptr = NULL;
                int src_w = 0, src_h = 0;
                if (image_get_bitmap(it->image_id, &hbmp_ptr, &src_w, &src_h)) {
                    RECT frame = { it->x - 1, screen_y - 1, it->x + it->w + 1, screen_y + it->h + 1 };
                    draw_box(mem_dc, frame, COL_CARBON, COL_GRID);
                    HBITMAP prev = (HBITMAP)SelectObject(img_dc, (HBITMAP)hbmp_ptr);
                    StretchBlt(mem_dc, it->x, screen_y, it->w, it->h,
                               img_dc, 0, 0, src_w, src_h, SRCCOPY);
                    SelectObject(img_dc, prev);
                }
                continue;
            }

            if (it->style != active_style) {
                SelectObject(mem_dc, g_fonts[it->style]);
                active_style = it->style;
            }

            if (it->href.len > 0)            SetTextColor(mem_dc, COL_PURPLE_HOT);
            else if (it->style == FONT_MONO) SetTextColor(mem_dc, COL_MUTED);
            else                             SetTextColor(mem_dc, COL_CHALK);

            wchar_t wbuf[2048];
            int wlen = MultiByteToWideChar(CP_UTF8, 0, it->text, it->text_len, wbuf, 2048);
            if (wlen > 0) TextOutW(mem_dc, it->x, screen_y, wbuf, wlen);
        }
        DeleteDC(img_dc);
    }

    if (!g_is_loading && !active_t->is_home && !active_t->is_video) {
        HBRUSH trk_br = CreateSolidBrush(COL_SURFACE);
        FillRect(mem_dc, &g_rc_sb_track, trk_br);
        DeleteObject(trk_br);
        draw_line(mem_dc, g_rc_sb_track.left, TOP_BAR_H, g_rc_sb_track.left, h, COL_GRID, 1);
        if (!IsRectEmpty(&g_rc_sb_thumb)) {
            COLORREF thumb_col = (g_dragging_sb || g_hover_ui == 4) ? COL_LN4 : COL_PURPLE;
            HBRUSH th_br = CreateSolidBrush(thumb_col);
            FillRect(mem_dc, &g_rc_sb_thumb, th_br);
            DeleteObject(th_br);
        }

        if (g_autoscroll) {
            RECT ar = { g_auto_x - 14, g_auto_y - 14, g_auto_x + 14, g_auto_y + 14 };
            draw_box(mem_dc, ar, COL_SURFACE, COL_LN4);
            RECT dot = { g_auto_x - 3, g_auto_y - 3, g_auto_x + 3, g_auto_y + 3 };
            HBRUSH dbr = CreateSolidBrush(COL_LN4);
            FillRect(mem_dc, &dot, dbr);
            DeleteObject(dbr);
        }
    }

    if (!g_fullscreen) {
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
            snprintf(label, sizeof(label), "%02d // %s", i + 1, g_tabs[i].title);
            SetTextColor(mem_dc, active ? COL_CHALK : COL_MUTED);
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

        RECT addr_bar = { 0, TAB_BAR_H, w, TOP_BAR_H };
        HBRUSH addr_br = CreateSolidBrush(COL_SURFACE);
        FillRect(mem_dc, &addr_bar, addr_br);
        DeleteObject(addr_br);
        draw_line(mem_dc, 0, TOP_BAR_H - 1, w, TOP_BAR_H - 1, COL_GRID, 1);

        if (g_is_loading) {
            int seg = w / 4;
            int pos = (g_load_phase * 12) % (w + seg) - seg;
            RECT bar = { (pos < 0 ? 0 : pos), TOP_BAR_H - 3, (pos + seg > w ? w : pos + seg), TOP_BAR_H };
            HBRUSH lbr = CreateSolidBrush(COL_LN4);
            FillRect(mem_dc, &bar, lbr);
            DeleteObject(lbr);
        }

        SelectObject(mem_dc, g_mono_bold);

        bool can_back = (active_t->history_count > 0);
        bool b_hov = (g_hover_ui == 1 && can_back);
        draw_box(mem_dc, g_rc_back, b_hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
        SetTextColor(mem_dc, b_hov ? COL_CARBON : (can_back ? COL_CHALK : RGB(62, 62, 72)));
        DrawTextA(mem_dc, "<", 1, &g_rc_back, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        bool h_hov = (g_hover_ui == 11);
        draw_box(mem_dc, g_rc_home_btn, h_hov ? COL_LN4 : COL_ELEVATED, COL_GRID);
        SetTextColor(mem_dc, h_hov ? COL_CARBON : COL_CHALK);
        DrawTextA(mem_dc, "HOME", 4, &g_rc_home_btn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        draw_box(mem_dc, g_rc_url_box, COL_SURFACE, COL_GRID);

        bool go_hov = (g_hover_ui == 2);
        draw_box(mem_dc, g_rc_go, go_hov ? COL_PURPLE : COL_LN4, go_hov ? COL_PURPLE : COL_LN4);
        SetTextColor(mem_dc, COL_CARBON);
        DrawTextA(mem_dc, "GO ->", 5, &g_rc_go, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        draw_box(mem_dc, g_rc_badge, COL_CARBON, COL_GRID);
        RECT dot = { g_rc_badge.left + 10, (g_rc_badge.top + g_rc_badge.bottom) / 2 - 3,
                     g_rc_badge.left + 16, (g_rc_badge.top + g_rc_badge.bottom) / 2 + 3 };
        HBRUSH dbr = CreateSolidBrush(COL_LN4);
        FillRect(mem_dc, &dot, dbr);
        DeleteObject(dbr);

        SetTextColor(mem_dc, COL_CHALK);
        char badge[64];
        snprintf(badge, sizeof(badge), "%02dT  //  %.1f MB", g_tab_count, get_ram_mb());
        RECT badge_txt = { g_rc_badge.left + 24, g_rc_badge.top, g_rc_badge.right - 6, g_rc_badge.bottom };
        DrawTextA(mem_dc, badge, -1, &badge_txt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        if (g_hover_url[0] != '\0') {
            SelectObject(mem_dc, g_mono_sm);
            RECT pill = { 0, h - 24, (w > 640 ? 640 : w - 16), h };
            draw_box(mem_dc, pill, COL_SURFACE, COL_GRID);
            SetTextColor(mem_dc, COL_LN4);
            RECT text_rc = { pill.left + 10, pill.top, pill.right - 10, pill.bottom };
            DrawTextA(mem_dc, g_hover_url, -1, &text_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    }

    SelectObject(mem_dc, old_font);
    BitBlt(hdc, 0, 0, w, h, mem_dc, 0, 0, SRCCOPY);
    EndPaint(hwnd, &ps);
}

static const char *hn_hit_test(int doc_x, int doc_y) {
    POINT pt = { doc_x, doc_y };
    for (int i = 0; i < g_hn_count; i++) {
        if (PtInRect(&g_hn_stories[i].rc_title, pt) && g_hn_stories[i].href[0] != '\0') {
            return g_hn_stories[i].href;
        }
        if (PtInRect(&g_hn_stories[i].rc_comments, pt) && g_hn_stories[i].comments_href[0] != '\0') {
            return g_hn_stories[i].comments_href;
        }
    }
    return NULL;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_LOAD_DONE:
            handle_load_done(hwnd, (LoadResult *)lParam);
            return 0;

        case WM_CTLCOLOREDIT: {
            HDC edit_dc = (HDC)wParam;
            SetTextColor(edit_dc, COL_CHALK);
            SetBkColor(edit_dc, COL_SURFACE);
            return (LRESULT)g_edit_brush;
        }

        case WM_SIZE:
            close_qual_popup();
            if (g_url_edit) {
                layout_chrome_controls(hwnd);
                relayout(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_MOUSEMOVE: {
            int mx = (int)(short)LOWORD(lParam);
            int my = (int)(short)HIWORD(lParam);
            POINT pt = { mx, my };
            g_mouse_x = mx;
            g_mouse_y = my;

            if (g_scrubbing) { seek_from_mouse_x(mx); return 0; }
            if (g_dragging_sb) { scroll_from_thumb_y(hwnd, my - g_drag_offset); return 0; }
            if (g_pan_dragging) {
                g_tabs[g_active_tab].scroll_y = g_pan_start_scroll - (my - g_pan_start_y);
                clamp_scroll(hwnd);
                g_scroll_target_y = g_tabs[g_active_tab].scroll_y;
                g_scroll_curr_f   = (float)g_scroll_target_y;
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }

            Tab *t = &g_tabs[g_active_tab];
            int new_ui = 0;
            if (!g_is_loading && t->is_video) {
                if      (PtInRect(&g_rc_vid_scrub, pt)) new_ui = 16;
                else if (PtInRect(&g_rc_vid_pause, pt)) new_ui = 6;
                else if (PtInRect(&g_rc_vid_mute, pt))  new_ui = 7;
                else if (PtInRect(&g_rc_vid_speed, pt)) new_ui = 8;
                else if (PtInRect(&g_rc_vid_qual, pt))  new_ui = 9;
                else if (PtInRect(&g_rc_vid_fs, pt))    new_ui = 10;
            } else if (!g_is_loading && t->is_home) {
                if (PtInRect(&g_rc_home_go, pt)) new_ui = 12;
                else {
                    for (int i = 0; i < 4; i++) {
                        if (PtInRect(&g_rc_short[i], pt)) { new_ui = 13 + i; break; }
                    }
                }
            }
            if (new_ui == 0 && !g_fullscreen) {
                if      (PtInRect(&g_rc_back, pt))     new_ui = 1;
                else if (PtInRect(&g_rc_home_btn, pt)) new_ui = 11;
                else if (PtInRect(&g_rc_go, pt))       new_ui = 2;
                else if (!g_is_loading && !t->is_video && !t->is_home && PtInRect(&g_rc_sb_thumb, pt)) new_ui = 4;
                else if (my < TAB_BAR_H && g_tab_count < MAX_TABS) {
                    RECT rc;
                    GetClientRect(hwnd, &rc);
                    int tw = get_tab_width(rc.right - rc.left);
                    int plus_x = g_tab_count * tw;
                    if (mx >= plus_x && mx <= plus_x + 34) new_ui = 5;
                }
            }

            bool need_paint = (new_ui != g_hover_ui);
            g_hover_ui = new_ui;

            char new_hover[2048] = "";
            if (!g_is_loading && !t->is_video && !t->is_home && my > TOP_BAR_H && mx < g_rc_sb_track.left) {
                if (t->is_hn) {
                    const char *hurl = hn_hit_test(mx, my + t->scroll_y);
                    if (hurl) str_copy(new_hover, sizeof(new_hover), hurl);
                } else {
                    const LayoutItem *hit = layout_hit_test(&g_dl, mx, my + t->scroll_y);
                    if (hit) url_resolve(t->url, hit->href, new_hover, sizeof(new_hover));
                }
            }
            if (strcmp(new_hover, g_hover_url) != 0) {
                str_copy(g_hover_url, sizeof(g_hover_url), new_hover);
                need_paint = true;
            }
            if (need_paint) InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                if (g_autoscroll) { SetCursor(LoadCursor(NULL, IDC_SIZEALL)); return TRUE; }
                if (g_hover_url[0] != '\0' || g_hover_ui != 0) { SetCursor(LoadCursor(NULL, IDC_HAND)); return TRUE; }
            }
            break;

        case WM_LBUTTONDOWN: {
            int mx = (int)(short)LOWORD(lParam);
            int my = (int)(short)HIWORD(lParam);
            POINT pt = { mx, my };
            SetFocus(hwnd);

            if (g_autoscroll) { stop_autoscroll(hwnd); return 0; }
            Tab *t = &g_tabs[g_active_tab];

            if (!g_is_loading && t->is_video) {
                if (PtInRect(&g_rc_vid_qual, pt)) {
                    open_qual_popup(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                close_qual_popup();
                if (PtInRect(&g_rc_vid_scrub, pt)) { g_scrubbing = true; SetCapture(hwnd); seek_from_mouse_x(mx); return 0; }
                if (PtInRect(&g_rc_vid_pause, pt)) { video_toggle_pause(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (PtInRect(&g_rc_vid_mute, pt))  { video_toggle_mute();  InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (PtInRect(&g_rc_vid_speed, pt)) {
                    g_speed_idx = (g_speed_idx + 1) % (int)(sizeof(SPEEDS) / sizeof(SPEEDS[0]));
                    video_set_rate(SPEEDS[g_speed_idx]);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
                if (PtInRect(&g_rc_vid_fs, pt)) { toggle_fullscreen(hwnd); return 0; }
            }
            close_qual_popup();

            if (g_fullscreen) return 0;

            if (my < TAB_BAR_H) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                int tw = get_tab_width(rc.right - rc.left);
                for (int i = 0; i < g_tab_count; i++) {
                    int tx = i * tw;
                    if (mx >= tx && mx <= tx + tw) {
                        if (g_tab_count > 1 && mx >= tx + tw - 22) close_tab(hwnd, i);
                        else switch_tab(hwnd, i);
                        return 0;
                    }
                }
                int plus_x = g_tab_count * tw;
                if (g_tab_count < MAX_TABS && mx >= plus_x && mx <= plus_x + 34) {
                    open_new_tab(hwnd, "diet://home", false);
                }
                return 0;
            }

            if (PtInRect(&g_rc_back, pt)) {
                if (t->history_count > 0) {
                    char prev[512];
                    str_copy(prev, sizeof(prev), t->history[--t->history_count]);
                    navigate_to(hwnd, prev, false);
                }
                return 0;
            }
            if (PtInRect(&g_rc_home_btn, pt)) { navigate_to(hwnd, "diet://home", true); return 0; }
            if (PtInRect(&g_rc_go, pt))       { navigate_from_edit(hwnd, g_url_edit); return 0; }
            if (PtInRect(&g_rc_url_box, pt))  { SetFocus(g_url_edit); return 0; }

            if (g_is_loading) return 0;

            if (t->is_home) {
                if (PtInRect(&g_rc_home_box, pt)) { SetFocus(g_home_edit); return 0; }
                if (PtInRect(&g_rc_home_go, pt))  { navigate_from_edit(hwnd, g_home_edit); return 0; }
                if (PtInRect(&g_rc_short[0], pt)) { navigate_to(hwnd, "https://www.youtube.com/watch?v=dQw4w9WgXcQ", true); return 0; }
                if (PtInRect(&g_rc_short[1], pt)) { navigate_to(hwnd, "https://news.ycombinator.com", true); return 0; }
                if (PtInRect(&g_rc_short[2], pt)) { SetWindowTextA(g_home_edit, "https://x.com/"); SetFocus(g_home_edit); SendMessageA(g_home_edit, EM_SETSEL, 14, 14); return 0; }
                if (PtInRect(&g_rc_short[3], pt)) { SetWindowTextA(g_home_edit, "https://www.instagram.com/reel/"); SetFocus(g_home_edit); SendMessageA(g_home_edit, EM_SETSEL, 31, 31); return 0; }
                return 0;
            }

            if (!t->is_video && PtInRect(&g_rc_sb_track, pt) && !IsRectEmpty(&g_rc_sb_thumb)) {
                if (PtInRect(&g_rc_sb_thumb, pt)) {
                    g_dragging_sb = true;
                    g_drag_offset = my - g_rc_sb_thumb.top;
                    SetCapture(hwnd);
                } else {
                    int half_thumb = (g_rc_sb_thumb.bottom - g_rc_sb_thumb.top) / 2;
                    scroll_from_thumb_y(hwnd, my - half_thumb);
                }
                return 0;
            }

            if (!t->is_video && my > TOP_BAR_H && mx < g_rc_sb_track.left) {
                if (t->is_hn) {
                    const char *hurl = hn_hit_test(mx, my + t->scroll_y);
                    if (hurl) { navigate_to(hwnd, hurl, true); return 0; }
                } else {
                    const LayoutItem *hit = layout_hit_test(&g_dl, mx, my + t->scroll_y);
                    if (hit) {
                        char resolved[2048];
                        if (url_resolve(t->url, hit->href, resolved, sizeof(resolved))) {
                            navigate_to(hwnd, resolved, true);
                        }
                        return 0;
                    }
                }
                g_pan_dragging     = true;
                g_pan_start_y      = my;
                g_pan_start_scroll = t->scroll_y;
                SetCapture(hwnd);
            }
            return 0;
        }

        case WM_LBUTTONUP:
            if (g_scrubbing || g_dragging_sb || g_pan_dragging) {
                g_scrubbing    = false;
                g_dragging_sb  = false;
                g_pan_dragging = false;
                ReleaseCapture();
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_MBUTTONDOWN: {
            int mx = (int)(short)LOWORD(lParam);
            int my = (int)(short)HIWORD(lParam);
            if (g_autoscroll) { stop_autoscroll(hwnd); return 0; }
            Tab *t = &g_tabs[g_active_tab];
            if (!g_is_loading && !t->is_video && !t->is_home && my > TOP_BAR_H && mx < g_rc_sb_track.left) {
                if (t->is_hn && g_tab_count < MAX_TABS) {
                    const char *hurl = hn_hit_test(mx, my + t->scroll_y);
                    if (hurl) { open_new_tab(hwnd, hurl, false); return 0; }
                } else {
                    const LayoutItem *hit = layout_hit_test(&g_dl, mx, my + t->scroll_y);
                    if (hit && g_tab_count < MAX_TABS) {
                        char resolved[2048];
                        if (url_resolve(t->url, hit->href, resolved, sizeof(resolved))) {
                            open_new_tab(hwnd, resolved, false);
                        }
                        return 0;
                    }
                }
                g_autoscroll = true;
                g_auto_x     = mx;
                g_auto_y     = my;
                g_mouse_y    = my;
                SetTimer(hwnd, TIMER_AUTOSCROLL, 8, NULL);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_MOUSEWHEEL: {
            Tab *t = &g_tabs[g_active_tab];
            if (g_is_loading || t->is_video || t->is_home) return 0;
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (!g_scroll_anim) {
                g_scroll_target_y = t->scroll_y;
                g_scroll_curr_f   = (float)t->scroll_y;
            }
            g_scroll_target_y -= (delta * 3) / 4;
            int max_s = get_max_scroll(hwnd);
            if (g_scroll_target_y < 0) g_scroll_target_y = 0;
            if (g_scroll_target_y > max_s) g_scroll_target_y = max_s;
            g_scroll_anim = true;
            SetTimer(hwnd, TIMER_SCROLL_ANIM, 8, NULL);
            return 0;
        }

        case WM_KEYDOWN: {
            if (wParam == VK_ESCAPE) {
                if (g_qual_popup) { close_qual_popup(); return 0; }
                if (g_fullscreen) { toggle_fullscreen(hwnd); return 0; }
                if (g_autoscroll) { stop_autoscroll(hwnd);   return 0; }
            }
            Tab *t = &g_tabs[g_active_tab];
            if (!g_is_loading && t->is_video) {
                if (wParam == VK_SPACE || wParam == 'K') { video_toggle_pause(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wParam == 'M') { video_toggle_mute(); InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wParam == 'F') { toggle_fullscreen(hwnd); return 0; }
                if (wParam == VK_RIGHT) { double np = video_get_position() + 5.0; video_seek(np); t->video_pos = np; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wParam == VK_LEFT)  { double np = video_get_position() - 5.0; video_seek(np); t->video_pos = np; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            }
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && wParam == 'T') { open_new_tab(hwnd, "diet://home", false); return 0; }
            if (ctrl && wParam == 'W') { close_tab(hwnd, g_active_tab); return 0; }
            if (ctrl && wParam == 'L' && !g_fullscreen) {
                SetFocus(g_url_edit);
                SendMessageA(g_url_edit, EM_SETSEL, 0, -1);
                return 0;
            }
            if (!g_is_loading && !t->is_video && !t->is_home) {
                if (wParam == VK_DOWN)  { t->scroll_y += 70;  clamp_scroll(hwnd); g_scroll_target_y = t->scroll_y; g_scroll_curr_f = (float)t->scroll_y; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wParam == VK_UP)    { t->scroll_y -= 70;  clamp_scroll(hwnd); g_scroll_target_y = t->scroll_y; g_scroll_curr_f = (float)t->scroll_y; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wParam == VK_NEXT)  { t->scroll_y += 500; clamp_scroll(hwnd); g_scroll_target_y = t->scroll_y; g_scroll_curr_f = (float)t->scroll_y; InvalidateRect(hwnd, NULL, FALSE); return 0; }
                if (wParam == VK_PRIOR) { t->scroll_y -= 500; clamp_scroll(hwnd); g_scroll_target_y = t->scroll_y; g_scroll_curr_f = (float)t->scroll_y; InvalidateRect(hwnd, NULL, FALSE); return 0; }
            }
            break;
        }

        case WM_PAINT:
            paint_window(hwnd);
            return 0;

        case WM_TIMER:
            if (wParam == TIMER_RAM) {
                record_ram_sample();
                update_title(hwnd);
                if (!g_tabs[g_active_tab].is_video) InvalidateRect(hwnd, NULL, FALSE);
                else InvalidateRect(hwnd, &g_rc_badge, FALSE);
            } else if (wParam == TIMER_LOAD_ANIM && g_is_loading) {
                g_load_phase++;
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (wParam == TIMER_HOME_ANIM && g_tabs[g_active_tab].is_home) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                int w = rc.right - rc.left;
                int h = rc.bottom - rc.top;
                float tx = (w > 0) ? ((float)g_mouse_x / (float)w - 0.5f) : 0.0f;
                float ty = (h > 0) ? ((float)g_mouse_y / (float)h - 0.5f) : 0.0f;
                g_anim_mx += (tx - g_anim_mx) * 0.08f;
                g_anim_my += (ty - g_anim_my) * 0.08f;
                InvalidateRect(hwnd, NULL, FALSE);
            
            } else if (wParam == TIMER_VIDEO_UI && g_tabs[g_active_tab].is_video) {
                Tab *t = &g_tabs[g_active_tab];
                if (t->pending_seek > 0.5 && video_get_duration() > 0.0) {
                    video_seek(t->pending_seek);
                    t->pending_seek = 0.0;
                } else {
                    video_sync_tick();
                    double p = video_get_position();  
                    if (p > 0.5) {
                        t->video_pos = p;
                        g_vid_start_tick = 0;
                    } else if (g_vid_start_tick != 0 &&
                               (GetTickCount() - g_vid_start_tick) > 4000 &&
                               !video_is_playing() &&
                               g_vid_playing_idx + 1 < t->video_meta.qual_count) {
                        g_vid_start_tick = 0;
                        t->selected_qual = g_vid_playing_idx + 1;
                        play_tab_quality(hwnd, t);
                    }
                }
                InvalidateRect(hwnd, &g_rc_vid_bezel, FALSE);
 

            } else if (wParam == TIMER_SCROLL_ANIM && g_scroll_anim) {
                float diff = (float)g_scroll_target_y - g_scroll_curr_f;
                if (diff > -0.75f && diff < 0.75f) {
                    g_scroll_curr_f = (float)g_scroll_target_y;
                    g_tabs[g_active_tab].scroll_y = g_scroll_target_y;
                    g_scroll_anim = false;
                    KillTimer(hwnd, TIMER_SCROLL_ANIM);
                } else {
                    g_scroll_curr_f += diff * 0.28f;
                    g_tabs[g_active_tab].scroll_y = (int)g_scroll_curr_f;
                }
                clamp_scroll(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (wParam == TIMER_AUTOSCROLL && g_autoscroll) {
                int dy = g_mouse_y - g_auto_y;
                if (dy > 10 || dy < -10) {
                    int sign  = (dy > 0) ? 1 : -1;
                    int mag   = (dy > 0) ? (dy - 10) : (-dy - 10);
                    int speed = (mag * mag) / 280 + (mag / 12) + 1;
                    if (speed > 45) speed = 45;
                    g_tabs[g_active_tab].scroll_y += sign * speed;
                    clamp_scroll(hwnd);
                    g_scroll_target_y = g_tabs[g_active_tab].scroll_y;
                    g_scroll_curr_f   = (float)g_scroll_target_y;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;

        case WM_DESTROY:
            close_qual_popup();
            video_stop();
            for (int i = 0; i < g_tab_count; i++) {
                free(g_tabs[i].cached_html);
            }
            if (g_back_bmp) DeleteObject(g_back_bmp);
            if (g_back_dc)  DeleteDC(g_back_dc);
            clear_raw_img_cache();
            destroy_fonts();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int main(int argc, char **argv) {
    const char *start_url = (argc > 1) ? argv[1] : "diet://home";

    // Unlock 1ms Windows scheduler resolution for true 120 FPS timers
    g_winmm_mod = LoadLibraryA("winmm.dll");
    if (g_winmm_mod) {
        TimePeriodFn begin_fn = (TimePeriodFn)(void *)GetProcAddress(g_winmm_mod, "timeBeginPeriod");
        g_time_end_period     = (TimePeriodFn)(void *)GetProcAddress(g_winmm_mod, "timeEndPeriod");
        if (begin_fn) begin_fn(1);
    }

    if (!arena_init(&g_page_arena, 64 * 1024 * 1024)) {
        fprintf(stderr, "Failed to initialize page Arena.\n");
        return 1;
    }
    net_init();
    if (!image_system_init()) {
        fprintf(stderr, "Warning: WIC image decoder failed to initialize.\n");
    }

    init_fonts();
    record_ram_sample();

    g_tab_count  = 1;
    g_active_tab = 0;
    memset(&g_tabs[0], 0, sizeof(Tab));
    str_copy(g_tabs[0].url, sizeof(g_tabs[0].url), start_url);
    str_copy(g_tabs[0].title, sizeof(g_tabs[0].title), "HOME");
    g_tabs[0].selected_qual = -1;

    HINSTANCE hInst = GetModuleHandleA(NULL);
    WNDCLASSA wc = {0};
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = hInst;
    wc.lpszClassName = "DietChromeWindow";
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);

    WNDCLASSA qwc = {0};
    qwc.lpfnWndProc   = qual_popup_proc;
    qwc.hInstance     = hInst;
    qwc.lpszClassName = "DietQualPopup";
    qwc.hCursor       = LoadCursor(NULL, IDC_HAND);
    RegisterClassA(&qwc);

    g_hwnd = CreateWindowExA(
        0, wc.lpszClassName, "DIET CHROME",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1260, 820,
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

    g_home_edit = CreateWindowExA(
        0, "EDIT", "",
        WS_CHILD | ES_LEFT | ES_AUTOHSCROLL,
        100, 400, 700, 22,
        g_hwnd, (HMENU)(INT_PTR)IDC_HOME_EDIT, hInst, NULL
    );
    SendMessageA(g_home_edit, WM_SETFONT, (WPARAM)g_search_font, TRUE);
    g_orig_home_proc = (WNDPROC)SetWindowLongPtrA(g_home_edit, GWLP_WNDPROC, (LONG_PTR)home_edit_proc);

    recreate_video_surface(g_hwnd);

    layout_chrome_controls(g_hwnd);
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    SetTimer(g_hwnd, TIMER_RAM, 1000, NULL);

    load_active_tab(g_hwnd, 0, true);

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }

    if (g_time_end_period) g_time_end_period(1);
    if (g_winmm_mod) FreeLibrary(g_winmm_mod);
    image_system_shutdown();
    net_shutdown();
    arena_destroy(&g_page_arena);
    return 0;
}