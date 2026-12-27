#define _XOPEN_SOURCE 700
#include "fs_ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define COPY_BUF_SIZE 65536

static SortMode g_active_sort = SORT_NAME_ASC;

void dir_listing_init(DirListing *listing) {
    if (!listing) {
        return;
    }
    memset(listing, 0, sizeof(*listing));
}

void dir_listing_free(DirListing *listing) {
    if (!listing) {
        return;
    }
    free(listing->entries);
    memset(listing, 0, sizeof(*listing));
}

const char *fs_home_dir(void) {
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        return home;
    }
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_dir && pw->pw_dir[0] != '\0') {
        return pw->pw_dir;
    }
    return "/";
}

int fs_join_path(const char *dir, const char *name, char *out, size_t out_size) {
    if (!dir || !name || !out || out_size == 0) {
        return -1;
    }
    size_t len = strlen(dir);
    int n;
    if (len > 0 && dir[len - 1] == '/') {
        n = snprintf(out, out_size, "%s%s", dir, name);
    } else {
        n = snprintf(out, out_size, "%s/%s", dir, name);
    }
    return (n > 0 && (size_t)n < out_size) ? 0 : -1;
}

int fs_parent_path(const char *path, char *out, size_t out_size) {
    if (!path || !out || out_size < 2) {
        return -1;
    }
    size_t len = strlen(path);
    if (len == 0) {
        snprintf(out, out_size, "/");
        return 0;
    }

    char tmp[PATH_MAX];
    if (len >= sizeof(tmp)) {
        return -1;
    }
    memcpy(tmp, path, len + 1);

    /* Strip trailing slashes except root. */
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }

    if (len == 1 && tmp[0] == '/') {
        snprintf(out, out_size, "/");
        return 0;
    }

    char *slash = strrchr(tmp, '/');
    if (!slash) {
        snprintf(out, out_size, "/");
        return 0;
    }
    if (slash == tmp) {
        snprintf(out, out_size, "/");
        return 0;
    }
    *slash = '\0';
    int n = snprintf(out, out_size, "%s", tmp);
    return (n > 0 && (size_t)n < out_size) ? 0 : -1;
}

int fs_resolve_path(const char *input, char *out, size_t out_size) {
    if (!input || !out || out_size == 0) {
        return -1;
    }

    while (*input == ' ' || *input == '\t') {
        input++;
    }

    char expanded[PATH_MAX];
    if (strcmp(input, "~") == 0) {
        int n = snprintf(expanded, sizeof(expanded), "%s", fs_home_dir());
        if (n <= 0 || (size_t)n >= sizeof(expanded)) {
            return -1;
        }
    } else if (input[0] == '~' && input[1] == '/') {
        int n = snprintf(expanded, sizeof(expanded), "%s/%s", fs_home_dir(), input + 2);
        if (n <= 0 || (size_t)n >= sizeof(expanded)) {
            return -1;
        }
    } else if (input[0] == '\0') {
        int n = snprintf(expanded, sizeof(expanded), "%s", fs_home_dir());
        if (n <= 0 || (size_t)n >= sizeof(expanded)) {
            return -1;
        }
    } else {
        int n = snprintf(expanded, sizeof(expanded), "%s", input);
        if (n <= 0 || (size_t)n >= sizeof(expanded)) {
            return -1;
        }
    }

    char resolved[PATH_MAX];
    if (!realpath(expanded, resolved)) {
        return -1;
    }

    int n = snprintf(out, out_size, "%s", resolved);
    return (n > 0 && (size_t)n < out_size) ? 0 : -1;
}

