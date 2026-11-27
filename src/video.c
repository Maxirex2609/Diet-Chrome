#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <mfplay.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "video.h"

// Primary backend: embedded mpv (--wid + Direct3D11 + Named Pipe JSON IPC)
static HANDLE g_mpv_proc       = NULL;
static HANDLE g_mpv_pipe       = INVALID_HANDLE_VALUE;
static bool   g_mpv_ipc_synced = false;
static char   g_pipe_name[96]  = "";
static int    g_pipe_seq       = 0;
static double g_cached_pos     = 0.0;
static double g_cached_dur     = 0.0;
static bool   g_cached_paused  = false;

// Fallback backend: Windows Media Foundation (muxed streams only if mpv is missing)
static IMFPMediaPlayer *g_player = NULL;
static bool             g_muted  = false;
static float            g_rate   = 1.0f;

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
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

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool json_get_string(const char *start, const char *end, const char *key, char *out, size_t cap) {
    if (!start || !end || !key || !out || cap == 0) return false;
    char pat[96];
    int plen = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (plen <= 0) return false;

    const char *p = start;
    while (p < end) {
        const char *hit = strstr(p, pat);
        if (!hit || hit >= end) return false;
        const char *q = hit + plen;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
        if (q < end && *q == ':') {
            q++;
            while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
            if (q < end && *q == '"') {
                q++;
                size_t oi = 0;
                while (q < end && *q != '"') {
                    if (*q == '\\' && q + 1 < end) {
                        q++;
                        char esc = *q;
                        if (esc == 'u' && q + 4 < end) {
                            int h1 = hex_val(q[1]), h2 = hex_val(q[2]), h3 = hex_val(q[3]), h4 = hex_val(q[4]);
                            if (h1 >= 0 && h2 >= 0 && h3 >= 0 && h4 >= 0) {
                                int code = (h1 << 12) | (h2 << 8) | (h3 << 4) | h4;
                                if (code > 0 && code < 128 && oi + 1 < cap) out[oi++] = (char)code;
                                q += 5;
                                continue;
                            }
                        }
                        char ch = esc;
                        if      (esc == 'n') ch = '\n';
                        else if (esc == 'r') ch = '\r';
                        else if (esc == 't') ch = '\t';
                        if (oi + 1 < cap) out[oi++] = ch;
                        q++;
                    } else {
                        if (oi + 1 < cap) out[oi++] = *q;
                        q++;
                    }
                }
                out[oi] = '\0';
                return true;
            }
            return false;
        }
        p = hit + 1;
    }
    return false;
}

static bool json_get_number(const char *start, const char *end, const char *key, double *out) {
    if (!start || !end || !key || !out) return false;
    char pat[96];
    int plen = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (plen <= 0) return false;

    const char *p = start;
    while (p < end) {
        const char *hit = strstr(p, pat);
        if (!hit || hit >= end) return false;
        const char *q = hit + plen;
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
        if (q < end && *q == ':') {
            q++;
            while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
            if (q < end && (isdigit((unsigned char)*q) || *q == '-')) {
                *out = strtod(q, NULL);
                return true;
            }
            return false;
        }
        p = hit + 1;
    }
    return false;
}

static char *run_ytdlp_json(const char *cmd_in, char *err_out, size_t err_cap) {
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "%s", cmd_in);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength        = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return NULL;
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
        safe_copy(err_out, err_cap, "yt-dlp not found! Run 'winget install yt-dlp.yt-dlp' and restart.");
        return NULL;
    }

    size_t cap = 256 * 1024;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    if (buf) {
        DWORD bytes_read = 0;
        for (;;) {
            if (len + 16384 + 1 > cap) {
                if (cap >= 8 * 1024 * 1024) break;
                size_t new_cap = cap * 2;
                char *nb = (char *)realloc(buf, new_cap);
                if (!nb) break;
                buf = nb;
                cap = new_cap;
            }
            if (!ReadFile(hRead, buf + len, 16384, &bytes_read, NULL) || bytes_read == 0) {
                break;
            }
            len += bytes_read;
        }
        buf[len] = '\0';
    }

    WaitForSingleObject(pi.hProcess, 20000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(hRead);
    return buf;
}

typedef struct {
    int  score;
    char video_url[4096];
    char audio_url[4096];
} TierPick;

