#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <stdlib.h>
#include <string.h>
#include "net.h"

static HINTERNET g_session = NULL;

void net_init(void) {
    if (g_session) return;
    g_session = WinHttpOpen(
        L"DietChrome/0.2 (https://github.com/Maxirex2609/Diet-Chrome; Windows NT 10.0)",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    );
    if (g_session) {
        // Enable native gzip/deflate decompression (4x smaller downloads!)
        DWORD decomp = 0x00000003; // WINHTTP_DECOMPRESSION_FLAG_ALL
        WinHttpSetOption(g_session, 118 /* WINHTTP_OPTION_DECOMPRESSION */, &decomp, sizeof(decomp));
        // Snappy timeouts so slow hosts never hang a tab
        WinHttpSetTimeouts(g_session, 5000, 6000, 6000, 10000);
    }
}

void net_shutdown(void) {
    if (g_session) {
        WinHttpCloseHandle(g_session);
        g_session = NULL;
    }
}

static bool winhttp_fetch_raw(const char *url, char **out_buf, size_t *out_len, int *out_status) {
    *out_buf    = NULL;
    *out_len    = 0;
    *out_status = 0;

    if (!url) return false;
    if (!g_session) net_init();
    if (!g_session) return false;

    wchar_t wurl[2048] = {0};
    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 2048) == 0) {
        return false;
    }

    wchar_t host[256]  = {0};
    wchar_t path[2048] = {0};
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize     = sizeof(uc);
    uc.lpszHostName     = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath      = path;
    uc.dwUrlPathLength  = 2048;

    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) {
        return false;
    }
    if (path[0] == L'\0') {
        path[0] = L'/';
        path[1] = L'\0';
    }

    HINTERNET hConnect = WinHttpConnect(g_session, host, uc.nPort, 0);
    if (!hConnect) return false;

    DWORD req_flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", path, NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, req_flags
    );
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        return false;
    }

    bool ok = false;
    size_t cap = 0, len = 0;
    char *buf = NULL;

    if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, NULL)) {

        DWORD status = 0, status_size = sizeof(status);
        WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status, &status_size, WINHTTP_NO_HEADER_INDEX
        );
        *out_status = (int)status;

        cap = 32768;
        buf = (char *)malloc(cap);
        if (buf) {
            char tmp[16384];
            ok = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
                while (avail > 0) {
                    DWORD to_read = (avail < sizeof(tmp)) ? avail : (DWORD)sizeof(tmp);
                    DWORD actual  = 0;
                    if (!WinHttpReadData(hRequest, tmp, to_read, &actual) || actual == 0) {
                        avail = 0;
                        break;
                    }
                    if (len + actual + 1 > cap) {
                        size_t new_cap = cap * 2;
                        while (new_cap < len + actual + 1) new_cap *= 2;
                        char *nb = (char *)realloc(buf, new_cap);
                        if (!nb) { ok = false; break; }
                        buf = nb;
                        cap = new_cap;
                    }
                    memcpy(buf + len, tmp, actual);
                    len += actual;
                    avail -= actual;
                }
                if (!ok) break;
            }
            if (ok) {
                buf[len] = '\0';
                *out_buf = buf;
                *out_len = len;
            } else {
                free(buf);
            }
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    return ok;
}

bool http_get_malloc(const char *url, char **out_data, size_t *out_len, int *out_status) {
    return winhttp_fetch_raw(url, out_data, out_len, out_status);
}

HttpResponse http_get(Arena *arena, const char *url) {
    HttpResponse resp = {0};
    if (!arena || !url) return resp;

    char  *raw = NULL;
    size_t len = 0;
    int    status = 0;
    if (winhttp_fetch_raw(url, &raw, &len, &status) && raw) {
        char *dst = (char *)arena_alloc(arena, len + 1, 1);
        if (dst) {
            memcpy(dst, raw, len + 1);
            resp.data        = dst;
            resp.length      = len;
            resp.status_code = status;
            resp.ok          = true;
        }
        free(raw);
    }
    return resp;
}