bool fs_is_valid_name(const char *name) {
    if (!name || name[0] == '\0') {
        return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    if (strchr(name, '/') != NULL) {
        return false;
    }
    return true;
}

bool fs_path_exists(const char *path) {
    struct stat st;
    if (!path || path[0] == '\0') {
        return false;
    }
    return (lstat(path, &st) == 0);
}

static bool listing_ensure_capacity(DirListing *listing, int needed) {
    if (needed <= listing->capacity) {
        return true;
    }
    int new_cap = (listing->capacity > 0) ? listing->capacity * 2 : 64;
    while (new_cap < needed) {
        new_cap *= 2;
    }
    FileEntry *new_entries = realloc(listing->entries, (size_t)new_cap * sizeof(FileEntry));
    if (!new_entries) {
        return false;
    }
    listing->entries = new_entries;
    listing->capacity = new_cap;
    return true;
}

static const char *file_extension(const char *name) {
    if (!name) {
        return "";
    }
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) {
        return "";
    }
    return dot + 1;
}

static int compare_entries(const void *pa, const void *pb) {
    const FileEntry *a = (const FileEntry *)pa;
    const FileEntry *b = (const FileEntry *)pb;

    /* Keep ".." pinned at the very top. */
    if (a->is_parent != b->is_parent) {
        return a->is_parent ? -1 : 1;
    }

    /* Keep directories grouped before files, like Dolphin. */
    if (a->is_dir != b->is_dir) {
        return a->is_dir ? -1 : 1;
    }

    int cmp = 0;
    switch (g_active_sort) {
        case SORT_NAME_DESC:
            cmp = strcasecmp(b->name, a->name);
            break;
        case SORT_SIZE_DESC:
            if (a->size < b->size) {
                cmp = 1;
            } else if (a->size > b->size) {
                cmp = -1;
            }
            break;
        case SORT_SIZE_ASC:
            if (a->size < b->size) {
                cmp = -1;
            } else if (a->size > b->size) {
                cmp = 1;
            }
            break;
        case SORT_MTIME_DESC:
            if (a->mtime < b->mtime) {
                cmp = 1;
            } else if (a->mtime > b->mtime) {
                cmp = -1;
            }
            break;
        case SORT_MTIME_ASC:
            if (a->mtime < b->mtime) {
                cmp = -1;
            } else if (a->mtime > b->mtime) {
                cmp = 1;
            }
            break;
        case SORT_MODE_ASC:
            if ((a->mode & 07777) < (b->mode & 07777)) {
                cmp = -1;
            } else if ((a->mode & 07777) > (b->mode & 07777)) {
                cmp = 1;
            }
            break;
        case SORT_MODE_DESC:
            if ((a->mode & 07777) < (b->mode & 07777)) {
                cmp = 1;
            } else if ((a->mode & 07777) > (b->mode & 07777)) {
                cmp = -1;
            }
            break;
        case SORT_TYPE_ASC:
            cmp = strcasecmp(file_extension(a->name), file_extension(b->name));
            break;
        case SORT_NAME_ASC:
        default:
            cmp = strcasecmp(a->name, b->name);
            break;
    }

    if (cmp == 0) {
        cmp = strcasecmp(a->name, b->name);
    }
    if (cmp == 0) {
        cmp = strcmp(a->name, b->name);
    }
    return cmp;
}

