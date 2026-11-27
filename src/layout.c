#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "layout.h"

#define MAX_LAYOUT_ITEMS 32768

typedef struct {
    Arena         *arena;
    const DomTree *dom;
    DisplayList   *dl;
    bool           reader_mode;
    MeasureTextFn  measure_fn;
    void          *measure_ctx;
    ResolveImageFn image_fn;
    void          *image_ctx;
    int            base_left;
    int            left_x;
    int            right_x;
    int            cursor_x;
    int            cursor_y;
    int            line_h;
} LayoutState;

static void emit_item(LayoutState *st, LayoutItem item) {
    if (st->dl->count < st->dl->capacity) {
        st->dl->items[st->dl->count++] = item;
    }
}

static void flush_line(LayoutState *st) {
    if (st->cursor_x > st->left_x || st->line_h > 0) {
        int advance = (st->line_h > 0) ? (st->line_h + 5) : 18;
        st->cursor_y += advance;
        st->cursor_x  = st->left_x;
        st->line_h    = 0;
    }
}

static bool is_block_tag(TagId tag) {
    switch (tag) {
        case TAG_HTML: case TAG_BODY: case TAG_MAIN: case TAG_ARTICLE:
        case TAG_DIV: case TAG_HEADER: case TAG_FOOTER: case TAG_NAV: case TAG_ASIDE:
        case TAG_H1: case TAG_H2: case TAG_H3:
        case TAG_H4: case TAG_H5: case TAG_H6:
        case TAG_P: case TAG_UL: case TAG_OL: case TAG_LI:
        case TAG_TABLE: case TAG_TR: case TAG_PRE:
        case TAG_HR: case TAG_BR:
            return true;
        default:
            return false;
    }
}

static int32_t find_tag_dfs(const DomTree *dom, int32_t idx, TagId target) {
    if (idx < 0 || (uint32_t)idx >= dom->count) return -1;
    const DomNode *n = &dom->nodes[idx];
    if (n->type == NODE_ELEMENT && n->tag == target) {
        return idx;
    }
    for (int32_t c = n->first_child; c >= 0; c = dom->nodes[c].next_sibling) {
        int32_t found = find_tag_dfs(dom, c, target);
        if (found >= 0) return found;
    }
    return -1;
}

static void layout_emit_text(LayoutState *st, const char *text, int len, FontStyle style, StrSlice href) {
    if (!text || len <= 0) return;

    bool need_leading_space = (st->cursor_x > st->left_x);
    int space_w = 0, space_h = 0;
    if (need_leading_space) {
        space_w = st->measure_fn(st->measure_ctx, style, " ", 1, &space_h);
    }

    int i = 0;
    while (i < len) {
        while (i < len && text[i] == ' ') i++;
        if (i >= len) break;

        if (need_leading_space) {
            if (st->cursor_x + space_w < st->right_x) {
                st->cursor_x += space_w;
            }
            need_leading_space = false;
        }

        int seg_start = i;
        int seg_end   = i;
        int seg_w     = 0;
        int seg_h     = 0;
        int avail     = st->right_x - st->cursor_x;

        while (i < len) {
            int word_end = i;
            while (word_end < len && text[word_end] != ' ') word_end++;

            int cand_len = word_end - seg_start;
            int cand_h = 0;
            int cand_w = st->measure_fn(st->measure_ctx, style, text + seg_start, cand_len, &cand_h);

            if (cand_w <= avail) {
                seg_end = word_end;
                seg_w   = cand_w;
                seg_h   = cand_h;
                i       = word_end;
                while (i < len && text[i] == ' ') i++;
            } else {
                if (seg_end == seg_start) {
                    if (st->cursor_x > st->left_x) {
                        flush_line(st);
                        avail = st->right_x - st->cursor_x;
                        continue;
                    }
                    seg_end = word_end;
                    seg_w   = cand_w;
                    seg_h   = cand_h;
                    i       = word_end;
                }
                break;
            }
        }

        int out_len = seg_end - seg_start;
        if (out_len > 0) {
            char *copy = (char *)arena_alloc(st->arena, (size_t)out_len + 1, 1);
            if (!copy) return;
            memcpy(copy, text + seg_start, (size_t)out_len);
            copy[out_len] = '\0';

            LayoutItem item;
            memset(&item, 0, sizeof(item));
            item.type     = ITEM_TEXT;
            item.style    = style;
            item.x        = st->cursor_x;
            item.y        = st->cursor_y;
            item.w        = seg_w;
            item.h        = seg_h;
            item.text     = copy;
            item.text_len = out_len;
            item.href     = href;
            item.image_id = -1;
            emit_item(st, item);

            st->cursor_x += seg_w;
            if (seg_h > st->line_h) st->line_h = seg_h;
        }

        if (i < len) {
            flush_line(st);
        }
    }
}