static int map_height_to_tier(int h) {
    if (h >= 2000) return 2160;
    if (h >= 1300) return 1440;
    if (h >= 1000) return 1080;
    if (h >= 680)  return 720;
    if (h >= 440)  return 480;
    if (h >= 300)  return 360;
    return 0;
}

static bool parse_ytdlp_json(const char *json, VideoMeta *meta) {
    if (!json) return false;
    const char *root_brace = strchr(json, '{');
    if (!root_brace) return false;
    const char *json_end = root_brace + strlen(root_brace);

    const char *formats_key = strstr(root_brace, "\"formats\"");
    const char *meta_end    = formats_key ? formats_key : json_end;

    json_get_string(root_brace, meta_end, "title", meta->title, sizeof(meta->title));
    if (!formats_key) return false;

    const char *arr_start = strchr(formats_key, '[');
    if (!arr_start) return false;

    const int TIERS[6] = { 2160, 1440, 1080, 720, 480, 360 };
    TierPick picks[6];
    memset(picks, 0, sizeof(picks));
    for (int i = 0; i < 6; i++) picks[i].score = -1000000;

    char best_audio_url[4096] = "";
    int  best_audio_score     = -1000000;

    char best_muxed_url[4096] = "";
    int  best_muxed_score     = -1000000;

    const char *p = arr_start + 1;
    while (*p && *p != ']') {
        while (*p && *p != '{' && *p != ']') p++;
        if (*p != '{') break;

        const char *obj_start = p;
        int depth = 0;
        bool in_str = false;
        while (*p) {
            if (*p == '"' && (p == obj_start || p[-1] != '\\')) {
                in_str = !in_str;
            } else if (!in_str) {
                if (*p == '{') depth++;
                else if (*p == '}') {
                    depth--;
                    if (depth == 0) { p++; break; }
                }
            }
            p++;
        }
        const char *obj_end = p;

        char url[4096]  = "";
        char vcodec[64] = "";
        char acodec[64] = "";
        char ext[16]    = "";
        double h_val = 0, tbr_val = 0, fps_val = 0;

        if (!json_get_string(obj_start, obj_end, "url", url, sizeof(url))) continue;
        if (strncmp(url, "http", 4) != 0) continue;

        json_get_string(obj_start, obj_end, "vcodec", vcodec, sizeof(vcodec));
        json_get_string(obj_start, obj_end, "acodec", acodec, sizeof(acodec));
        json_get_string(obj_start, obj_end, "ext",    ext,    sizeof(ext));
        json_get_number(obj_start, obj_end, "height", &h_val);
        json_get_number(obj_start, obj_end, "tbr",    &tbr_val);
        json_get_number(obj_start, obj_end, "fps",    &fps_val);

        if (strcmp(ext, "mhtml") == 0) continue;

        bool has_v  = (vcodec[0] != '\0' && strcmp(vcodec, "none") != 0) ||
                      ((int)h_val > 0 && strcmp(vcodec, "none") != 0);
        bool has_a  = (acodec[0] != '\0' && strcmp(acodec, "none") != 0);
        bool is_hls = (strstr(url, ".m3u8") != NULL || strstr(url, "manifest.googlevideo.com") != NULL);

        // Best audio-only stream (mpv decodes both AAC/M4A and Opus natively)
        if (!has_v && has_a && !is_hls) {
            int ascore = (int)tbr_val;
            if (strcmp(ext, "m4a") == 0 || strncmp(acodec, "mp4a", 4) == 0) ascore += 10000;
            else if (strncmp(acodec, "opus", 4) == 0) ascore += 9500;
            if (ascore > best_audio_score) {
                best_audio_score = ascore;
                safe_copy(best_audio_url, sizeof(best_audio_url), url);
            }
            continue;
        }

        if (!has_v) continue;

        int tier  = map_height_to_tier((int)h_val);
        int score = (int)tbr_val;
        if (is_hls) score -= 5000;
        if (strncmp(vcodec, "avc1", 4) == 0 || strncmp(vcodec, "h264", 4) == 0) score += 20000;
        else if (strncmp(vcodec, "vp9", 3) == 0 || strncmp(vcodec, "vp09", 4) == 0) score += 18000;
        else if (strncmp(vcodec, "av01", 4) == 0) score += 16000;
        else if (strcmp(ext, "mp4") == 0) score += 12000;
        if (fps_val >= 50.0) score += 2500;
        if (has_a) score += 2000;

        if (has_a && score > best_muxed_score) {
            best_muxed_score = score;
            safe_copy(best_muxed_url, sizeof(best_muxed_url), url);
        }

        if (tier > 0) {
            for (int ti = 0; ti < 6; ti++) {
                if (TIERS[ti] == tier && score > picks[ti].score) {
                    picks[ti].score = score;
                    safe_copy(picks[ti].video_url, sizeof(picks[ti].video_url), url);
                    if (has_a) picks[ti].audio_url[0] = '\0';
                    else       safe_copy(picks[ti].audio_url, sizeof(picks[ti].audio_url), "NEEDS_AUDIO");
                }
            }
        }
    }

    const char *after_formats = (*p == ']') ? (p + 1) : root_brace;
    if (!json_get_string(after_formats, json_end, "channel", meta->channel, sizeof(meta->channel))) {
        if (!json_get_string(after_formats, json_end, "uploader", meta->channel, sizeof(meta->channel))) {
            json_get_string(root_brace, meta_end, "uploader", meta->channel, sizeof(meta->channel));
        }
    }
    if (meta->title[0]   == '\0') safe_copy(meta->title,   sizeof(meta->title),   "Video");
    if (meta->channel[0] == '\0') safe_copy(meta->channel, sizeof(meta->channel), "Stream");

    meta->qual_count = 0;
    for (int ti = 0; ti < 6 && meta->qual_count < MAX_VIDEO_QUALS; ti++) {
        if (picks[ti].video_url[0] == '\0') continue;
        bool needs_audio = (strcmp(picks[ti].audio_url, "NEEDS_AUDIO") == 0);
        if (needs_audio && best_audio_url[0] == '\0') continue;

        VideoQuality *q = &meta->quals[meta->qual_count++];
        q->height = TIERS[ti];
        if (TIERS[ti] == 2160)      snprintf(q->label, sizeof(q->label), "2160P 4K");
        else if (TIERS[ti] == 1440) snprintf(q->label, sizeof(q->label), "1440P HD");
        else if (TIERS[ti] == 1080) snprintf(q->label, sizeof(q->label), "1080P HD");
        else                        snprintf(q->label, sizeof(q->label), "%dP", TIERS[ti]);
        safe_copy(q->video_url, sizeof(q->video_url), picks[ti].video_url);
        if (needs_audio) safe_copy(q->audio_url, sizeof(q->audio_url), best_audio_url);
        else             q->audio_url[0] = '\0';
    }

    if (meta->qual_count == 0 && best_muxed_url[0] != '\0') {
        VideoQuality *q = &meta->quals[meta->qual_count++];
        q->height = 720;
        safe_copy(q->label, sizeof(q->label), "HD");
        safe_copy(q->video_url, sizeof(q->video_url), best_muxed_url);
        q->audio_url[0] = '\0';
    }

    meta->ok = (meta->qual_count > 0);
    return meta->ok;
}