int fs_read_dir(const char *path, bool show_hidden, SortMode sort_mode, DirListing *out) {
    if (!path || !out) {
        return -1;
    }

    char resolved[PATH_MAX];
    if (fs_resolve_path(path, resolved, sizeof(resolved)) != 0) {
        return errno ? errno : -1;
    }

    DIR *dp = opendir(resolved);
    if (!dp) {
        return errno ? errno : -1;
    }

    DirListing tmp;
    dir_listing_init(&tmp);
    snprintf(tmp.path, sizeof(tmp.path), "%s", resolved);

    /* Add ".." entry when not at filesystem root. */
    if (strcmp(resolved, "/") != 0) {
        if (!listing_ensure_capacity(&tmp, tmp.count + 1)) {
            closedir(dp);
            dir_listing_free(&tmp);
            return ENOMEM;
        }
        FileEntry *p = &tmp.entries[tmp.count++];
        memset(p, 0, sizeof(*p));
        snprintf(p->name, sizeof(p->name), "..");
        if (fs_parent_path(resolved, p->full_path, sizeof(p->full_path)) != 0) {
            snprintf(p->full_path, sizeof(p->full_path), "/");
        }
        p->is_parent = true;
        p->is_dir = true;
        struct stat pst;
        if (stat(p->full_path, &pst) == 0) {
            p->mode = pst.st_mode;
            p->uid = pst.st_uid;
            p->gid = pst.st_gid;
            p->mtime = pst.st_mtime;
        }
    }

    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }

        bool hidden = (de->d_name[0] == '.');
        if (hidden && !show_hidden) {
            continue;
        }

        char full[PATH_MAX];
        if (fs_join_path(resolved, de->d_name, full, sizeof(full)) != 0) {
            continue;
        }

        struct stat lst;
        if (lstat(full, &lst) != 0) {
            continue;
        }

        if (!listing_ensure_capacity(&tmp, tmp.count + 1)) {
            closedir(dp);
            dir_listing_free(&tmp);
            return ENOMEM;
        }

        FileEntry *e = &tmp.entries[tmp.count++];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        snprintf(e->full_path, sizeof(e->full_path), "%s", full);
        e->is_hidden = hidden;
        e->mode = lst.st_mode;
        e->uid = lst.st_uid;
        e->gid = lst.st_gid;
        e->size = (intmax_t)lst.st_size;
        e->mtime = lst.st_mtime;

        if (S_ISLNK(lst.st_mode)) {
            e->is_symlink = true;
            ssize_t len = readlink(full, e->link_target, sizeof(e->link_target) - 1);
            if (len >= 0) {
                e->link_target[len] = '\0';
            }
            struct stat tst;
            if (stat(full, &tst) == 0) {
                if (S_ISDIR(tst.st_mode)) {
                    e->is_dir = true;
                } else {
                    e->size = (intmax_t)tst.st_size;
                    e->is_executable = (S_ISREG(tst.st_mode) && (tst.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)));
                }
            }
        } else if (S_ISDIR(lst.st_mode)) {
            e->is_dir = true;
        } else if (S_ISREG(lst.st_mode)) {
            e->is_executable = ((lst.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0);
        }

        if (e->is_dir) {
            tmp.dir_count++;
        } else {
            tmp.file_count++;
        }
    }

    closedir(dp);

    if (tmp.count > 1) {
        g_active_sort = sort_mode;
        qsort(tmp.entries, (size_t)tmp.count, sizeof(FileEntry), compare_entries);
    }

    dir_listing_free(out);
    *out = tmp;
    return 0;
}

int fs_open_external(const char *path) {
    if (!path || path[0] == '\0') {
        return -1;
    }

    /* Double-fork so xdg-open runs detached without blocking or leaving zombies. */
    pid_t pid = fork();
    if (pid < 0) {
        return errno ? errno : -1;
    }
    if (pid == 0) {
        (void)setsid();
        pid_t grand = fork();
        if (grand < 0) {
            _exit(127);
        }
        if (grand == 0) {
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) {
                    close(devnull);
                }
            }
            const char *argv[3];
            argv[0] = "xdg-open";
            argv[1] = path;
            argv[2] = NULL;
            execvp("xdg-open", (char *const *)argv);
            _exit(127);
        }
        _exit(0);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return 0;
}

int fs_create_dir(const char *parent_dir, const char *name) {
    if (!parent_dir || !fs_is_valid_name(name)) {
        return EINVAL;
    }
    char target[PATH_MAX];
    if (fs_join_path(parent_dir, name, target, sizeof(target)) != 0) {
        return ENAMETOOLONG;
    }
    if (mkdir(target, 0755) != 0) {
        return errno ? errno : -1;
    }
    return 0;
}

