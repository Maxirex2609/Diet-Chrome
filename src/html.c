#include <ctype.h>
#include <string.h>
#include "html.h"

#define MAX_DOM_NODES 24576

static inline unsigned char ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32) : c;
}

static bool slice_ieq_lit(StrSlice s, const char *lit, uint32_t lit_len) {
    if (s.len != lit_len) return false;
    for (uint32_t i = 0; i < lit_len; i++) {
        if (ascii_lower((unsigned char)s.ptr[i]) != (unsigned char)lit[i]) {
            return false;
        }
    }
    return true;
}

static bool slice_ieq_slice(StrSlice a, StrSlice b) {
    if (a.len != b.len) return false;
    for (uint32_t i = 0; i < a.len; i++) {
        if (ascii_lower((unsigned char)a.ptr[i]) != ascii_lower((unsigned char)b.ptr[i])) {
            return false;
        }
    }
    return true;
}

#define MATCH_TAG(s, lit) slice_ieq_lit((s), (lit), (uint32_t)(sizeof(lit) - 1))

static TagId identify_tag(StrSlice name) {
    switch (name.len) {
        case 1:
            switch (ascii_lower((unsigned char)name.ptr[0])) {
                case 'a': return TAG_A;
                case 'p': return TAG_P;
                case 'b': return TAG_STRONG;
                case 'i': return TAG_EM;
                default:  return TAG_OTHER;
            }
        case 2:
            if (MATCH_TAG(name, "h1")) return TAG_H1;
            if (MATCH_TAG(name, "h2")) return TAG_H2;
            if (MATCH_TAG(name, "h3")) return TAG_H3;
            if (MATCH_TAG(name, "h4")) return TAG_H4;
            if (MATCH_TAG(name, "h5")) return TAG_H5;
            if (MATCH_TAG(name, "h6")) return TAG_H6;
            if (MATCH_TAG(name, "ul")) return TAG_UL;
            if (MATCH_TAG(name, "ol")) return TAG_OL;
            if (MATCH_TAG(name, "li")) return TAG_LI;
            if (MATCH_TAG(name, "br")) return TAG_BR;
            if (MATCH_TAG(name, "hr")) return TAG_HR;
            if (MATCH_TAG(name, "tr")) return TAG_TR;
            if (MATCH_TAG(name, "td")) return TAG_TD;
            if (MATCH_TAG(name, "th")) return TAG_TH;
            if (MATCH_TAG(name, "em")) return TAG_EM;
            return TAG_OTHER;
        case 3:
            if (MATCH_TAG(name, "div")) return TAG_DIV;
            if (MATCH_TAG(name, "pre")) return TAG_PRE;
            if (MATCH_TAG(name, "img")) return TAG_IMG;
            if (MATCH_TAG(name, "nav")) return TAG_NAV;
            return TAG_OTHER;
        case 4:
            if (MATCH_TAG(name, "html")) return TAG_HTML;
            if (MATCH_TAG(name, "head")) return TAG_HEAD;
            if (MATCH_TAG(name, "body")) return TAG_BODY;
            if (MATCH_TAG(name, "main")) return TAG_MAIN;
            if (MATCH_TAG(name, "form")) return TAG_FORM;
            if (MATCH_TAG(name, "span")) return TAG_SPAN;
            if (MATCH_TAG(name, "code")) return TAG_CODE;
            if (MATCH_TAG(name, "meta")) return TAG_META;
            if (MATCH_TAG(name, "link")) return TAG_LINK;
            return TAG_OTHER;
        case 5:
            if (MATCH_TAG(name, "title")) return TAG_TITLE;
            if (MATCH_TAG(name, "style")) return TAG_STYLE;
            if (MATCH_TAG(name, "table")) return TAG_TABLE;
            if (MATCH_TAG(name, "input")) return TAG_INPUT;
            if (MATCH_TAG(name, "aside")) return TAG_ASIDE;
            return TAG_OTHER;
        case 6:
            if (MATCH_TAG(name, "script")) return TAG_SCRIPT;
            if (MATCH_TAG(name, "strong")) return TAG_STRONG;
            if (MATCH_TAG(name, "footer")) return TAG_FOOTER;
            if (MATCH_TAG(name, "header")) return TAG_HEADER;
            return TAG_OTHER;
        case 7:
            if (MATCH_TAG(name, "article")) return TAG_ARTICLE;
            return TAG_OTHER;
        default:
            return TAG_OTHER;
    }
}

static bool is_void_tag(TagId tag, StrSlice name) {
    switch (tag) {
        case TAG_BR:
        case TAG_HR:
        case TAG_META:
        case TAG_LINK:
        case TAG_IMG:
        case TAG_INPUT:
            return true;
        default:
            break;
    }
    return MATCH_TAG(name, "area")  || MATCH_TAG(name, "base")  ||
           MATCH_TAG(name, "col")   || MATCH_TAG(name, "embed") ||
           MATCH_TAG(name, "param") || MATCH_TAG(name, "source")||
           MATCH_TAG(name, "track") || MATCH_TAG(name, "wbr");
}

