#ifndef WMFB_FS_OPS_H
#define WMFB_FS_OPS_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef NAME_MAX
#define NAME_MAX 255
#endif

typedef enum {
    SORT_NAME_ASC = 0,
    SORT_NAME_DESC,
    SORT_SIZE_DESC,
    SORT_SIZE_ASC,
    SORT_MTIME_DESC,
    SORT_MTIME_ASC,
    SORT_TYPE_ASC,
    SORT_MODE_ASC,
    SORT_MODE_DESC
} SortMode;

typedef struct {
    char name[NAME_MAX + 1];
    char full_path[PATH_MAX];
    char link_target[PATH_MAX];
    bool is_parent;      /* ".." navigation row */
    bool is_dir;         /* True for directories (and symlinks pointing to dirs) */
    bool is_symlink;
    bool is_executable;
    bool is_hidden;
    mode_t mode;         /* From lstat() */
    uid_t uid;
    gid_t gid;
    intmax_t size;
    time_t mtime;
} FileEntry;

typedef struct {
    char path[PATH_MAX];
    FileEntry *entries;
    int count;
    int capacity;
    int dir_count;
    int file_count;
} DirListing;

void dir_listing_init(DirListing *listing);
void dir_listing_free(DirListing *listing);

/* Returns 0 on success, or errno (> 0) / -1 on error. */
int fs_read_dir(const char *path, bool show_hidden, SortMode sort_mode, DirListing *out);

/* Path utilities. All return 0 on success, -1 on failure. */
const char *fs_home_dir(void);
int fs_resolve_path(const char *input, char *out, size_t out_size);
int fs_join_path(const char *dir, const char *name, char *out, size_t out_size);
int fs_parent_path(const char *path, char *out, size_t out_size);
bool fs_is_valid_name(const char *name);
bool fs_path_exists(const char *path);

/* File operations. Return 0 on success, or errno (> 0) / -1 on error. */
int fs_open_external(const char *path);
int fs_create_dir(const char *parent_dir, const char *name);
int fs_rename_entry(const char *parent_dir, const char *old_name, const char *new_name);
int fs_copy_path(const char *src, const char *dst, bool overwrite);
int fs_move_path(const char *src, const char *dst, bool overwrite);
int fs_delete_path(const char *path);

/* Formatting helpers */
void fs_format_size(intmax_t size, bool is_dir, char *buf, size_t buf_size);
void fs_format_mode(mode_t mode, char *buf, size_t buf_size);
void fs_format_time(time_t t, char *buf, size_t buf_size);
void fs_format_entry_row(const FileEntry *e, char *buf, size_t buf_size);
void fs_format_entry_summary(const FileEntry *e, char *buf, size_t buf_size);
void fs_format_entry_details(const FileEntry *e, char *buf, size_t buf_size);
const char *fs_entry_type_label(const FileEntry *e);

#endif
