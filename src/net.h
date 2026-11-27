#ifndef DIET_NET_H
#define DIET_NET_H

#include <stdbool.h>
#include <stddef.h>
#include "arena.h"

typedef struct {
    char  *data;
    size_t length;
    int    status_code;
    bool   ok;
} HttpResponse;

HttpResponse http_get(Arena *arena, const char *url);

#endif