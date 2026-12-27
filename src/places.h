#ifndef WMFB_PLACES_H
#define WMFB_PLACES_H

#include <limits.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct {
    char label[64];
    char path[PATH_MAX];
} PlaceEntry;

typedef struct {
    PlaceEntry *entries;
    int count;
    int capacity;
} PlaceList;

void places_init(PlaceList *list);
void places_free(PlaceList *list);

/* Discovers standard user directories and mount points. */
void places_discover(PlaceList *list);

#endif
