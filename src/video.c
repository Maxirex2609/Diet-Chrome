#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <mfplay.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "video.h"

static IMFPMediaPlayer *g_player = NULL;
static bool             g_muted  = false;
static float            g_rate   = 1.0f;

static void copy_line(char *dst, size_t cap, const char *src, size_t len) {
    while (len > 0 && (src[len - 1] == '\r' || src[len - 1] == '\n')) len--;
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

bool video_is_supported_url(const char *url) {
    if (!url) return false;
    return (strstr(url, "youtube.com/watch")   != NULL) ||
           (strstr(url, "youtu.be/")           != NULL) ||
           (strstr(url, "youtube.com/shorts/") != NULL) ||
           (strstr(url, "x.com/") != NULL && strstr(url, "/status/") != NULL) ||
           (strstr(url, "twitter.com/") != NULL && strstr(url, "/status/") != NULL) ||
           (strstr(url, "instagram.com/reel/") != NULL) ||
           (strstr(url, "instagram.com/p/")    != NULL) ||
           (strstr(url, "vimeo.com/")          != NULL);
}

static bool is_youtube_host(const char *url) {
    return strstr(url, "youtube.com") != NULL || strstr(url, "youtu.be") != NULL;
}

static bool run_ytdlp_attempt(const char *cmd_in, VideoMeta *meta, char *raw_out, size_t raw_cap) {
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "%s", cmd_in);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength        = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        return false;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb         = sizeof(si);
    si.dwFlags    = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite;
    si.hStdError  = hWrite;

    BOOL started = CreateProcessA(
        NULL, cmd, NULL, NULL, TRUE,
        CREATE_NO_WINDOW, NULL, NULL, &si, &pi
    );
    CloseHandle(hWrite);

    if (!started) {
        CloseHandle(hRead);
        snprintf(meta->error, sizeof(meta->error),
                 "yt-dlp not found! Run 'winget install yt-dlp.yt-dlp' and restart your terminal.");
        return false;
    }

    size_t total = 0;
    DWORD bytes_read = 0;
    while (total + 1 < raw_cap &&
           ReadFile(hRead, raw_out + total, (DWORD)(raw_cap - 1 - total), &bytes_read, NULL) &&
           bytes_read > 0) {
        total += bytes_read;
    }
    raw_out[total] = '\0';

    WaitForSingleObject(pi.hProcess, 20000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(hRead);

    meta->title[0]      = '\0';
    meta->channel[0]    = '\0';
    meta->stream_url[0] = '\0';

    char *p = raw_out;
    while (*p) {
        char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 6 && strncmp(p, "TITLE:", 6) == 0) {
            copy_line(meta->title, sizeof(meta->title), p + 6, len - 6);
        } else if (len > 8 && strncmp(p, "CHANNEL:", 8) == 0) {
            copy_line(meta->channel, sizeof(meta->channel), p + 8, len - 8);
        } else if (len > 4 && strncmp(p, "URL:", 4) == 0) {
            copy_line(meta->stream_url, sizeof(meta->stream_url), p + 4, len - 4);
        }
        if (!nl) break;
        p = nl + 1;
    }

    if (strncmp(meta->stream_url, "http", 4) == 0) {
        if (meta->title[0] == '\0')   snprintf(meta->title, sizeof(meta->title), "Video");
        if (meta->channel[0] == '\0') snprintf(meta->channel, sizeof(meta->channel), "Stream");
        meta->ok = true;
        return true;
    }
    return false;
}

VideoMeta video_resolve_url(const char *url, int max_height) {
    VideoMeta meta;
    memset(&meta, 0, sizeof(meta));
    if (!url) {
        snprintf(meta.error, sizeof(meta.error), "Invalid URL.");
        return meta;
    }

    char fmt_mp4[128];
    char fmt_any[128];
    if (max_height > 0) {
        snprintf(fmt_mp4, sizeof(fmt_mp4), "b[height<=%d][ext=mp4]/b[height<=%d]/18/b", max_height, max_height);
        snprintf(fmt_any, sizeof(fmt_any), "b[height<=%d]/best[height<=%d]/b/best", max_height, max_height);
    } else {
        snprintf(fmt_mp4, sizeof(fmt_mp4), "b[ext=mp4]/18/b");
        snprintf(fmt_any, sizeof(fmt_any), "b/best");
    }

    char cmd[4096];
    char raw_out[16384];

    if (!is_youtube_host(url)) {
        // Direct extraction for X/Twitter videos, Instagram Reels, Vimeo
        snprintf(cmd, sizeof(cmd),
            "yt-dlp --no-warnings --no-playlist -f \"%s\" "
            "--print \"TITLE:%%(title)s\" --print \"CHANNEL:%%(uploader)s\" --print \"URL:%%(url)s\" \"%s\"",
            fmt_mp4, url);
        if (run_ytdlp_attempt(cmd, &meta, raw_out, sizeof(raw_out))) {
            return meta;
        }
        snprintf(meta.error, sizeof(meta.error),
                 "Could not extract video from this link (post may require login or have no video).");
        return meta;
    }

    for (int i = 0; i < 3; i++) {
        if (i == 0) {
            snprintf(cmd, sizeof(cmd),
                "yt-dlp --no-warnings --no-playlist --extractor-args \"youtube:player_client=android,ios\" "
                "-f \"%s\" --print \"TITLE:%%(title)s\" --print \"CHANNEL:%%(channel)s\" --print \"URL:%%(url)s\" \"%s\"",
                fmt_mp4, url);
        } else if (i == 1) {
            snprintf(cmd, sizeof(cmd),
                "yt-dlp --no-warnings --no-playlist --extractor-args \"youtube:player_client=web_safari,ios\" "
                "-f \"%s\" --print \"TITLE:%%(title)s\" --print \"CHANNEL:%%(channel)s\" --print \"URL:%%(url)s\" \"%s\"",
                fmt_any, url);
        } else {
            snprintf(cmd, sizeof(cmd),
                "yt-dlp --no-warnings --no-playlist -f \"%s\" "
                "--print \"TITLE:%%(title)s\" --print \"CHANNEL:%%(channel)s\" --print \"URL:%%(url)s\" \"%s\"",
                fmt_any, url);
        }

        if (run_ytdlp_attempt(cmd, &meta, raw_out, sizeof(raw_out))) {
            return meta;
        }
        if (meta.error[0] != '\0') {
            return meta;
        }
    }

    snprintf(meta.error, sizeof(meta.error),
             "Could not extract stream. Install Deno (winget install DenoLand.Deno) or update yt-dlp.");
    return meta;
}

