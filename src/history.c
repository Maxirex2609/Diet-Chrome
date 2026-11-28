#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "history.h"

static HistoryEntry g_entries[MAX_HISTORY_ENTRIES];
static int          g_count = 0;
static char         g_path[MAX_PATH] = "";

static void copy_clean(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        char c = src[i];
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        dst[j++] = c;
    }
    dst[j] = '\0';
}

static void build_history_path(void) {
    char local[MAX_PATH] = "";
    if (GetEnvironmentVariableA("LOCALAPPDATA", local, sizeof(local)) > 0) {
        char dir[MAX_PATH];
        snprintf(dir, sizeof(dir), "%s\\DietChrome", local);
        CreateDirectoryA(dir, NULL);
        snprintf(g_path, sizeof(g_path), "%s\\history.tsv", dir);
    } else {
        snprintf(g_path, sizeof(g_path), "diet_history.tsv");
    }
}

void history_init(void) {
    build_history_path();
    g_count = 0;

    FILE *f = fopen(g_path, "rb");
    if (!f) return;

    char line[1400];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
            line[--len] = '\0';
        }
        if (len == 0) continue;

        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t2 = '\0';

        // Insert newest at index 0
        if (g_count == MAX_HISTORY_ENTRIES) {
            memmove(&g_entries[1], &g_entries[0], (MAX_HISTORY_ENTRIES - 1) * sizeof(HistoryEntry));
        } else {
            if (g_count > 0) {
                memmove(&g_entries[1], &g_entries[0], (size_t)g_count * sizeof(HistoryEntry));
            }
            g_count++;
        }
        copy_clean(g_entries[0].timestamp, sizeof(g_entries[0].timestamp), line);
        copy_clean(g_entries[0].title,     sizeof(g_entries[0].title),     t1 + 1);
        copy_clean(g_entries[0].url,       sizeof(g_entries[0].url),       t2 + 1);
    }
    fclose(f);
}

void history_record(const char *url, const char *title) {
    if (!url || strncmp(url, "http", 4) != 0) return;

    // Skip duplicate consecutive entry
    if (g_count > 0 && strcmp(g_entries[0].url, url) == 0) {
        if (title && title[0] != '\0') {
            copy_clean(g_entries[0].title, sizeof(g_entries[0].title), title);
        }
        return;
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    char ts[24];
    snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);

    const char *use_title = (title && title[0] != '\0') ? title : url;

    if (g_count == MAX_HISTORY_ENTRIES) {
        memmove(&g_entries[1], &g_entries[0], (MAX_HISTORY_ENTRIES - 1) * sizeof(HistoryEntry));
    } else {
        if (g_count > 0) {
            memmove(&g_entries[1], &g_entries[0], (size_t)g_count * sizeof(HistoryEntry));
        }
        g_count++;
    }
    copy_clean(g_entries[0].timestamp, sizeof(g_entries[0].timestamp), ts);
    copy_clean(g_entries[0].title,     sizeof(g_entries[0].title),     use_title);
    copy_clean(g_entries[0].url,       sizeof(g_entries[0].url),       url);

    FILE *f = fopen(g_path, "ab");
    if (f) {
        fprintf(f, "%s\t%s\t%s\n", g_entries[0].timestamp, g_entries[0].title, g_entries[0].url);
        fclose(f);
    }
}

int history_count(void) {
    return g_count;
}

const HistoryEntry *history_get(int idx) {
    if (idx < 0 || idx >= g_count) return NULL;
    return &g_entries[idx];
}

void history_clear(void) {
    g_count = 0;
    if (g_path[0] != '\0') {
        DeleteFileA(g_path);
    }
}