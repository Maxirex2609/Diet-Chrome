#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "WebView2.h"
#include "webview.h"

typedef HRESULT (STDAPICALLTYPE *CreateEnvWithOptionsFn)(
    PCWSTR browserExecutableFolder,
    PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions *environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *environmentCreatedHandler
);

struct WebViewTab {
    HWND                      parent_hwnd;
    RECT                      bounds;
    bool                      visible;
    bool                      alive;
    char                      pending_url[2048];
    const char               *pending_html;
    void                     *user_data;
    ICoreWebView2Controller  *controller;
    ICoreWebView2            *webview;
};

typedef struct {
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler iface;
    WebViewTab *tab;
} CtrlCompletedHandler;

typedef struct {
    ICoreWebView2SourceChangedEventHandler iface;
    WebViewTab *tab;
} SourceChangedHandler;

typedef struct {
    ICoreWebView2DocumentTitleChangedEventHandler iface;
    WebViewTab *tab;
} TitleChangedHandler;

typedef struct {
    ICoreWebView2NewWindowRequestedEventHandler iface;
    WebViewTab *tab;
} NewWindowHandler;

typedef struct {
    ICoreWebView2WebResourceRequestedEventHandler iface;
    WebViewTab *tab;
} AdBlockHandler;

static HMODULE                  g_loader_dll  = NULL;
static CreateEnvWithOptionsFn   g_create_env  = NULL;
static ICoreWebView2Environment *g_env        = NULL;
static bool                     g_env_started = false;
static WebViewCallbacks         g_cbs         = {0};
static int                      g_ads_blocked = 0;

#define MAX_PENDING_TABS 16
static WebViewTab *g_pending_tabs[MAX_PENDING_TABS];
static int         g_pending_count = 0;

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void wide_to_utf8(LPCWSTR w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!w) { out[0] = '\0'; return; }
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) <= 0) {
        out[0] = '\0';
    }
}

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s) return NULL;
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (len <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)len * sizeof(wchar_t));
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, len);
    return w;
}

static bool is_ad_or_tracker_url(const char *url) {
    static const char *BLOCKED[] = {
        "doubleclick.net",
        "googlesyndication.com",
        "googleadservices.com",
        "google-analytics.com",
        "googletagmanager.com",
        "adservice.google.",
        "pagead2.googlesyndication",
        "ads.twitter.com",
        "ads-api.twitter.com",
        "analytics.twitter.com",
        "ads.x.com",
        "ads.youtube.com",
        "youtube.com/api/stats/ads",
        "youtube.com/api/stats/qoe",
        "youtube.com/api/stats/atr",
        "youtube.com/pagead/",
        "youtube.com/ptracking",
        "youtube.com/youtubei/v1/log_event",
        "logging_client_events",
        "graph.instagram.com/logging",
        "taboola.com",
        "outbrain.com",
        "amazon-adsystem.com",
        "scorecardresearch.com",
        "hotjar.com",
        "criteo.com",
        "pubmatic.com",
        "adnxs.com",
        "rubiconproject.com",
        "quantserve.com",
        "clarity.ms",
        "sentry.io/api/",
        "connect.facebook.net/en_US/fbevents",
        NULL
    };
    for (int i = 0; BLOCKED[i] != NULL; i++) {
        if (strstr(url, BLOCKED[i]) != NULL) return true;
    }
    return false;
}

