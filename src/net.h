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

void         net_init(void);
void         net_shutdown(void);
HttpResponse http_get(Arena *arena, const char *url);
bool         http_get_malloc(const char *url, char **out_data, size_t *out_len, int *out_status);

#endif