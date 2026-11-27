#ifndef DIET_HTML_H
#define DIET_HTML_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "arena.h"

typedef struct {
    const char *ptr;
    uint32_t    len;
} StrSlice;

typedef enum {
    NODE_DOCUMENT = 0,
    NODE_ELEMENT,
    NODE_TEXT
} NodeType;

typedef enum {
    TAG_NONE = 0,
    TAG_HTML, TAG_HEAD, TAG_TITLE, TAG_STYLE, TAG_SCRIPT, TAG_BODY,
    TAG_MAIN, TAG_ARTICLE, TAG_NAV, TAG_ASIDE, TAG_FOOTER, TAG_HEADER, TAG_FORM,
    TAG_H1, TAG_H2, TAG_H3, TAG_H4, TAG_H5, TAG_H6,
    TAG_P, TAG_DIV, TAG_SPAN, TAG_A,
    TAG_UL, TAG_OL, TAG_LI,
    TAG_BR, TAG_HR,
    TAG_TABLE, TAG_TR, TAG_TD, TAG_TH,
    TAG_PRE, TAG_CODE, TAG_STRONG, TAG_EM,
    TAG_META, TAG_LINK, TAG_IMG, TAG_INPUT,
    TAG_OTHER
} TagId;

typedef struct {
    NodeType type;
    TagId    tag;
    int32_t  parent;
    int32_t  first_child;
    int32_t  last_child;
    int32_t  next_sibling;
    StrSlice text;
    StrSlice href;
    StrSlice src;
} DomNode;

typedef struct {
    DomNode *nodes;
    uint32_t count;
    uint32_t capacity;
} DomTree;

DomTree html_parse(Arena *arena, const char *html, size_t len);
size_t  html_decode_text(StrSlice src, char *dst, size_t dst_cap);

#endif