static HRESULT STDMETHODCALLTYPE generic_qi(void *This, REFIID riid, void **ppv) {
    (void)riid;
    *ppv = This;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE static_addref(void *This)  { (void)This; return 1; }
static ULONG STDMETHODCALLTYPE static_release(void *This) { (void)This; return 1; }

static HRESULT STDMETHODCALLTYPE adblock_invoke(
    ICoreWebView2WebResourceRequestedEventHandler *This,
    ICoreWebView2 *sender,
    ICoreWebView2WebResourceRequestedEventArgs *args
) {
    (void)sender;
    AdBlockHandler *h = (AdBlockHandler *)This;
    if (!h->tab || !h->tab->alive || !g_env || !args) return S_OK;

    ICoreWebView2WebResourceRequest *req = NULL;
    if (SUCCEEDED(ICoreWebView2WebResourceRequestedEventArgs_get_Request(args, &req)) && req) {
        LPWSTR wuri = NULL;
        if (SUCCEEDED(ICoreWebView2WebResourceRequest_get_Uri(req, &wuri)) && wuri) {
            char uri[1024];
            wide_to_utf8(wuri, uri, sizeof(uri));
            CoTaskMemFree(wuri);

            if (is_ad_or_tracker_url(uri)) {
                ICoreWebView2WebResourceResponse *resp = NULL;
                if (SUCCEEDED(ICoreWebView2Environment_CreateWebResourceResponse(
                        g_env, NULL, 403, L"Blocked", L"", &resp)) && resp) {
                    ICoreWebView2WebResourceRequestedEventArgs_put_Response(args, resp);
                    ICoreWebView2WebResourceResponse_Release(resp);
                    g_ads_blocked++;
                    if (g_cbs.on_ad_blocked) {
                        g_cbs.on_ad_blocked(h->tab->user_data, g_ads_blocked);
                    }
                }
            }
        }
        ICoreWebView2WebResourceRequest_Release(req);
    }
    return S_OK;
}

static ICoreWebView2WebResourceRequestedEventHandlerVtbl g_adblock_vtbl = {
    (HRESULT (STDMETHODCALLTYPE *)(ICoreWebView2WebResourceRequestedEventHandler *, REFIID, void **))generic_qi,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2WebResourceRequestedEventHandler *))static_addref,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2WebResourceRequestedEventHandler *))static_release,
    adblock_invoke
};

static HRESULT STDMETHODCALLTYPE source_changed_invoke(
    ICoreWebView2SourceChangedEventHandler *This,
    ICoreWebView2 *sender,
    ICoreWebView2SourceChangedEventArgs *args
) {
    (void)args;
    SourceChangedHandler *h = (SourceChangedHandler *)This;
    if (!h->tab || !h->tab->alive || !sender) return S_OK;

    LPWSTR wuri = NULL;
    if (SUCCEEDED(ICoreWebView2_get_Source(sender, &wuri)) && wuri) {
        char uri[2048];
        wide_to_utf8(wuri, uri, sizeof(uri));
        CoTaskMemFree(wuri);
        if (g_cbs.on_url_changed) {
            g_cbs.on_url_changed(h->tab->user_data, uri);
        }
    }
    return S_OK;
}

static ICoreWebView2SourceChangedEventHandlerVtbl g_source_vtbl = {
    (HRESULT (STDMETHODCALLTYPE *)(ICoreWebView2SourceChangedEventHandler *, REFIID, void **))generic_qi,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2SourceChangedEventHandler *))static_addref,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2SourceChangedEventHandler *))static_release,
    source_changed_invoke
};

static HRESULT STDMETHODCALLTYPE title_changed_invoke(
    ICoreWebView2DocumentTitleChangedEventHandler *This,
    ICoreWebView2 *sender,
    IUnknown *args
) {
    (void)args;
    TitleChangedHandler *h = (TitleChangedHandler *)This;
    if (!h->tab || !h->tab->alive || !sender) return S_OK;

    LPWSTR wtitle = NULL;
    if (SUCCEEDED(ICoreWebView2_get_DocumentTitle(sender, &wtitle)) && wtitle) {
        char title[256];
        wide_to_utf8(wtitle, title, sizeof(title));
        CoTaskMemFree(wtitle);
        if (g_cbs.on_title_changed) {
            g_cbs.on_title_changed(h->tab->user_data, title);
        }
    }
    return S_OK;
}

static ICoreWebView2DocumentTitleChangedEventHandlerVtbl g_title_vtbl = {
    (HRESULT (STDMETHODCALLTYPE *)(ICoreWebView2DocumentTitleChangedEventHandler *, REFIID, void **))generic_qi,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2DocumentTitleChangedEventHandler *))static_addref,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2DocumentTitleChangedEventHandler *))static_release,
    title_changed_invoke
};

