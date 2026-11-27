#ifndef DIET_VIDEO_H
#define DIET_VIDEO_H

#include <stdbool.h>
#include <stddef.h>
#include <windows.h>

typedef struct {
    bool ok;
    char title[256];
    char channel[128];
    char stream_url[4096];
    char error[256];
} VideoMeta;

bool      video_is_supported_url(const char *url);
VideoMeta video_resolve_url(const char *url, int max_height);
bool      video_play(HWND video_hwnd, const char *stream_url);
void      video_stop(void);
void      video_toggle_pause(void);
void      video_toggle_mute(void);
void      video_set_rate(float rate);
float     video_get_rate(void);
double    video_get_position(void);
double    video_get_duration(void);
void      video_seek(double seconds);
void      video_update_rect(void);
bool      video_is_playing(void);
bool      video_is_muted(void);

#endif