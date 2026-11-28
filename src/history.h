#ifndef DIET_HISTORY_H
#define DIET_HISTORY_H

#include <stdbool.h>

#define MAX_HISTORY_ENTRIES 200

typedef struct {
    char timestamp[24];
    char title[128];
    char url[1024];
} HistoryEntry;

void                history_init(void);
void                history_record(const char *url, const char *title);
int                 history_count(void);
const HistoryEntry *history_get(int idx);
void                history_clear(void);

#endif