#ifndef DIET_WEBVIEW_H
#define DIET_WEBVIEW_H

#include <stdbool.h>
#include <windows.h>

typedef struct WebViewTab WebViewTab;

typedef struct {
    void (*on_url_changed)(void *user_data, const char *url);
    void (*on_title_changed)(void *user_data, const char *title);
    void (*on_new_window)(void *user_data, const char *url);
    void (*on_ad_blocked)(void *user_data, int total_blocked);
} WebViewCallbacks;

bool        wv_system_init(const WebViewCallbacks *cbs);
void        wv_system_shutdown(void);

WebViewTab *wv_tab_create(HWND parent_hwnd, RECT bounds, const char *initial_url, const char *initial_html, void *user_data);
void        wv_tab_destroy(WebViewTab *tab);
void        wv_tab_navigate(WebViewTab *tab, const char *url);
void        wv_tab_load_html(WebViewTab *tab, const char *html);
void        wv_tab_exec_js(WebViewTab *tab, const char *js);
void        wv_tab_resize(WebViewTab *tab, RECT bounds);
void        wv_tab_show(WebViewTab *tab, bool visible);
void        wv_tab_go_back(WebViewTab *tab);
void        wv_tab_go_forward(WebViewTab *tab);
void        wv_tab_reload(WebViewTab *tab);
void        wv_tab_focus(WebViewTab *tab);
int         wv_get_ads_blocked(void);
bool        wv_is_available(void);

#endif