static HRESULT STDMETHODCALLTYPE new_window_invoke(
    ICoreWebView2NewWindowRequestedEventHandler *This,
    ICoreWebView2 *sender,
    ICoreWebView2NewWindowRequestedEventArgs *args
) {
    (void)sender;
    NewWindowHandler *h = (NewWindowHandler *)This;
    if (!h->tab || !h->tab->alive || !args) return S_OK;

    LPWSTR wuri = NULL;
    if (SUCCEEDED(ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &wuri)) && wuri) {
        char uri[2048];
        wide_to_utf8(wuri, uri, sizeof(uri));
        CoTaskMemFree(wuri);
        if (strstr(uri, "accounts.google.com") || strstr(uri, "appleid.apple.com") || strstr(uri, "facebook.com/dialog") || strstr(uri, "/oauth") || strstr(uri, "/gsi/") || strstr(uri, "login.microsoftonline.com") || strstr(uri, "github.com/login")) { return S_OK; }
        ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);
        if (g_cbs.on_new_window) {
            g_cbs.on_new_window(h->tab->user_data, uri);
        }
    }
    return S_OK;
}

static ICoreWebView2NewWindowRequestedEventHandlerVtbl g_newwin_vtbl = {
    (HRESULT (STDMETHODCALLTYPE *)(ICoreWebView2NewWindowRequestedEventHandler *, REFIID, void **))generic_qi,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2NewWindowRequestedEventHandler *))static_addref,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2NewWindowRequestedEventHandler *))static_release,
    new_window_invoke
};

static HRESULT STDMETHODCALLTYPE ctrl_completed_invoke(
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *This,
    HRESULT result,
    ICoreWebView2Controller *controller
) {
    CtrlCompletedHandler *h = (CtrlCompletedHandler *)This;
    WebViewTab *tab = h->tab;
    free(h);

    if (FAILED(result) || !controller) return S_OK;
    if (!tab || !tab->alive) {
        ICoreWebView2Controller_Close(controller);
        return S_OK;
    }

    ICoreWebView2Controller_AddRef(controller);
    tab->controller = controller;

    ICoreWebView2 *wv = NULL;
    if (SUCCEEDED(ICoreWebView2Controller_get_CoreWebView2(controller, &wv)) && wv) {
        tab->webview = wv;

        ICoreWebView2Settings *settings = NULL;
        if (SUCCEEDED(ICoreWebView2_get_Settings(wv, &settings)) && settings) {
            ICoreWebView2Settings_put_IsStatusBarEnabled(settings, FALSE);
            ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(settings, TRUE);
            ICoreWebView2Settings_put_AreDevToolsEnabled(settings, TRUE);
            ICoreWebView2Settings_Release(settings);
        }

        ICoreWebView2_AddWebResourceRequestedFilter(wv, L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
        EventRegistrationToken tok;

        AdBlockHandler *ab = (AdBlockHandler *)calloc(1, sizeof(AdBlockHandler));
        if (ab) { ab->iface.lpVtbl = &g_adblock_vtbl; ab->tab = tab; ICoreWebView2_add_WebResourceRequested(wv, &ab->iface, &tok); }

        SourceChangedHandler *sc = (SourceChangedHandler *)calloc(1, sizeof(SourceChangedHandler));
        if (sc) { sc->iface.lpVtbl = &g_source_vtbl; sc->tab = tab; ICoreWebView2_add_SourceChanged(wv, &sc->iface, &tok); }

        TitleChangedHandler *tc = (TitleChangedHandler *)calloc(1, sizeof(TitleChangedHandler));
        if (tc) { tc->iface.lpVtbl = &g_title_vtbl; tc->tab = tab; ICoreWebView2_add_DocumentTitleChanged(wv, &tc->iface, &tok); }

        NewWindowHandler *nw = (NewWindowHandler *)calloc(1, sizeof(NewWindowHandler));
        if (nw) { nw->iface.lpVtbl = &g_newwin_vtbl; nw->tab = tab; ICoreWebView2_add_NewWindowRequested(wv, &nw->iface, &tok); }
    }

    ICoreWebView2Controller_put_Bounds(controller, tab->bounds);
    ICoreWebView2Controller_put_IsVisible(controller, tab->visible ? TRUE : FALSE);

    if (tab->webview) {
        if (tab->pending_html) {
            wchar_t *whtml = utf8_to_wide_alloc(tab->pending_html);
            if (whtml) {
                ICoreWebView2_NavigateToString(tab->webview, whtml);
                free(whtml);
            }
        } else if (tab->pending_url[0] != '\0') {
            wchar_t *wurl = utf8_to_wide_alloc(tab->pending_url);
            if (wurl) {
                ICoreWebView2_Navigate(tab->webview, wurl);
                free(wurl);
            }
        }
    }
    return S_OK;
}

static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl g_ctrl_vtbl = {
    (HRESULT (STDMETHODCALLTYPE *)(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *, REFIID, void **))generic_qi,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *))static_addref,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *))static_release,
    ctrl_completed_invoke
};