int fs_rename_entry(const char *parent_dir, const char *old_name, const char *new_name) {
    if (!parent_dir || !fs_is_valid_name(old_name) || !fs_is_valid_name(new_name)) {
        return EINVAL;
    }
    if (strcmp(old_name, new_name) == 0) {
        return 0;
    }

    char src[PATH_MAX];
    char dst[PATH_MAX];
    if (fs_join_path(parent_dir, old_name, src, sizeof(src)) != 0 ||
        fs_join_path(parent_dir, new_name, dst, sizeof(dst)) != 0) {
        return ENAMETOOLONG;
    }
    if (fs_path_exists(dst)) {
        return EEXIST;
    }
    if (rename(src, dst) != 0) {
        return errno ? errno : -1;
    }
    return 0;
}

static bool is_same_or_subpath(const char *src, const char *dst) {
    char rsrc[PATH_MAX];
    if (!realpath(src, rsrc)) {
        return false;
    }

    /* Check destination directly, or its parent directory if dst does not exist yet. */
    char rdst[PATH_MAX];
    if (!realpath(dst, rdst)) {
        char parent[PATH_MAX];
        if (fs_parent_path(dst, parent, sizeof(parent)) != 0) {
            return false;
        }
        if (!realpath(parent, rdst)) {
            return false;
        }
    }

    size_t slen = strlen(rsrc);
    if (strcmp(rsrc, rdst) == 0) {
        return true;
    }
    if (strcmp(rsrc, "/") == 0) {
        return true;
    }
    if (strncmp(rsrc, rdst, slen) == 0 && rdst[slen] == '/') {
        return true;
    }
    return false;
}

static int copy_single_file(const char *src, const char *dst, mode_t mode) {
    int in_fd = open(src, O_RDONLY);
    if (in_fd < 0) {
        return errno ? errno : -1;
    }

    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, (mode & 0777) | 0600);
    if (out_fd < 0) {
        int err = errno ? errno : -1;
        close(in_fd);
        return err;
    }

    unsigned char buf[COPY_BUF_SIZE];
    int err = 0;

    for (;;) {
        ssize_t nread = read(in_fd, buf, sizeof(buf));
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = errno ? errno : -1;
            break;
        }
        if (nread == 0) {
            break;
        }

        ssize_t written = 0;
        while (written < nread) {
            ssize_t nwrite = write(out_fd, buf + written, (size_t)(nread - written));
            if (nwrite < 0) {
                if (errno == EINTR) {
                    continue;
                }
                err = errno ? errno : -1;
                break;
            }
            written += nwrite;
        }
        if (err != 0) {
            break;
        }
    }

    if (err == 0 && fchmod(out_fd, mode & 07777) != 0) {
        /* Non-fatal on filesystems that don't support POSIX modes. */
    }

    if (close(out_fd) != 0 && err == 0) {
        err = errno ? errno : -1;
    }
    close(in_fd);
    return err;
}

static int copy_recursive_internal(const char *src, const char *dst) {
    struct stat lst;
    if (lstat(src, &lst) != 0) {
        return errno ? errno : -1;
    }

    if (S_ISLNK(lst.st_mode)) {
        char target[PATH_MAX];
        ssize_t len = readlink(src, target, sizeof(target) - 1);
        if (len < 0) {
            return errno ? errno : -1;
        }
        target[len] = '\0';
        (void)unlink(dst);
        if (symlink(target, dst) != 0) {
            return errno ? errno : -1;
        }
        return 0;
    }

    if (S_ISDIR(lst.st_mode)) {
        if (mkdir(dst, (lst.st_mode & 0777) | 0700) != 0 && errno != EEXIST) {
            return errno ? errno : -1;
        }

        DIR *dp = opendir(src);
        if (!dp) {
            return errno ? errno : -1;
        }

        int err = 0;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                continue;
            }
            char child_src[PATH_MAX];
            char child_dst[PATH_MAX];
            if (fs_join_path(src, de->d_name, child_src, sizeof(child_src)) != 0 ||
                fs_join_path(dst, de->d_name, child_dst, sizeof(child_dst)) != 0) {
                err = ENAMETOOLONG;
                break;
            }
            err = copy_recursive_internal(child_src, child_dst);
            if (err != 0) {
                break;
            }
        }
        closedir(dp);
        (void)chmod(dst, lst.st_mode & 07777);
        return err;
    }

    if (S_ISREG(lst.st_mode)) {
        return copy_single_file(src, dst, lst.st_mode);
    }

    return ENOTSUP;
}