static int32_t dom_add_node(DomTree *tree, int32_t parent, NodeType type, TagId tag, StrSlice text) {
    if (tree->count >= tree->capacity) {
        return -1;
    }
    int32_t idx = (int32_t)tree->count++;
    DomNode *n = &tree->nodes[idx];
    n->type         = type;
    n->tag          = tag;
    n->parent       = parent;
    n->first_child  = -1;
    n->last_child   = -1;
    n->next_sibling = -1;
    n->text         = text;
    n->href.ptr     = NULL;
    n->href.len     = 0;
    n->src.ptr      = NULL;
    n->src.len      = 0;

    if (parent >= 0) {
        DomNode *p = &tree->nodes[parent];
        if (p->first_child < 0) {
            p->first_child = idx;
            p->last_child  = idx;
        } else {
            tree->nodes[p->last_child].next_sibling = idx;
            p->last_child = idx;
        }
    }
    return idx;
}

static size_t skip_raw_text(const char *html, size_t len, size_t pos, const char *end_tag, uint32_t et_len) {
    while (pos + et_len + 2 < len) {
        if (html[pos] == '<' && html[pos + 1] == '/') {
            StrSlice cand = { html + pos + 2, et_len };
            if (slice_ieq_lit(cand, end_tag, et_len)) {
                size_t p = pos + 2 + et_len;
                while (p < len && html[p] != '>') {
                    p++;
                }
                return (p < len) ? (p + 1) : len;
            }
        }
        pos++;
    }
    return len;
}

static bool is_tag_char(unsigned char c) {
    return isalnum(c) || c == '-' || c == '_';
}

DomTree html_parse(Arena *arena, const char *html, size_t len) {
    DomTree tree = {0};
    if (!arena || !html || len == 0) {
        return tree;
    }

    uint32_t cap = (uint32_t)(len / 8) + 256;
    if (cap > MAX_DOM_NODES) cap = MAX_DOM_NODES;

    tree.nodes = (DomNode *)arena_alloc(arena, (size_t)cap * sizeof(DomNode), 8);
    if (!tree.nodes) {
        return tree;
    }
    tree.capacity = cap;
    tree.count    = 0;

    StrSlice empty = { NULL, 0 };
    int32_t current = dom_add_node(&tree, -1, NODE_DOCUMENT, TAG_NONE, empty);
    size_t pos = 0;

    while (pos < len) {
        if (html[pos] != '<') {
            size_t text_start = pos;
            while (pos < len && html[pos] != '<') {
                pos++;
            }
            bool has_visible = false;
            for (size_t k = text_start; k < pos; k++) {
                if (!isspace((unsigned char)html[k])) {
                    has_visible = true;
                    break;
                }
            }
            if (has_visible) {
                StrSlice txt = { html + text_start, (uint32_t)(pos - text_start) };
                dom_add_node(&tree, current, NODE_TEXT, TAG_NONE, txt);
            }
            continue;
        }

        if (pos + 3 < len && html[pos + 1] == '!' && html[pos + 2] == '-' && html[pos + 3] == '-') {
            pos += 4;
            while (pos + 2 < len && !(html[pos] == '-' && html[pos + 1] == '-' && html[pos + 2] == '>')) {
                pos++;
            }
            pos = (pos + 2 < len) ? (pos + 3) : len;
            continue;
        }

        if (pos + 1 < len && (html[pos + 1] == '!' || html[pos + 1] == '?')) {
            while (pos < len && html[pos] != '>') pos++;
            if (pos < len) pos++;
            continue;
        }

        if (pos + 1 < len && html[pos + 1] == '/') {
            pos += 2;
            while (pos < len && isspace((unsigned char)html[pos])) pos++;
            size_t name_start = pos;
            while (pos < len && is_tag_char((unsigned char)html[pos])) pos++;
            StrSlice close_name = { html + name_start, (uint32_t)(pos - name_start) };
            while (pos < len && html[pos] != '>') pos++;
            if (pos < len) pos++;

            int32_t probe = current;
            while (probe > 0) {
                if (slice_ieq_slice(tree.nodes[probe].text, close_name)) {
                    current = tree.nodes[probe].parent;
                    break;
                }
                probe = tree.nodes[probe].parent;
            }
            continue;
        }

        pos++;
        size_t name_start = pos;
        while (pos < len && is_tag_char((unsigned char)html[pos])) pos++;
        if (pos == name_start) {
            continue;
        }

        StrSlice tag_name = { html + name_start, (uint32_t)(pos - name_start) };
        TagId tag_id = identify_tag(tag_name);
        StrSlice href_val = { NULL, 0 };
        StrSlice src_val  = { NULL, 0 };
        bool self_closing = false;

        while (pos < len && html[pos] != '>') {
            while (pos < len && isspace((unsigned char)html[pos])) pos++;
            if (pos >= len || html[pos] == '>') break;
            if (html[pos] == '/' && pos + 1 < len && html[pos + 1] == '>') {
                self_closing = true;
                pos++;
                break;
            }

            size_t attr_start = pos;
            while (pos < len && !isspace((unsigned char)html[pos]) && html[pos] != '=' && html[pos] != '>') {
                pos++;
            }
            StrSlice attr_name = { html + attr_start, (uint32_t)(pos - attr_start) };
            while (pos < len && isspace((unsigned char)html[pos])) pos++;

            StrSlice attr_val = { NULL, 0 };
            if (pos < len && html[pos] == '=') {
                pos++;
                while (pos < len && isspace((unsigned char)html[pos])) pos++;
                if (pos < len && (html[pos] == '"' || html[pos] == '\'')) {
                    char quote = html[pos++];
                    size_t val_start = pos;
                    while (pos < len && html[pos] != quote) pos++;
                    attr_val.ptr = html + val_start;
                    attr_val.len = (uint32_t)(pos - val_start);
                    if (pos < len) pos++;
                } else {
                    size_t val_start = pos;
                    while (pos < len && !isspace((unsigned char)html[pos]) && html[pos] != '>') pos++;
                    attr_val.ptr = html + val_start;
                    attr_val.len = (uint32_t)(pos - val_start);
                }
            }

            if (tag_id == TAG_A && MATCH_TAG(attr_name, "href")) {
                href_val = attr_val;
            } else if (tag_id == TAG_IMG && MATCH_TAG(attr_name, "src")) {
                src_val = attr_val;
            }
        }
        if (pos < len && html[pos] == '>') pos++;

        int32_t node_idx = dom_add_node(&tree, current, NODE_ELEMENT, tag_id, tag_name);
        if (node_idx >= 0) {
            tree.nodes[node_idx].href = href_val;
            tree.nodes[node_idx].src  = src_val;
        }

        if (!self_closing && tag_id == TAG_SCRIPT) {
            pos = skip_raw_text(html, len, pos, "script", 6);
        } else if (!self_closing && tag_id == TAG_STYLE) {
            pos = skip_raw_text(html, len, pos, "style", 5);
        } else if (!self_closing && !is_void_tag(tag_id, tag_name) && node_idx >= 0) {
            current = node_idx;
        }
    }

    return tree;
}