VideoMeta video_resolve_all(const char *url) {
    VideoMeta meta;
    memset(&meta, 0, sizeof(meta));
    if (!url) {
        safe_copy(meta.error, sizeof(meta.error), "Invalid URL.");
        return meta;
    }

    char cmd[4096];
    for (int attempt = 0; attempt < 2; attempt++) {
        if (attempt == 0) {
            snprintf(cmd, sizeof(cmd),
                "yt-dlp --no-warnings --no-playlist --socket-timeout 8 -J \"%s\"", url);
        } else {
            snprintf(cmd, sizeof(cmd),
                "yt-dlp --no-warnings --no-playlist --socket-timeout 8 "
                "--extractor-args \"youtube:player_client=web_safari,ios\" -J \"%s\"", url);
        }

        char *json = run_ytdlp_json(cmd, meta.error, sizeof(meta.error));
        if (meta.error[0] != '\0') {
            free(json);
            return meta;
        }
        bool ok = parse_ytdlp_json(json, &meta);
        free(json);
        if (ok) return meta;
        if (!is_youtube_host(url)) break;
    }

    safe_copy(meta.error, sizeof(meta.error),
              "Could not extract stream. Try updating yt-dlp (winget upgrade yt-dlp.yt-dlp).");
    return meta;
}

// --- Auto-locate mpv.exe across PATH, app dir, WinGet (flat + nested), Scoop, Program Files ---