static void spawn_controller_for_tab(WebViewTab *tab) {
    if (!g_env || !tab || !tab->alive) return;
    CtrlCompletedHandler *h = (CtrlCompletedHandler *)calloc(1, sizeof(CtrlCompletedHandler));
    if (!h) return;
    h->iface.lpVtbl = &g_ctrl_vtbl;
    h->tab          = tab;
    ICoreWebView2Environment_CreateCoreWebView2Controller(g_env, tab->parent_hwnd, &h->iface);
}

static HRESULT STDMETHODCALLTYPE env_completed_invoke(
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *This,
    HRESULT result,
    ICoreWebView2Environment *env
) {
    (void)This;
    if (FAILED(result) || !env) return S_OK;
    ICoreWebView2Environment_AddRef(env);
    g_env = env;

    for (int i = 0; i < g_pending_count; i++) {
        if (g_pending_tabs[i] && g_pending_tabs[i]->alive) {
            spawn_controller_for_tab(g_pending_tabs[i]);
        }
    }
    g_pending_count = 0;
    return S_OK;
}

static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl g_env_vtbl = {
    (HRESULT (STDMETHODCALLTYPE *)(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *, REFIID, void **))generic_qi,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *))static_addref,
    (ULONG   (STDMETHODCALLTYPE *)(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *))static_release,
    env_completed_invoke
};

static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler g_env_handler = {
    &g_env_vtbl
};

static void ensure_env_started(void) {
    if (g_env_started || !g_create_env) return;
    g_env_started = true;

    SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
        L"--js-flags=\"--max-old-space-size=256 --optimize-for-size --memory-reducer\" "
        L"--enable-low-end-device-mode "
        L"--renderer-process-limit=3 "
        L"--process-per-site "
        L"--force-gpu-mem-available-mb=128 "
        L"--disk-cache-size=8388608 "
        L"--media-cache-size=8388608 "
        L"--disable-gpu-shader-disk-cache "
        L"--disable-features=BackForwardCache,Prerender2,OptimizationGuideModelDownloading,MediaRouter,CalculateNativeWinOcclusion "
        L"--disable-background-networking "
        L"--disable-component-update "
        L"--disable-extensions "
        L"--disable-sync "
        L"--disable-translate "
        L"--disable-domain-reliability "
        L"--disable-default-apps "
        L"--no-first-run"
    );

    wchar_t local[MAX_PATH] = L"";
    wchar_t profile[MAX_PATH] = L"";
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) > 0) {
        swprintf(profile, MAX_PATH, L"%ls\\DietChrome\\Profile", local);
    }

    g_create_env(NULL, profile[0] ? profile : NULL, NULL, &g_env_handler);
}

bool wv_system_init(const WebViewCallbacks *cbs) {
    if (cbs) g_cbs = *cbs;
    g_loader_dll = LoadLibraryA("WebView2Loader.dll");
    if (!g_loader_dll) return false;
    g_create_env = (CreateEnvWithOptionsFn)(void *)GetProcAddress(
        g_loader_dll, "CreateCoreWebView2EnvironmentWithOptions"
    );
    return g_create_env != NULL;
}