static void walk_dom(LayoutState *st, int32_t idx, FontStyle cur_style, StrSlice cur_href) {
    if (idx < 0 || (uint32_t)idx >= st->dom->count) return;
    const DomNode *n = &st->dom->nodes[idx];

    if (n->type == NODE_DOCUMENT) {
        for (int32_t c = n->first_child; c >= 0; c = st->dom->nodes[c].next_sibling) {
            walk_dom(st, c, cur_style, cur_href);
        }
        return;
    }

    if (n->type == NODE_ELEMENT) {
        if (n->tag == TAG_HEAD || n->tag == TAG_SCRIPT || n->tag == TAG_STYLE) {
            return;
        }
        if (st->reader_mode && (n->tag == TAG_NAV || n->tag == TAG_ASIDE || n->tag == TAG_FOOTER || n->tag == TAG_FORM)) {
            return;
        }

        if (n->tag == TAG_IMG && n->src.len > 0 && st->image_fn) {
            int img_w = 0, img_h = 0;
            int img_id = st->image_fn(st->image_ctx, n->src, &img_w, &img_h);
            if (img_id >= 0 && img_w >= 24 && img_h >= 24) {
                flush_line(st);
                int max_w = st->right_x - st->left_x;
                if (max_w > 540) max_w = 540;
                int max_h = 420;
                int disp_w = img_w;
                int disp_h = img_h;
                if (disp_w > max_w) {
                    disp_h = (int)((long long)disp_h * max_w / disp_w);
                    disp_w = max_w;
                }
                if (disp_h > max_h) {
                    disp_w = (int)((long long)disp_w * max_h / disp_h);
                    disp_h = max_h;
                }
                if (disp_w < 1) disp_w = 1;
                if (disp_h < 1) disp_h = 1;

                st->cursor_y += 6;
                LayoutItem im;
                memset(&im, 0, sizeof(im));
                im.type     = ITEM_IMAGE;
                im.x        = st->left_x;
                im.y        = st->cursor_y;
                im.w        = disp_w;
                im.h        = disp_h;
                im.href     = cur_href;
                im.image_id = img_id;
                emit_item(st, im);
                st->cursor_y += disp_h + 10;
            }
            return;
        }

        if (n->tag == TAG_BR) {
            flush_line(st);
            return;
        }

        if (n->tag == TAG_HR) {
            flush_line(st);
            st->cursor_y += 6;
            LayoutItem hr;
            memset(&hr, 0, sizeof(hr));
            hr.type     = ITEM_HR;
            hr.x        = st->left_x;
            hr.y        = st->cursor_y;
            hr.w        = st->right_x - st->left_x;
            hr.h        = 1;
            hr.image_id = -1;
            emit_item(st, hr);
            st->cursor_y += 12;
            return;
        }

        bool block = is_block_tag(n->tag);
        if (block) {
            flush_line(st);
            if (n->tag == TAG_H1) st->cursor_y += 14;
            else if (n->tag == TAG_H2 || n->tag == TAG_H3) st->cursor_y += 10;
            else if (n->tag == TAG_P || n->tag == TAG_TR || n->tag == TAG_LI) st->cursor_y += 4;
        }

        int saved_left = st->left_x;
        if (n->tag == TAG_LI) {
            st->left_x += 20;
            st->cursor_x = st->left_x;
            StrSlice no_href = { NULL, 0 };
            layout_emit_text(st, "\xE2\x80\xA2", 3, FONT_BOLD, no_href);
        }

        FontStyle next_style = cur_style;
        StrSlice  next_href  = cur_href;

        if      (n->tag == TAG_H1) next_style = FONT_H1;
        else if (n->tag == TAG_H2) next_style = FONT_H2;
        else if (n->tag == TAG_H3 || n->tag == TAG_H4) next_style = FONT_H3;
        else if (n->tag == TAG_PRE || n->tag == TAG_CODE) next_style = FONT_MONO;
        else if (n->tag == TAG_STRONG && cur_style == FONT_BODY) next_style = FONT_BOLD;
        else if (n->tag == TAG_EM     && cur_style == FONT_BODY) next_style = FONT_ITALIC;
        else if (n->tag == TAG_A) {
            if (cur_style == FONT_BODY || cur_style == FONT_BOLD || cur_style == FONT_ITALIC) {
                next_style = FONT_LINK;
            }
            if (n->href.len > 0) {
                next_href = n->href;
            }
        }

        for (int32_t c = n->first_child; c >= 0; c = st->dom->nodes[c].next_sibling) {
            walk_dom(st, c, next_style, next_href);
        }

        if (n->tag == TAG_TD || n->tag == TAG_TH) {
            if (st->cursor_x > st->left_x && st->cursor_x + 8 < st->right_x) {
                st->cursor_x += 8;
            }
        }

        st->left_x = saved_left;
        if (block) {
            flush_line(st);
            if (n->tag == TAG_H1 || n->tag == TAG_H2 || n->tag == TAG_P) {
                st->cursor_y += 6;
            }
        }
        return;
    }

    if (n->type == NODE_TEXT) {
        char buf[4096];
        size_t len = html_decode_text(n->text, buf, sizeof(buf));
        if (len > 0) {
            layout_emit_text(st, buf, (int)len, cur_style, cur_href);
        }
    }
}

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
) {
    DisplayList dl = {0};
    if (!arena || !dom || dom->count == 0 || !measure_fn) {
        return dl;
    }

    uint32_t cap = dom->count + 512;
    if (cap > MAX_LAYOUT_ITEMS) cap = MAX_LAYOUT_ITEMS;

    dl.items = (LayoutItem *)arena_alloc(arena, (size_t)cap * sizeof(LayoutItem), 8);
    if (!dl.items) {
        return dl;
    }
    dl.capacity = cap;
    dl.count    = 0;

    int content_w = (viewport_w > 920) ? 840 : (viewport_w - 60);
    if (content_w < 200) content_w = 200;
    int margin_x = (viewport_w - content_w) / 2;
    if (margin_x < 20) margin_x = 20;

    LayoutState st;
    st.arena       = arena;
    st.dom         = dom;
    st.dl          = &dl;
    st.reader_mode = reader_mode;
    st.measure_fn  = measure_fn;
    st.measure_ctx = measure_ctx;
    st.image_fn    = image_fn;
    st.image_ctx   = image_ctx;
    st.base_left   = margin_x;
    st.left_x      = margin_x;
    st.right_x     = margin_x + content_w;
    st.cursor_x    = margin_x;
    st.cursor_y    = top_y;
    st.line_h      = 0;

    int32_t root = 0;
    if (reader_mode) {
        int32_t main_idx = find_tag_dfs(dom, 0, TAG_MAIN);
        if (main_idx >= 0) {
            root = main_idx;
        }
    }

    StrSlice no_href = { NULL, 0 };
    walk_dom(&st, root, FONT_BODY, no_href);
    flush_line(&st);

    dl.content_height = st.cursor_y + 40;
    return dl;
}

