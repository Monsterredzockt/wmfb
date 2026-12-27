#define _XOPEN_SOURCE 700
#include "history.h"

#include <stdlib.h>
#include <string.h>

void history_init(NavHistory *h) {
    if (!h) {
        return;
    }
    h->items = NULL;
    h->count = 0;
    h->index = -1;
    h->capacity = 0;
}

void history_free(NavHistory *h) {
    if (!h) {
        return;
    }
    for (int i = 0; i < h->count; i++) {
        free(h->items[i]);
    }
    free(h->items);
    h->items = NULL;
    h->count = 0;
    h->index = -1;
    h->capacity = 0;
}

static bool history_ensure_capacity(NavHistory *h, int needed) {
    if (needed <= h->capacity) {
        return true;
    }
    int new_cap = (h->capacity > 0) ? h->capacity * 2 : 16;
    while (new_cap < needed) {
        new_cap *= 2;
    }
    char **new_items = realloc(h->items, (size_t)new_cap * sizeof(char *));
    if (!new_items) {
        return false;
    }
    h->items = new_items;
    h->capacity = new_cap;
    return true;
}

void history_push(NavHistory *h, const char *path) {
    if (!h || !path || path[0] == '\0') {
        return;
    }

    /* Avoid duplicating the current directory consecutively. */
    if (h->index >= 0 && h->index < h->count && strcmp(h->items[h->index], path) == 0) {
        return;
    }

    /* Drop any forward history branch. */
    for (int i = h->index + 1; i < h->count; i++) {
        free(h->items[i]);
        h->items[i] = NULL;
    }
    h->count = h->index + 1;

    /* Enforce upper bound by discarding the oldest entry. */
    if (h->count >= WMFB_HISTORY_MAX) {
        free(h->items[0]);
        memmove(&h->items[0], &h->items[1], (size_t)(h->count - 1) * sizeof(char *));
        h->count--;
        h->index--;
    }

    char *copy = strdup(path);
    if (!copy) {
        return;
    }

    if (!history_ensure_capacity(h, h->count + 1)) {
        free(copy);
        return;
    }

    h->items[h->count++] = copy;
    h->index = h->count - 1;
}

bool history_can_back(const NavHistory *h) {
    return (h && h->index > 0);
}

bool history_can_forward(const NavHistory *h) {
    return (h && h->index >= 0 && h->index + 1 < h->count);
}

const char *history_back(NavHistory *h) {
    if (!history_can_back(h)) {
        return NULL;
    }
    h->index--;
    return h->items[h->index];
}

const char *history_forward(NavHistory *h) {
    if (!history_can_forward(h)) {
        return NULL;
    }
    h->index++;
    return h->items[h->index];
}

const char *history_current(const NavHistory *h) {
    if (!h || h->index < 0 || h->index >= h->count) {
        return NULL;
    }
    return h->items[h->index];
}