void video_stop(void) {
    if (g_player) {
        IMFPMediaPlayer_Shutdown(g_player);
        IMFPMediaPlayer_Release(g_player);
        g_player = NULL;
    }
    g_muted = false;
    g_rate  = 1.0f;
}

bool video_play(HWND video_hwnd, const char *stream_url) {
    video_stop();
    if (!video_hwnd || !stream_url || stream_url[0] == '\0') {
        return false;
    }

    wchar_t wurl[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, stream_url, -1, wurl, 4096) <= 0) {
        return false;
    }

    HRESULT hr = MFPCreateMediaPlayer(
        wurl,
        TRUE,
        0,
        NULL,
        video_hwnd,
        &g_player
    );
    if (FAILED(hr) || !g_player) {
        g_player = NULL;
        return false;
    }

    g_muted = false;
    g_rate  = 1.0f;
    IMFPMediaPlayer_SetMute(g_player, FALSE);
    IMFPMediaPlayer_SetVolume(g_player, 1.0f);
    return true;
}

void video_toggle_pause(void) {
    if (!g_player) return;
    MFP_MEDIAPLAYER_STATE state = MFP_MEDIAPLAYER_STATE_EMPTY;
    if (SUCCEEDED(IMFPMediaPlayer_GetState(g_player, &state))) {
        if (state == MFP_MEDIAPLAYER_STATE_PLAYING) {
            IMFPMediaPlayer_Pause(g_player);
        } else {
            IMFPMediaPlayer_Play(g_player);
        }
    }
}

void video_toggle_mute(void) {
    if (!g_player) return;
    g_muted = !g_muted;
    IMFPMediaPlayer_SetMute(g_player, g_muted ? TRUE : FALSE);
}

void video_set_rate(float rate) {
    if (!g_player) return;
    if (SUCCEEDED(IMFPMediaPlayer_SetRate(g_player, rate))) {
        g_rate = rate;
    }
}

float video_get_rate(void) {
    return g_rate;
}

double video_get_position(void) {
    if (!g_player) return 0.0;
    PROPVARIANT var;
    PropVariantInit(&var);
    double sec = 0.0;
    if (SUCCEEDED(IMFPMediaPlayer_GetPosition(g_player, &GUID_NULL, &var))) {
        if (var.vt == VT_I8)       sec = (double)var.hVal.QuadPart / 10000000.0;
        else if (var.vt == VT_UI8) sec = (double)var.uhVal.QuadPart / 10000000.0;
    }
    PropVariantClear(&var);
    return sec;
}

double video_get_duration(void) {
    if (!g_player) return 0.0;
    PROPVARIANT var;
    PropVariantInit(&var);
    double sec = 0.0;
    if (SUCCEEDED(IMFPMediaPlayer_GetDuration(g_player, &GUID_NULL, &var))) {
        if (var.vt == VT_I8)       sec = (double)var.hVal.QuadPart / 10000000.0;
        else if (var.vt == VT_UI8) sec = (double)var.uhVal.QuadPart / 10000000.0;
    }
    PropVariantClear(&var);
    return sec;
}

void video_seek(double seconds) {
    if (!g_player) return;
    if (seconds < 0.0) seconds = 0.0;
    double dur = video_get_duration();
    if (dur > 0.0 && seconds > dur) seconds = dur;

    PROPVARIANT var;
    PropVariantInit(&var);
    var.vt            = VT_I8;
    var.hVal.QuadPart = (LONGLONG)(seconds * 10000000.0);
    IMFPMediaPlayer_SetPosition(g_player, &GUID_NULL, &var);
    PropVariantClear(&var);
}

void video_update_rect(void) {
    if (g_player) {
        IMFPMediaPlayer_UpdateVideo(g_player);
    }
}

bool video_is_playing(void) {
    if (!g_player) return false;
    MFP_MEDIAPLAYER_STATE state = MFP_MEDIAPLAYER_STATE_EMPTY;
    if (SUCCEEDED(IMFPMediaPlayer_GetState(g_player, &state))) {
        return state == MFP_MEDIAPLAYER_STATE_PLAYING;
    }
    return false;
}

bool video_is_muted(void) {
    return g_muted;
}