const LayoutItem *layout_hit_test(const DisplayList *dl, int doc_x, int doc_y) {
    if (!dl || !dl->items) return NULL;
    for (uint32_t i = 0; i < dl->count; i++) {
        const LayoutItem *it = &dl->items[i];
        if ((it->type == ITEM_TEXT || it->type == ITEM_IMAGE) && it->href.len > 0) {
            if (doc_x >= it->x && doc_x <= it->x + it->w &&
                doc_y >= it->y && doc_y <= it->y + it->h) {
                return it;
            }
        }
    }
    return NULL;
}

bool url_resolve(const char *base_url, StrSlice href, char *out, size_t out_cap) {
    if (!base_url || !href.ptr || href.len == 0 || !out || out_cap < 16) {
        return false;
    }

    const char *p = href.ptr;
    uint32_t len  = href.len;
    while (len > 0 && isspace((unsigned char)*p)) { p++; len--; }
    while (len > 0 && isspace((unsigned char)p[len - 1])) { len--; }
    if (len == 0 || p[0] == '#') return false;

    if ((len >= 11 && memcmp(p, "javascript:", 11) == 0) ||
        (len >= 7  && memcmp(p, "mailto:", 7) == 0) ||
        (len >= 5  && memcmp(p, "data:", 5) == 0)) {
        return false;
    }

    if ((len >= 7 && memcmp(p, "http://", 7) == 0) ||
        (len >= 8 && memcmp(p, "https://", 8) == 0)) {
        if (len + 1 > out_cap) return false;
        memcpy(out, p, len);
        out[len] = '\0';
        return true;
    }

    if (len >= 2 && p[0] == '/' && p[1] == '/') {
        int n = snprintf(out, out_cap, "https:%.*s", (int)len, p);
        return n > 0 && (size_t)n < out_cap;
    }

    const char *scheme_end = strstr(base_url, "://");
    if (!scheme_end) return false;
    const char *host_start = scheme_end + 3;
    const char *path_start = strchr(host_start, '/');
    size_t origin_len = path_start ? (size_t)(path_start - base_url) : strlen(base_url);

    if (p[0] == '/') {
        int n = snprintf(out, out_cap, "%.*s%.*s", (int)origin_len, base_url, (int)len, p);
        return n > 0 && (size_t)n < out_cap;
    }

    const char *last_slash = path_start ? strrchr(path_start, '/') : NULL;
    if (last_slash) {
        size_t dir_len = (size_t)(last_slash - base_url) + 1;
        int n = snprintf(out, out_cap, "%.*s%.*s", (int)dir_len, base_url, (int)len, p);
        return n > 0 && (size_t)n < out_cap;
    } else {
        int n = snprintf(out, out_cap, "%.*s/%.*s", (int)origin_len, base_url, (int)len, p);
        return n > 0 && (size_t)n < out_cap;
    }
}