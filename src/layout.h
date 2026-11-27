#ifndef DIET_LAYOUT_H
#define DIET_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "arena.h"
#include "html.h"

typedef enum {
    FONT_BODY = 0,
    FONT_H1,
    FONT_H2,
    FONT_H3,
    FONT_BOLD,
    FONT_ITALIC,
    FONT_LINK,
    FONT_MONO
} FontStyle;

typedef enum {
    ITEM_TEXT = 0,
    ITEM_HR,
    ITEM_IMAGE
} LayoutItemType;

typedef struct {
    LayoutItemType type;
    FontStyle      style;
    int            x;
    int            y;
    int            w;
    int            h;
    const char    *text;
    int            text_len;
    StrSlice       href;
    int            image_id;
} LayoutItem;

typedef struct {
    LayoutItem *items;
    uint32_t    count;
    uint32_t    capacity;
    int         content_height;
} DisplayList;

typedef int (*MeasureTextFn)(void *ctx, FontStyle style, const char *text, int len, int *out_height);
typedef int (*ResolveImageFn)(void *ctx, StrSlice src, int *out_w, int *out_h);

DisplayList layout_build(
    Arena         *arena,
    const DomTree *dom,
    int            viewport_w,
    int            top_y,
    bool           reader_mode,
    MeasureTextFn  measure_fn,
    void          *measure_ctx,
    ResolveImageFn image_fn,
    void          *image_ctx
);

const LayoutItem *layout_hit_test(const DisplayList *dl, int doc_x, int doc_y);
bool url_resolve(const char *base_url, StrSlice href, char *out, size_t out_cap);

#endif