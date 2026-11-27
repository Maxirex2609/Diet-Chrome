#ifndef DIET_ARENA_H
#define DIET_ARENA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *base;
    size_t reserved;
    size_t committed;
    size_t offset;
} Arena;

bool  arena_init(Arena *a, size_t reserve_bytes);
void *arena_alloc(Arena *a, size_t size, size_t align);
void  arena_reset(Arena *a);
void  arena_decommit(Arena *a);
void  arena_destroy(Arena *a);

#endif