int fs_delete_path(const char *path) {
    if (!path || path[0] == '\0' || strcmp(path, "/") == 0 ||
        strcmp(path, ".") == 0 || strcmp(path, "..") == 0) {
        return EINVAL;
    }

    struct stat lst;
    if (lstat(path, &lst) != 0) {
        return errno ? errno : -1;
    }

    /* Symlinks (even to directories) are always unlinked, never descended into. */
    if (!S_ISDIR(lst.st_mode)) {
        if (unlink(path) != 0) {
            return errno ? errno : -1;
        }
        return 0;
    }

    DIR *dp = opendir(path);
    if (!dp) {
        return errno ? errno : -1;
    }

    int err = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char child[PATH_MAX];
        if (fs_join_path(path, de->d_name, child, sizeof(child)) != 0) {
            err = ENAMETOOLONG;
            break;
        }
        err = fs_delete_path(child);
        if (err != 0) {
            break;
        }
    }
    closedir(dp);

    if (err == 0 && rmdir(path) != 0) {
        err = errno ? errno : -1;
    }
    return err;
}

int fs_copy_path(const char *src, const char *dst, bool overwrite) {
    if (!src || !dst || src[0] == '\0' || dst[0] == '\0') {
        return EINVAL;
    }

    struct stat lst;
    if (lstat(src, &lst) != 0) {
        return errno ? errno : -1;
    }

    if (strcmp(src, dst) == 0) {
        return EEXIST;
    }

    if (S_ISDIR(lst.st_mode) && is_same_or_subpath(src, dst)) {
        return EINVAL;
    }

    if (fs_path_exists(dst)) {
        if (!overwrite) {
            return EEXIST;
        }
        int derr = fs_delete_path(dst);
        if (derr != 0) {
            return derr;
        }
    }

    return copy_recursive_internal(src, dst);
}

int fs_move_path(const char *src, const char *dst, bool overwrite) {
    if (!src || !dst || src[0] == '\0' || dst[0] == '\0') {
        return EINVAL;
    }

    struct stat lst;
    if (lstat(src, &lst) != 0) {
        return errno ? errno : -1;
    }

    if (strcmp(src, dst) == 0) {
        return 0;
    }

    if (S_ISDIR(lst.st_mode) && is_same_or_subpath(src, dst)) {
        return EINVAL;
    }

    if (fs_path_exists(dst)) {
        if (!overwrite) {
            return EEXIST;
        }
        int derr = fs_delete_path(dst);
        if (derr != 0) {
            return derr;
        }
    }

    if (rename(src, dst) == 0) {
        return 0;
    }

    if (errno == EXDEV) {
        int err = copy_recursive_internal(src, dst);
        if (err != 0) {
            return err;
        }
        return fs_delete_path(src);
    }

    return errno ? errno : -1;
}

void fs_format_size(intmax_t size, bool is_dir, char *buf, size_t buf_size) {
    if (!buf || buf_size == 0) {
        return;
    }
    if (is_dir) {
        snprintf(buf, buf_size, "<ORDNER>");
        return;
    }
    if (size < 0) {
        snprintf(buf, buf_size, "-");
        return;
    }

    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double val = (double)size;
    size_t unit_idx = 0;
    while (val >= 1024.0 && unit_idx < 4) {
        val /= 1024.0;
        unit_idx++;
    }

    if (unit_idx == 0) {
        snprintf(buf, buf_size, "%jd B", size);
    } else {
        snprintf(buf, buf_size, "%.1f %s", val, units[unit_idx]);
    }
}

