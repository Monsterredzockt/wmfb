#ifndef WMFB_HISTORY_H
#define WMFB_HISTORY_H

#include <stdbool.h>

#define WMFB_HISTORY_MAX 128

typedef struct {
    char **items;
    int count;
    int index;
    int capacity;
} NavHistory;

void history_init(NavHistory *h);
void history_free(NavHistory *h);

/* Pushes path after current index, discarding any forward entries. */
void history_push(NavHistory *h, const char *path);

bool history_can_back(const NavHistory *h);
bool history_can_forward(const NavHistory *h);

/* Returns pointer owned by NavHistory, or NULL if not possible. */
const char *history_back(NavHistory *h);
const char *history_forward(NavHistory *h);
const char *history_current(const NavHistory *h);

#endif