typedef struct {
    const char *name;
    uint32_t    len;
    const char *utf8;
    uint32_t    utf8_len;
} HtmlEntity;

static const HtmlEntity ENTITIES[] = {
    { "&amp;",   5, "&",            1 },
    { "&lt;",    4, "<",            1 },
    { "&gt;",    4, ">",            1 },
    { "&quot;",  6, "\"",           1 },
    { "&#39;",   5, "'",            1 },
    { "&#x27;",  6, "'",            1 },
    { "&nbsp;",  6, " ",            1 },
    { "&mdash;", 7, "\xE2\x80\x94", 3 },
    { "&ndash;", 7, "\xE2\x80\x93", 3 },
    { "&copy;",  6, "\xC2\xA9",     2 },
};

size_t html_decode_text(StrSlice src, char *dst, size_t dst_cap) {
    if (!src.ptr || src.len == 0 || !dst || dst_cap == 0) {
        if (dst && dst_cap > 0) dst[0] = '\0';
        return 0;
    }

    size_t out = 0;
    bool in_space = true;

    for (uint32_t i = 0; i < src.len && out + 4 < dst_cap; ) {
        unsigned char c = (unsigned char)src.ptr[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!in_space) {
                dst[out++] = ' ';
                in_space = true;
            }
            i++;
            continue;
        }

        in_space = false;
        if (c == '&') {
            uint32_t rem = src.len - i;
            bool decoded = false;
            for (size_t e = 0; e < sizeof(ENTITIES) / sizeof(ENTITIES[0]); e++) {
                if (rem >= ENTITIES[e].len && memcmp(src.ptr + i, ENTITIES[e].name, ENTITIES[e].len) == 0) {
                    memcpy(dst + out, ENTITIES[e].utf8, ENTITIES[e].utf8_len);
                    out += ENTITIES[e].utf8_len;
                    i += ENTITIES[e].len;
                    decoded = true;
                    break;
                }
            }
            if (decoded) continue;
        }

        dst[out++] = (char)c;
        i++;
    }

    while (out > 0 && dst[out - 1] == ' ') {
        out--;
    }
    dst[out] = '\0';
    return out;
}