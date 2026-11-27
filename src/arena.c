#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include "arena.h"

static const size_t COMMIT_CHUNK = 64 * 1024; // 64 KB physical RAM increments

bool arena_init(Arena *a, size_t reserve_bytes) {
    a->base = (uint8_t *)VirtualAlloc(NULL, reserve_bytes, MEM_RESERVE, PAGE_READWRITE);
    if (!a->base) {
        return false;
    }
    a->reserved  = reserve_bytes;
    a->committed = 0;
    a->offset    = 0;
    return true;
}

void *arena_alloc(Arena *a, size_t size, size_t align) {
    if (!a || !a->base || size == 0) {
        return NULL;
    }
    if (align == 0) {
        align = 1;
    }

    size_t aligned = (a->offset + (align - 1)) & ~(align - 1);
    if (aligned > a->reserved || size > a->reserved - aligned) {
        return NULL; // Out of reserved virtual space
    }

    size_t new_offset = aligned + size;
    if (new_offset > a->committed) {
        size_t target = (new_offset + (COMMIT_CHUNK - 1)) & ~(COMMIT_CHUNK - 1);
        if (target > a->reserved) {
            target = a->reserved;
        }
        size_t delta = target - a->committed;
        if (!VirtualAlloc(a->base + a->committed, delta, MEM_COMMIT, PAGE_READWRITE)) {
            return NULL;
        }
        a->committed = target;
    }

    void *ptr = a->base + aligned;
    a->offset = new_offset;
    memset(ptr, 0, size);
    return ptr;
}

void arena_reset(Arena *a) {
    if (a) {
        a->offset = 0;
    }
}

void arena_decommit(Arena *a) {
    if (a && a->base && a->committed > 0) {
        VirtualFree(a->base, a->committed, MEM_DECOMMIT);
        a->committed = 0;
        a->offset    = 0;
    }
}

void arena_destroy(Arena *a) {
    if (a && a->base) {
        VirtualFree(a->base, 0, MEM_RELEASE);
        a->base      = NULL;
        a->reserved  = 0;
        a->committed = 0;
        a->offset    = 0;
    }
}