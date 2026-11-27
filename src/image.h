#ifndef DIET_IMAGE_H
#define DIET_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_PAGE_IMAGES 32

bool image_system_init(void);
void image_system_shutdown(void);
int  image_load_from_memory(const uint8_t *data, size_t len, int *out_w, int *out_h);
bool image_get_bitmap(int id, void **out_hbmp, int *out_w, int *out_h);
void image_cache_clear(void);

#endif