static bool file_exists(const char *path) {
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static bool search_dir_for_mpv(const char *dir, char *out, size_t cap, int depth) {
    snprintf(out, cap, "%s\\mpv.exe", dir);
    if (file_exists(out)) return true;
    if (depth <= 0) return false;

    char pat[MAX_PATH];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return false;

    bool found = false;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            strcmp(fd.cFileName, ".") != 0 && strcmp(fd.cFileName, "..") != 0) {
            char sub[MAX_PATH];
            snprintf(sub, sizeof(sub), "%s\\%s", dir, fd.cFileName);
            if (search_dir_for_mpv(sub, out, cap, depth - 1)) {
                found = true;
                break;
            }
        }
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    return found;
}

static bool find_mpv_exe(char *out, size_t cap) {
    if (SearchPathA(NULL, "mpv.exe", NULL, (DWORD)cap, out, NULL) > 0) return true;

    // Same directory as diet_chrome.exe
    char self_dir[MAX_PATH] = "";
    if (GetModuleFileNameA(NULL, self_dir, sizeof(self_dir)) > 0) {
        char *slash = strrchr(self_dir, '\\');
        if (slash) {
            *slash = '\0';
            snprintf(out, cap, "%s\\mpv.exe", self_dir);
            if (file_exists(out)) return true;
        }
    }

    char local[MAX_PATH] = "";
    if (GetEnvironmentVariableA("LOCALAPPDATA", local, sizeof(local)) > 0) {
        snprintf(out, cap, "%s\\Microsoft\\WinGet\\Links\\mpv.exe", local);
        if (file_exists(out)) return true;

        char pat[MAX_PATH];
        snprintf(pat, sizeof(pat), "%s\\Microsoft\\WinGet\\Packages\\*mpv*", local);
        WIN32_FIND_DATAA fd;
        HANDLE hf = FindFirstFileA(pat, &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    char pkg_dir[MAX_PATH];
                    snprintf(pkg_dir, sizeof(pkg_dir), "%s\\Microsoft\\WinGet\\Packages\\%s", local, fd.cFileName);
                    if (search_dir_for_mpv(pkg_dir, out, cap, 2)) {
                        FindClose(hf);
                        return true;
                    }
                }
            } while (FindNextFileA(hf, &fd));
            FindClose(hf);
        }
    }

    char userprof[MAX_PATH] = "";
    if (GetEnvironmentVariableA("USERPROFILE", userprof, sizeof(userprof)) > 0) {
        snprintf(out, cap, "%s\\scoop\\shims\\mpv.exe", userprof);
        if (file_exists(out)) return true;
    }

    const char *fixed_paths[] = {
        "C:\\Program Files\\mpv\\mpv.exe",
        "C:\\Program Files\\mpv.net\\mpv.exe",
        "C:\\mpv\\mpv.exe"
    };
    for (int i = 0; i < 3; i++) {
        if (file_exists(fixed_paths[i])) {
            safe_copy(out, cap, fixed_paths[i]);
            return true;
        }
    }
    return false;
}

// --- Non-blocking mpv Named Pipe JSON IPC ---