void fs_format_mode(mode_t mode, char *buf, size_t buf_size) {
    if (!buf || buf_size < 11) {
        if (buf && buf_size > 0) {
            buf[0] = '\0';
        }
        return;
    }

    char type = '?';
    if (S_ISDIR(mode)) {
        type = 'd';
    } else if (S_ISLNK(mode)) {
        type = 'l';
    } else if (S_ISREG(mode)) {
        type = '-';
    } else if (S_ISCHR(mode)) {
        type = 'c';
    } else if (S_ISBLK(mode)) {
        type = 'b';
    } else if (S_ISFIFO(mode)) {
        type = 'p';
    } else if (S_ISSOCK(mode)) {
        type = 's';
    }

    buf[0] = type;
    buf[1] = (mode & S_IRUSR) ? 'r' : '-';
    buf[2] = (mode & S_IWUSR) ? 'w' : '-';
    buf[3] = (mode & S_ISUID) ? ((mode & S_IXUSR) ? 's' : 'S') : ((mode & S_IXUSR) ? 'x' : '-');
    buf[4] = (mode & S_IRGRP) ? 'r' : '-';
    buf[5] = (mode & S_IWGRP) ? 'w' : '-';
    buf[6] = (mode & S_ISGID) ? ((mode & S_IXGRP) ? 's' : 'S') : ((mode & S_IXGRP) ? 'x' : '-');
    buf[7] = (mode & S_IROTH) ? 'r' : '-';
    buf[8] = (mode & S_IWOTH) ? 'w' : '-';
    buf[9] = (mode & S_ISVTX) ? ((mode & S_IXOTH) ? 't' : 'T') : ((mode & S_IXOTH) ? 'x' : '-');
    buf[10] = '\0';
}

void fs_format_time(time_t t, char *buf, size_t buf_size) {
    if (!buf || buf_size == 0) {
        return;
    }
    struct tm tm_buf;
    if (!localtime_r(&t, &tm_buf)) {
        snprintf(buf, buf_size, "-");
        return;
    }
    strftime(buf, buf_size, "%Y-%m-%d %H:%M", &tm_buf);
}

const char *fs_entry_type_label(const FileEntry *e) {
    if (!e) {
        return "Unbekannt";
    }
    if (e->is_parent) {
        return "Übergeordnetes Verzeichnis";
    }
    if (e->is_symlink && e->is_dir) {
        return "Symbolischer Link (Ordner)";
    }
    if (e->is_symlink) {
        return "Symbolischer Link";
    }
    if (e->is_dir) {
        return "Ordner";
    }
    if (S_ISFIFO(e->mode)) {
        return "FIFO (Pipe)";
    }
    if (S_ISSOCK(e->mode)) {
        return "Socket";
    }
    if (S_ISBLK(e->mode)) {
        return "Blockgerät";
    }
    if (S_ISCHR(e->mode)) {
        return "Zeichengerät";
    }
    if (e->is_executable) {
        return "Ausführbare Datei";
    }
    return "Datei";
}

