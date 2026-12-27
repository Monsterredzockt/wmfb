#define _XOPEN_SOURCE 700
#include "places.h"

#include <dirent.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool is_existing_dir(const char *path) {
    struct stat st;
    if (!path || path[0] == '\0') {
        return false;
    }
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

static bool place_already_added(const PlaceList *list, const char *path) {
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->entries[i].path, path) == 0) {
            return true;
        }
    }
    return false;
}

static void add_place(PlaceList *list, const char *label, const char *path) {
    if (!list || !label || !path || !is_existing_dir(path)) {
        return;
    }
    if (place_already_added(list, path)) {
        return;
    }

    if (list->count >= list->capacity) {
        int new_cap = (list->capacity > 0) ? list->capacity * 2 : 16;
        PlaceEntry *new_entries = realloc(list->entries, (size_t)new_cap * sizeof(PlaceEntry));
        if (!new_entries) {
            return;
        }
        list->entries = new_entries;
        list->capacity = new_cap;
    }

    PlaceEntry *e = &list->entries[list->count++];
    snprintf(e->label, sizeof(e->label), "%s", label);
    snprintf(e->path, sizeof(e->path), "%s", path);
}

static void add_home_subdir(PlaceList *list, const char *home, const char *label, const char *sub) {
    char buf[PATH_MAX];
    int n = snprintf(buf, sizeof(buf), "%s/%s", home, sub);
    if (n > 0 && (size_t)n < sizeof(buf)) {
        add_place(list, label, buf);
    }
}

static void scan_mount_root(PlaceList *list, const char *root) {
    DIR *dp = opendir(root);
    if (!dp) {
        return;
    }

    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }

        char full[PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", root, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) {
            continue;
        }

        if (!is_existing_dir(full)) {
            continue;
        }

        char label[64];
        snprintf(label, sizeof(label), "[M] %.56s", de->d_name);
        add_place(list, label, full);
    }

    closedir(dp);
}

void places_init(PlaceList *list) {
    if (!list) {
        return;
    }
    list->entries = NULL;
    list->count = 0;
    list->capacity = 0;
}

void places_free(PlaceList *list) {
    if (!list) {
        return;
    }
    free(list->entries);
    list->entries = NULL;
    list->count = 0;
    list->capacity = 0;
}

void places_discover(PlaceList *list) {
    if (!list) {
        return;
    }
    places_free(list);

    const char *home = getenv("HOME");
    struct passwd *pw = getpwuid(getuid());
    if ((!home || home[0] == '\0') && pw && pw->pw_dir) {
        home = pw->pw_dir;
    }

    if (home && home[0] != '\0') {
        add_place(list, "Home", home);
        add_home_subdir(list, home, "Desktop", "Desktop");
        add_home_subdir(list, home, "Dokumente", "Dokumente");
        add_home_subdir(list, home, "Documents", "Documents");
        add_home_subdir(list, home, "Downloads", "Downloads");
        add_home_subdir(list, home, "Bilder", "Bilder");
        add_home_subdir(list, home, "Pictures", "Pictures");
        add_home_subdir(list, home, "Musik", "Musik");
        add_home_subdir(list, home, "Music", "Music");
        add_home_subdir(list, home, "Videos", "Videos");
    }

    add_place(list, "Wurzel (/)", "/");
    add_place(list, "Temp (/tmp)", "/tmp");

    scan_mount_root(list, "/mnt");
    scan_mount_root(list, "/media");

    if (pw && pw->pw_name && pw->pw_name[0] != '\0') {
        char user_media[PATH_MAX];
        int n = snprintf(user_media, sizeof(user_media), "/media/%s", pw->pw_name);
        if (n > 0 && (size_t)n < sizeof(user_media)) {
            scan_mount_root(list, user_media);
        }

        n = snprintf(user_media, sizeof(user_media), "/run/media/%s", pw->pw_name);
        if (n > 0 && (size_t)n < sizeof(user_media)) {
            scan_mount_root(list, user_media);
        }
    }
}
