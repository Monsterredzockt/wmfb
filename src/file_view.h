#ifndef WMFB_FILE_VIEW_H
#define WMFB_FILE_VIEW_H

#include "fs_ops.h"
#include <WINGs/WINGs.h>
#include <stdbool.h>

typedef void (*FileViewSelectCb)(int row, void *userdata);
typedef void (*FileViewOpenCb)(int row, void *userdata);
typedef void (*FileViewContextCb)(int row, int root_x, int root_y, void *userdata);
typedef void (*FileViewSortCb)(SortMode mode, void *userdata);
typedef void (*FileViewKeyCb)(XEvent *event, void *userdata);

typedef struct FileView FileView;

FileView *file_view_create(WMScreen *scr, WMWidget *parent);
void file_view_destroy(FileView *fv);
void file_view_realize(FileView *fv);
void file_view_set_geometry(FileView *fv, int x, int y, int w, int h);
WMWidget *file_view_widget(FileView *fv);

void file_view_set_listing(FileView *fv, const DirListing *listing, SortMode sort_mode,
                           int selected_row, bool reset_scroll);
void file_view_set_selected(FileView *fv, int row, bool ensure_visible);
int file_view_get_selected(const FileView *fv);
void file_view_move_selection(FileView *fv, int delta);
void file_view_select_edge(FileView *fv, bool to_end);
int file_view_visible_rows(const FileView *fv);
void file_view_refresh(FileView *fv);

void file_view_set_callbacks(FileView *fv,
                             FileViewSelectCb on_select,
                             FileViewOpenCb on_open,
                             FileViewContextCb on_context,
                             FileViewSortCb on_sort,
                             FileViewKeyCb on_key,
                             void *userdata);

#endif