void fs_format_entry_row(const FileEntry *e, char *buf, size_t buf_size) {
    if (!e || !buf || buf_size == 0) {
        return;
    }

    if (e->is_parent) {
        snprintf(buf, buf_size, "[UP]   ..");
        return;
    }

    const char *tag = "       ";
    const char *suffix = "";
    if (e->is_symlink && e->is_dir) {
        tag = "[LNK/] ";
        suffix = "@";
    } else if (e->is_symlink) {
        tag = "[LNK]  ";
        suffix = "@";
    } else if (e->is_dir) {
        tag = "[DIR]  ";
        suffix = "/";
    } else if (e->is_executable) {
        tag = "[EXE]  ";
        suffix = "*";
    }

    char size_buf[32];
    char time_buf[32];
    char mode_buf[16];
    fs_format_size(e->size, e->is_dir, size_buf, sizeof(size_buf));
    fs_format_time(e->mtime, time_buf, sizeof(time_buf));
    fs_format_mode(e->mode, mode_buf, sizeof(mode_buf));

    if (e->is_symlink && e->link_target[0] != '\0') {
        snprintf(buf, buf_size, "%s%s%s -> %s   |   %s   |   %s   |   %s",
                 tag, e->name, suffix, e->link_target, size_buf, time_buf, mode_buf);
    } else {
        snprintf(buf, buf_size, "%s%s%s   |   %s   |   %s   |   %s",
                 tag, e->name, suffix, size_buf, time_buf, mode_buf);
    }
}

void fs_format_entry_summary(const FileEntry *e, char *buf, size_t buf_size) {
    if (!e || !buf || buf_size == 0) {
        return;
    }
    if (e->is_parent) {
        snprintf(buf, buf_size, "..  (→ %s)", e->full_path);
        return;
    }

    char size_buf[32];
    char mode_buf[16];
    fs_format_size(e->size, e->is_dir, size_buf, sizeof(size_buf));
    fs_format_mode(e->mode, mode_buf, sizeof(mode_buf));

    if (e->is_symlink && e->link_target[0] != '\0') {
        snprintf(buf, buf_size, "%s -> %s  (%s, %s)",
                 e->name, e->link_target, size_buf, mode_buf);
    } else {
        snprintf(buf, buf_size, "%s  (%s, %s)", e->name, size_buf, mode_buf);
    }
}

void fs_format_entry_details(const FileEntry *e, char *buf, size_t buf_size) {
    if (!e || !buf || buf_size == 0) {
        return;
    }

    char size_buf[32];
    char mode_buf[16];
    char time_buf[32];
    fs_format_size(e->size, e->is_dir, size_buf, sizeof(size_buf));
    fs_format_mode(e->mode, mode_buf, sizeof(mode_buf));
    fs_format_time(e->mtime, time_buf, sizeof(time_buf));

    struct passwd *pw = getpwuid(e->uid);
    struct group *gr = getgrgid(e->gid);
    char owner_buf[128];
    if (pw && gr) {
        snprintf(owner_buf, sizeof(owner_buf), "%s : %s", pw->pw_name, gr->gr_name);
    } else {
        snprintf(owner_buf, sizeof(owner_buf), "%lu : %lu",
                 (unsigned long)e->uid, (unsigned long)e->gid);
    }

    if (e->is_symlink && e->link_target[0] != '\0') {
        snprintf(buf, buf_size,
                 "Name: %s\n"
                 "Pfad: %s\n"
                 "Typ: %s\n"
                 "Linkziel: %s\n"
                 "Größe: %s (%jd Bytes)\n"
                 "Rechte: %s (%04o)\n"
                 "Besitzer: %s\n"
                 "Geändert: %s",
                 e->name, e->full_path, fs_entry_type_label(e), e->link_target,
                 size_buf, e->size, mode_buf, (unsigned int)(e->mode & 07777),
                 owner_buf, time_buf);
    } else {
        snprintf(buf, buf_size,
                 "Name: %s\n"
                 "Pfad: %s\n"
                 "Typ: %s\n"
                 "Größe: %s (%jd Bytes)\n"
                 "Rechte: %s (%04o)\n"
                 "Besitzer: %s\n"
                 "Geändert: %s",
                 e->name, e->full_path, fs_entry_type_label(e),
                 size_buf, e->size, mode_buf, (unsigned int)(e->mode & 07777),
                 owner_buf, time_buf);
    }
}