void wv_system_shutdown(void) {
    if (g_env) { ICoreWebView2Environment_Release(g_env); g_env = NULL; }
    if (g_loader_dll) { FreeLibrary(g_loader_dll); g_loader_dll = NULL; }
    g_create_env  = NULL;
    g_env_started = false;
}

bool wv_is_available(void) { return g_create_env != NULL; }

WebViewTab *wv_tab_create(HWND parent_hwnd, RECT bounds, const char *initial_url, const char *initial_html, void *user_data) {
    if (!g_create_env) return NULL;

    WebViewTab *tab = (WebViewTab *)calloc(1, sizeof(WebViewTab));
    if (!tab) return NULL;
    tab->parent_hwnd  = parent_hwnd;
    tab->bounds       = bounds;
    tab->visible      = true;
    tab->alive        = true;
    tab->user_data    = user_data;
    tab->pending_html = initial_html;
    if (initial_url) safe_copy(tab->pending_url, sizeof(tab->pending_url), initial_url);

    if (g_env) {
        spawn_controller_for_tab(tab);
    } else {
        if (g_pending_count < MAX_PENDING_TABS) g_pending_tabs[g_pending_count++] = tab;
        ensure_env_started();
    }
    return tab;
}

void wv_tab_destroy(WebViewTab *tab) {
    if (!tab) return;
    tab->alive = false;
    if (tab->webview) { ICoreWebView2_Release(tab->webview); tab->webview = NULL; }
    if (tab->controller) {
        ICoreWebView2Controller_Close(tab->controller);
        ICoreWebView2Controller_Release(tab->controller);
        tab->controller = NULL;
    }
    bool in_pending = false;
    for (int i = 0; i < g_pending_count; i++) {
        if (g_pending_tabs[i] == tab) { in_pending = true; break; }
    }
    if (!in_pending) free(tab);
}

void wv_tab_navigate(WebViewTab *tab, const char *url) {
    if (!tab || !url) return;
    tab->pending_html = NULL;
    safe_copy(tab->pending_url, sizeof(tab->pending_url), url);
    if (tab->webview) {
        wchar_t *wurl = utf8_to_wide_alloc(url);
        if (wurl) { ICoreWebView2_Navigate(tab->webview, wurl); free(wurl); }
    }
}

void wv_tab_load_html(WebViewTab *tab, const char *html) {
    if (!tab || !html) return;
    tab->pending_html   = html;
    tab->pending_url[0] = '\0';
    if (tab->webview) {
        wchar_t *whtml = utf8_to_wide_alloc(html);
        if (whtml) { ICoreWebView2_NavigateToString(tab->webview, whtml); free(whtml); }
    }
}

void wv_tab_exec_js(WebViewTab *tab, const char *js) {
    if (!tab || !tab->webview || !js) return;
    wchar_t *wjs = utf8_to_wide_alloc(js);
    if (wjs) { ICoreWebView2_ExecuteScript(tab->webview, wjs, NULL); free(wjs); }
}

void wv_tab_resize(WebViewTab *tab, RECT bounds) {
    if (!tab) return;
    tab->bounds = bounds;
    if (tab->controller) ICoreWebView2Controller_put_Bounds(tab->controller, bounds);
}

void wv_tab_show(WebViewTab *tab, bool visible) {
    if (!tab) return;
    tab->visible = visible;
    if (tab->controller) ICoreWebView2Controller_put_IsVisible(tab->controller, visible ? TRUE : FALSE);
}

void wv_tab_go_back(WebViewTab *tab)    { if (tab && tab->webview) ICoreWebView2_GoBack(tab->webview); }
void wv_tab_go_forward(WebViewTab *tab) { if (tab && tab->webview) ICoreWebView2_GoForward(tab->webview); }
void wv_tab_reload(WebViewTab *tab)     { if (tab && tab->webview) ICoreWebView2_Reload(tab->webview); }
void wv_tab_focus(WebViewTab *tab) {
    if (tab && tab->controller) ICoreWebView2Controller_MoveFocus(tab->controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}
int wv_get_ads_blocked(void) { return g_ads_blocked; }