static void mpv_ipc_send_raw(const char *json_line) {
    if (g_mpv_pipe == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    if (!WriteFile(g_mpv_pipe, json_line, (DWORD)strlen(json_line), &written, NULL)) {
        CloseHandle(g_mpv_pipe);
        g_mpv_pipe = INVALID_HANDLE_VALUE;
    }
}

static void mpv_ipc_try_connect(void) {
    if (!g_mpv_proc || g_mpv_pipe != INVALID_HANDLE_VALUE || g_pipe_name[0] == '\0') return;
    HANDLE h = CreateFileA(
        g_pipe_name,
        GENERIC_READ | GENERIC_WRITE,
        0, NULL, OPEN_EXISTING, 0, NULL
    );
    if (h != INVALID_HANDLE_VALUE) {
        DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
        SetNamedPipeHandleState(h, &mode, NULL, NULL);
        g_mpv_pipe = h;
        if (!g_mpv_ipc_synced) {
            g_mpv_ipc_synced = true;
            if (g_rate != 1.0f) {
                char c[128];
                snprintf(c, sizeof(c), "{\"command\":[\"set_property\",\"speed\",%.2f]}\n", g_rate);
                mpv_ipc_send_raw(c);
            }
            if (g_muted) {
                mpv_ipc_send_raw("{\"command\":[\"set_property\",\"mute\",true]}\n");
            }
        }
    }
}

static void mpv_ipc_send(const char *json_line) {
    if (!g_mpv_proc) return;
    mpv_ipc_try_connect();
    mpv_ipc_send_raw(json_line);
}

static void mpv_ipc_poll(void) {
    if (!g_mpv_proc) return;
    mpv_ipc_try_connect();
    if (g_mpv_pipe == INVALID_HANDLE_VALUE) return;

    mpv_ipc_send_raw(
        "{\"command\":[\"get_property\",\"time-pos\"],\"request_id\":1}\n"
        "{\"command\":[\"get_property\",\"duration\"],\"request_id\":2}\n"
        "{\"command\":[\"get_property\",\"pause\"],\"request_id\":3}\n"
    );

    if (g_mpv_pipe == INVALID_HANDLE_VALUE) return;

    DWORD avail = 0;
    if (!PeekNamedPipe(g_mpv_pipe, NULL, 0, NULL, &avail, NULL) || avail == 0) {
        return;
    }

    char buf[8192];
    DWORD to_read = (avail < sizeof(buf) - 1) ? avail : (DWORD)(sizeof(buf) - 1);
    DWORD got = 0;
    if (!ReadFile(g_mpv_pipe, buf, to_read, &got, NULL) || got == 0) {
        return;
    }
    buf[got] = '\0';

    char *p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        const char *end = nl ? nl : (p + strlen(p));
        double rid = 0.0;
        if (json_get_number(p, end, "request_id", &rid)) {
            int id = (int)rid;
            if (id == 1) {
                double val = 0.0;
                if (json_get_number(p, end, "data", &val) && val >= 0.0) g_cached_pos = val;
            } else if (id == 2) {
                double val = 0.0;
                if (json_get_number(p, end, "data", &val) && val > 0.0) g_cached_dur = val;
            } else if (id == 3) {
                if (strstr(p, "\"data\":true"))       g_cached_paused = true;
                else if (strstr(p, "\"data\":false")) g_cached_paused = false;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
}

void video_stop(void) {
    if (g_mpv_pipe != INVALID_HANDLE_VALUE) {
        mpv_ipc_send_raw("{\"command\":[\"quit\"]}\n");
        CloseHandle(g_mpv_pipe);
        g_mpv_pipe = INVALID_HANDLE_VALUE;
    }
    if (g_mpv_proc) {
        if (WaitForSingleObject(g_mpv_proc, 120) == WAIT_TIMEOUT) {
            TerminateProcess(g_mpv_proc, 0);
            WaitForSingleObject(g_mpv_proc, 400);
        }
        CloseHandle(g_mpv_proc);
        g_mpv_proc = NULL;
    }
    if (g_player) {
        IMFPMediaPlayer_Shutdown(g_player);
        IMFPMediaPlayer_Release(g_player);
        g_player = NULL;
    }
    g_mpv_ipc_synced = false;
    g_pipe_name[0]   = '\0';
    g_cached_pos     = 0.0;
    g_cached_dur     = 0.0;
    g_cached_paused  = false;
    g_muted          = false;
    g_rate           = 1.0f;
}

bool video_play(HWND video_hwnd, const char *video_url, const char *audio_url) {
    video_stop();
    if (!video_hwnd || !video_url || video_url[0] == '\0') {
        return false;
    }

    // 1. Primary engine: Embedded mpv (--wid + Direct3D11 + sample-accurate A/V sync)
    char mpv_path[MAX_PATH] = "";
    if (find_mpv_exe(mpv_path, sizeof(mpv_path))) {
        snprintf(g_pipe_name, sizeof(g_pipe_name), "\\\\.\\pipe\\diet_mpv_%lu_%d",
                 (unsigned long)GetCurrentProcessId(), ++g_pipe_seq);

        char *cmd = (char *)malloc(12288);
        if (cmd) {
            unsigned long long wid = (unsigned long long)(uintptr_t)video_hwnd;
            const char *common =
                "--no-config --vo=gpu --gpu-context=d3d11 --hwdec=auto-safe "
                "--no-border --no-osc --no-osd-bar --osd-level=0 "
                "--keep-open=yes --force-window=yes --no-terminal --cache=yes";

            if (audio_url && audio_url[0] != '\0') {
                snprintf(cmd, 12288,
                    "\"%s\" --wid=%llu %s --input-ipc-server=%s --audio-file=\"%s\" \"%s\"",
                    mpv_path, wid, common, g_pipe_name, audio_url, video_url);
            } else {
                snprintf(cmd, 12288,
                    "\"%s\" --wid=%llu %s --input-ipc-server=%s \"%s\"",
                    mpv_path, wid, common, g_pipe_name, video_url);
            }

            STARTUPINFOA si;
            PROCESS_INFORMATION pi;
            memset(&si, 0, sizeof(si));
            memset(&pi, 0, sizeof(pi));
            si.cb = sizeof(si);

            BOOL started = CreateProcessA(
                NULL, cmd, NULL, NULL, FALSE,
                CREATE_NO_WINDOW, NULL, NULL, &si, &pi
            );
            free(cmd);

            if (started) {
                CloseHandle(pi.hThread);
                g_mpv_proc       = pi.hProcess;
                g_mpv_ipc_synced = false;
                g_cached_pos     = 0.0;
                g_cached_dur     = 0.0;
                g_cached_paused  = false;
                g_muted          = false;
                g_rate           = 1.0f;
                return true;
            }
        }
    }

    // 2. Fallback: Windows Media Foundation (muxed streams only if mpv is not installed)
    if (audio_url && audio_url[0] != '\0') {
        return false;
    }

    wchar_t wvurl[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, video_url, -1, wvurl, 4096) <= 0) {
        return false;
    }

    HRESULT hr = MFPCreateMediaPlayer(wvurl, TRUE, 0, NULL, video_hwnd, &g_player);
    if (FAILED(hr) || !g_player) {
        g_player = NULL;
        return false;
    }

    g_muted = false;
    g_rate  = 1.0f;
    IMFPMediaPlayer_SetMute(g_player, FALSE);
    IMFPMediaPlayer_SetVolume(g_player, 1.0f);
    IMFPMediaPlayer_UpdateVideo(g_player);
    return true;
}

void video_toggle_pause(void) {
    if (g_mpv_proc) {
        g_cached_paused = !g_cached_paused;
        mpv_ipc_send("{\"command\":[\"cycle\",\"pause\"]}\n");
        return;
    }
    if (!g_player) return;
    MFP_MEDIAPLAYER_STATE state = MFP_MEDIAPLAYER_STATE_EMPTY;
    if (SUCCEEDED(IMFPMediaPlayer_GetState(g_player, &state))) {
        if (state == MFP_MEDIAPLAYER_STATE_PLAYING) IMFPMediaPlayer_Pause(g_player);
        else                                        IMFPMediaPlayer_Play(g_player);
    }
}

void video_toggle_mute(void) {
    if (g_mpv_proc) {
        g_muted = !g_muted;
        mpv_ipc_send("{\"command\":[\"cycle\",\"mute\"]}\n");
        return;
    }
    if (!g_player) return;
    g_muted = !g_muted;
    IMFPMediaPlayer_SetMute(g_player, g_muted ? TRUE : FALSE);
}

void video_set_rate(float rate) {
    if (g_mpv_proc) {
        g_rate = rate;
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "{\"command\":[\"set_property\",\"speed\",%.2f]}\n", rate);
        mpv_ipc_send(cmd);
        return;
    }
    if (!g_player) return;
    if (SUCCEEDED(IMFPMediaPlayer_SetRate(g_player, rate))) {
        g_rate = rate;
    }
}

float video_get_rate(void) {
    return g_rate;
}

double video_get_position(void) {
    if (g_mpv_proc) return g_cached_pos;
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
    if (g_mpv_proc) return g_cached_dur;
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
    if (seconds < 0.0) seconds = 0.0;
    double dur = video_get_duration();
    if (dur > 0.0 && seconds > dur) seconds = dur;

    if (g_mpv_proc) {
        g_cached_pos = seconds;
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "{\"command\":[\"set_property\",\"time-pos\",%.2f]}\n", seconds);
        mpv_ipc_send(cmd);
        return;
    }
    if (!g_player) return;
    PROPVARIANT var;
    PropVariantInit(&var);
    var.vt            = VT_I8;
    var.hVal.QuadPart = (LONGLONG)(seconds * 10000000.0);
    IMFPMediaPlayer_SetPosition(g_player, &GUID_NULL, &var);
    PropVariantClear(&var);
}

void video_sync_tick(void) {
    if (g_mpv_proc) {
        mpv_ipc_poll();
        return;
    }
    if (g_player) {
        IMFPMediaPlayer_UpdateVideo(g_player);
    }
}

void video_update_rect(void) {
    if (g_player) {
        IMFPMediaPlayer_UpdateVideo(g_player);
    }
}

bool video_is_playing(void) {
    if (g_mpv_proc) return !g_cached_paused;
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