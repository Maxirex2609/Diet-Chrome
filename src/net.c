#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <string.h>
#include "net.h"

HttpResponse http_get(Arena *arena, const char *url) {
    HttpResponse resp = {0};
    if (!arena || !url) {
        return resp;
    }

    wchar_t wurl[2048] = {0};
    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 2048) == 0) {
        return resp;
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
        return resp;
    }
    if (path[0] == L'\0') {
        path[0] = L'/';
        path[1] = L'\0';
    }

    HINTERNET hSession = WinHttpOpen(
        L"DietChrome/0.4 (https://github.com/diet-chrome; Windows NT 10.0)",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    );
    if (!hSession) return resp;

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return resp;
    }

    DWORD req_flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", path, NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, req_flags
    );
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return resp;
    }

    BOOL sent = WinHttpSendRequest(
        hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, 0
    );
    if (sent && WinHttpReceiveResponse(hRequest, NULL)) {
        DWORD status = 0;
        DWORD status_size = sizeof(status);
        WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status, &status_size, WINHTTP_NO_HEADER_INDEX
        );
        resp.status_code = (int)status;

        size_t start_offset = arena->offset;
        size_t total_bytes  = 0;
        char   tmp[16384];

        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) {
                break;
            }
            while (avail > 0) {
                DWORD to_read = (avail < sizeof(tmp)) ? avail : (DWORD)sizeof(tmp);
                DWORD actual  = 0;
                if (!WinHttpReadData(hRequest, tmp, to_read, &actual) || actual == 0) {
                    avail = 0;
                    break;
                }
                void *dst = arena_alloc(arena, actual, 1);
                if (!dst) {
                    goto cleanup;
                }
                memcpy(dst, tmp, actual);
                total_bytes += actual;
                avail -= actual;
            }
        }

        // Null-terminate the downloaded HTML in the Arena
        char *nul = (char *)arena_alloc(arena, 1, 1);
        if (nul) {
            *nul = '\0';
            resp.data   = (char *)(arena->base + start_offset);
            resp.length = total_bytes;
            resp.ok     = true;
        }
    }

cleanup:
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return resp;
}