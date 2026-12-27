#define _XOPEN_SOURCE 700
#include "file_view.h"

#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FV_BORDER      2
#define FV_HEADER_H    24
#define FV_ROW_H       22
#define FV_SCROLL_W    16
#define FV_ARROW_H     16
#define FV_MAX_ROWS    96
#define FV_DBLCLICK_MS 400

typedef struct {
    int name_x;
    int name_w;
    int size_x;
    int size_w;
    int date_x;
    int date_w;
    int mode_x;
    int mode_w;
    int table_w;
} ColumnLayout;

typedef struct {
    FileView *fv;
    int slot;
} RowHandle;

typedef struct {
    WMFrame *frame;
    WMLabel *name_lbl;
    WMLabel *size_lbl;
    WMLabel *date_lbl;
    WMLabel *mode_lbl;
    RowHandle handle;
    bool mapped;
} TableRow;

struct FileView {
    WMScreen *scr;
    Display *dpy;

    WMFrame *container;
    WMButton *hdr_name;
    WMButton *hdr_size;
    WMButton *hdr_date;
    WMButton *hdr_mode;

    WMFrame *body_frame;
    TableRow rows[FV_MAX_ROWS];
    int pool_count;
    int visible_rows;

    WMFrame *sb_frame;
    Window sb_win;
    GC sb_gc;
    bool sb_dragging;
    int sb_drag_offset;

    /* Colors & fonts (Window Maker theme aligned) */
    WMFont *font_normal;
    WMFont *font_bold;
    WMColor *bg_even;
    WMColor *bg_odd;
    WMColor *bg_sel;
    WMColor *fg_normal;
    WMColor *fg_muted;
    WMColor *fg_link;
    WMColor *fg_exec;
    WMColor *col_track;
    WMColor *col_gray;
    WMColor *col_light;
    WMColor *col_dark;
    WMColor *col_black;

    /* Geometry */
    int width;
    int height;
    int body_h;
    ColumnLayout cols;

    /* Data snapshot (non-owning pointer) */
    const DirListing *listing;
    SortMode sort_mode;
    int selected_row;
    int scroll_offset;

    /* Double-click tracking */
    Time last_click_time;
    int last_click_row;

    /* Callbacks */
    FileViewSelectCb on_select;
    FileViewOpenCb on_open;
    FileViewContextCb on_context;
    FileViewSortCb on_sort;
    FileViewKeyCb on_key;
    void *userdata;
};

static int entry_count(const FileView *fv) {
    return (fv && fv->listing) ? fv->listing->count : 0;
}

static int max_scroll(const FileView *fv) {
    int total = entry_count(fv);
    int vis = fv->visible_rows > 0 ? fv->visible_rows : 1;
    return (total > vis) ? (total - vis) : 0;
}

static void clamp_scroll(FileView *fv) {
    if (fv->scroll_offset < 0) {
        fv->scroll_offset = 0;
    }
    int ms = max_scroll(fv);
    if (fv->scroll_offset > ms) {
        fv->scroll_offset = ms;
    }
}

static void compute_columns(int total_w, ColumnLayout *cols) {
    int inner_w = total_w - 2 * FV_BORDER;
    if (inner_w < 200) {
        inner_w = 200;
    }
    int table_w = inner_w - FV_SCROLL_W;
    if (table_w < 180) {
        table_w = 180;
    }

    int mode_w = 96;
    int date_w = 132;
    int size_w = 88;
    int name_w = table_w - mode_w - date_w - size_w;
    if (name_w < 140) {
        int deficit = 140 - name_w;
        name_w = 140;
        if (date_w > 96) {
            int cut = deficit < (date_w - 96) ? deficit : (date_w - 96);
            date_w -= cut;
            deficit -= cut;
        }
        if (deficit > 0 && mode_w > 72) {
            int cut = deficit < (mode_w - 72) ? deficit : (mode_w - 72);
            mode_w -= cut;
        }
    }

    cols->name_x = 0;
    cols->name_w = name_w;
    cols->size_x = cols->name_x + cols->name_w;
    cols->size_w = size_w;
    cols->date_x = cols->size_x + cols->size_w;
    cols->date_w = date_w;
    cols->mode_x = cols->date_x + cols->date_w;
    cols->mode_w = mode_w;
    cols->table_w = cols->mode_x + cols->mode_w;
}

static void truncate_utf8_to_width(WMFont *font, const char *src, int max_px,
                                   char *out, size_t out_size) {
    if (!out || out_size == 0) {
        return;
    }
    if (!src) {
        out[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (!font || max_px <= 16 || WMWidthOfString(font, src, (int)len) <= max_px) {
        snprintf(out, out_size, "%s", src);
        return;
    }

    const char *ellipsis = "...";
    int ell_w = WMWidthOfString(font, ellipsis, 3);
    int target_w = max_px - ell_w;
    if (target_w < 0) {
        target_w = 0;
    }

    size_t cut = len;
    if (cut > out_size - 4) {
        cut = out_size - 4;
    }
    while (cut > 0) {
        /* Step back to a UTF-8 codepoint boundary. */
        while (cut > 0 && (((unsigned char)src[cut] & 0xC0) == 0x80)) {
            cut--;
        }
        if (WMWidthOfString(font, src, (int)cut) <= target_w) {
            break;
        }
        if (cut > 0) {
            cut--;
        }
    }

    memcpy(out, src, cut);
    memcpy(out + cut, ellipsis, 4);
}

static void update_header_titles(FileView *fv) {
    const char *name_txt = "Name";
    const char *size_txt = "Größe";
    const char *date_txt = "Geändert";
    const char *mode_txt = "Rechte";

    switch (fv->sort_mode) {
        case SORT_NAME_ASC:
            name_txt = "Name ▲";
            break;
        case SORT_NAME_DESC:
            name_txt = "Name ▼";
            break;
        case SORT_SIZE_DESC:
            size_txt = "Größe ▼";
            break;
        case SORT_SIZE_ASC:
            size_txt = "Größe ▲";
            break;
        case SORT_MTIME_DESC:
            date_txt = "Geändert ▼";
            break;
        case SORT_MTIME_ASC:
            date_txt = "Geändert ▲";
            break;
        case SORT_MODE_ASC:
            mode_txt = "Rechte ▲";
            break;
        case SORT_MODE_DESC:
            mode_txt = "Rechte ▼";
            break;
        case SORT_TYPE_ASC:
            name_txt = "Name (Typ)";
            break;
        default:
            break;
    }

    WMSetButtonText(fv->hdr_name, name_txt);
    WMSetButtonText(fv->hdr_size, size_txt);
    WMSetButtonText(fv->hdr_date, date_txt);
    WMSetButtonText(fv->hdr_mode, mode_txt);
}

static void sb_compute_thumb(const FileView *fv, int *track_y, int *track_h,
                             int *thumb_y, int *thumb_h) {
    int sb_h = fv->body_h;
    int ty = FV_ARROW_H;
    int th = sb_h - 2 * FV_ARROW_H;
    if (th < 12) {
        th = 12;
    }
    *track_y = ty;
    *track_h = th;

    int total = entry_count(fv);
    int vis = fv->visible_rows > 0 ? fv->visible_rows : 1;
    if (total <= vis) {
        *thumb_y = ty;
        *thumb_h = th;
        return;
    }

    int kh = (int)((double)th * (double)vis / (double)total);
    if (kh < 20) {
        kh = 20;
    }
    if (kh > th) {
        kh = th;
    }

    int ms = total - vis;
    int range = th - kh;
    int ky = ty + (ms > 0 ? (int)((double)range * (double)fv->scroll_offset / (double)ms) : 0);

    *thumb_y = ky;
    *thumb_h = kh;
}

static void draw_bevel_rect(Display *dpy, Window win, GC gc,
                            unsigned long fill_px, unsigned long light_px,
                            unsigned long dark_px, unsigned long border_px,
                            int x, int y, int w, int h) {
    if (w < 4 || h < 4) {
        return;
    }
    XSetForeground(dpy, gc, fill_px);
    XFillRectangle(dpy, win, gc, x, y, (unsigned int)w, (unsigned int)h);

    /* Classic Window Maker / NeXTSTEP raised bevel */
    XSetForeground(dpy, gc, light_px);
    XDrawLine(dpy, win, gc, x, y, x + w - 2, y);
    XDrawLine(dpy, win, gc, x, y, x, y + h - 2);

    XSetForeground(dpy, gc, dark_px);
    XDrawLine(dpy, win, gc, x + 1, y + h - 2, x + w - 2, y + h - 2);
    XDrawLine(dpy, win, gc, x + w - 2, y + 1, x + w - 2, y + h - 2);

    XSetForeground(dpy, gc, border_px);
    XDrawRectangle(dpy, win, gc, x, y, (unsigned int)(w - 1), (unsigned int)(h - 1));
}

static void sb_redraw(FileView *fv) {
    if (!fv || !fv->sb_win || !fv->sb_gc) {
        return;
    }

    Display *dpy = fv->dpy;
    Window win = fv->sb_win;
    GC gc = fv->sb_gc;

    unsigned long track_px = WMColorPixel(fv->col_track);
    unsigned long gray_px = WMColorPixel(fv->col_gray);
    unsigned long light_px = WMColorPixel(fv->col_light);
    unsigned long dark_px = WMColorPixel(fv->col_dark);
    unsigned long black_px = WMColorPixel(fv->col_black);

    int w = FV_SCROLL_W;
    int h = fv->body_h;
    if (h < 2 * FV_ARROW_H + 4) {
        return;
    }

    /* Sunken track */
    XSetForeground(dpy, gc, track_px);
    XFillRectangle(dpy, win, gc, 0, 0, (unsigned int)w, (unsigned int)h);

    /* Top and bottom arrow buttons */
    draw_bevel_rect(dpy, win, gc, gray_px, light_px, dark_px, black_px, 0, 0, w, FV_ARROW_H);
    draw_bevel_rect(dpy, win, gc, gray_px, light_px, dark_px, black_px,
                    0, h - FV_ARROW_H, w, FV_ARROW_H);

    /* Arrow triangles */
    XPoint up_tri[3] = {
        { (short)(w / 2), (short)5 },
        { (short)4, (short)(FV_ARROW_H - 5) },
        { (short)(w - 4), (short)(FV_ARROW_H - 5) }
    };
    XPoint down_tri[3] = {
        { (short)4, (short)(h - FV_ARROW_H + 5) },
        { (short)(w - 4), (short)(h - FV_ARROW_H + 5) },
        { (short)(w / 2), (short)(h - 5) }
    };
    int ms = max_scroll(fv);
    XSetForeground(dpy, gc, (ms > 0) ? black_px : dark_px);
    XFillPolygon(dpy, win, gc, up_tri, 3, Convex, CoordModeOrigin);
    XFillPolygon(dpy, win, gc, down_tri, 3, Convex, CoordModeOrigin);

    /* Raised thumb knob */
    int ty, th, ky, kh;
    sb_compute_thumb(fv, &ty, &th, &ky, &kh);
    if (ms > 0) {
        draw_bevel_rect(dpy, win, gc, gray_px, light_px, dark_px, black_px,
                        0, ky, w, kh);
        /* Classic NeXTSTEP center dimple on thumb */
        int cy = ky + kh / 2;
        if (kh >= 20) {
            XSetForeground(dpy, gc, dark_px);
            XDrawLine(dpy, win, gc, 4, cy - 1, w - 5, cy - 1);
            XSetForeground(dpy, gc, light_px);
            XDrawLine(dpy, win, gc, 4, cy, w - 5, cy);
        }
    }

    XFlush(dpy);
}

static void render_rows(FileView *fv) {
    clamp_scroll(fv);
    int total = entry_count(fv);
    int vis = fv->visible_rows;
    if (vis > fv->pool_count) {
        vis = fv->pool_count;
    }

    char raw_name[PATH_MAX + NAME_MAX + 16];
    char name_disp[PATH_MAX + NAME_MAX + 16];
    char size_buf[32];
    char date_buf[32];
    char mode_buf[16];

    int name_max_px = fv->cols.name_w - 14;
    if (name_max_px < 20) {
        name_max_px = 20;
    }

    for (int slot = 0; slot < fv->pool_count; slot++) {
        TableRow *r = &fv->rows[slot];
        if (slot >= vis) {
            if (r->mapped) {
                WMUnmapWidget(r->frame);
                r->mapped = false;
            }
            continue;
        }

        int idx = fv->scroll_offset + slot;
        if (idx >= total) {
            /* Keep empty rows unmapped so crisp white body shows underneath. */
            if (r->mapped) {
                WMUnmapWidget(r->frame);
                r->mapped = false;
            }
            continue;
        }

        const FileEntry *e = &fv->listing->entries[idx];
        bool is_sel = (idx == fv->selected_row);

        WMColor *bg = is_sel ? fv->bg_sel : ((idx % 2 == 0) ? fv->bg_even : fv->bg_odd);
        WMColor *name_fg = fv->fg_normal;
        WMColor *meta_fg = is_sel ? fv->fg_normal : fv->fg_muted;
        WMFont *name_font = fv->font_normal;

        if (e->is_parent) {
            snprintf(raw_name, sizeof(raw_name), "..");
            name_font = fv->font_bold;
            snprintf(size_buf, sizeof(size_buf), "");
            snprintf(date_buf, sizeof(date_buf), "");
            snprintf(mode_buf, sizeof(mode_buf), "");
        } else {
            if (e->is_symlink && e->is_dir) {
                snprintf(raw_name, sizeof(raw_name), "%s/@ -> %s", e->name, e->link_target);
                name_font = fv->font_bold;
                name_fg = is_sel ? fv->fg_normal : fv->fg_link;
            } else if (e->is_symlink) {
                snprintf(raw_name, sizeof(raw_name), "%s@ -> %s", e->name, e->link_target);
                name_fg = is_sel ? fv->fg_normal : fv->fg_link;
            } else if (e->is_dir) {
                snprintf(raw_name, sizeof(raw_name), "%s/", e->name);
                name_font = fv->font_bold;
            } else if (e->is_executable) {
                snprintf(raw_name, sizeof(raw_name), "%s*", e->name);
                name_fg = is_sel ? fv->fg_normal : fv->fg_exec;
            } else {
                snprintf(raw_name, sizeof(raw_name), "%s", e->name);
            }

            if (e->is_hidden && !is_sel && !e->is_symlink) {
                name_fg = fv->fg_muted;
            }

            if (e->is_dir) {
                snprintf(size_buf, sizeof(size_buf), "Ordner");
            } else {
                fs_format_size(e->size, false, size_buf, sizeof(size_buf));
            }
            fs_format_time(e->mtime, date_buf, sizeof(date_buf));
            fs_format_mode(e->mode, mode_buf, sizeof(mode_buf));
        }

        truncate_utf8_to_width(name_font, raw_name, name_max_px, name_disp, sizeof(name_disp));

        WMSetWidgetBackgroundColor(r->frame, bg);
        WMSetWidgetBackgroundColor(r->name_lbl, bg);
        WMSetWidgetBackgroundColor(r->size_lbl, bg);
        WMSetWidgetBackgroundColor(r->date_lbl, bg);
        WMSetWidgetBackgroundColor(r->mode_lbl, bg);

        WMSetLabelFont(r->name_lbl, name_font);
        WMSetLabelTextColor(r->name_lbl, name_fg);
        WMSetLabelText(r->name_lbl, name_disp);

        WMSetLabelTextColor(r->size_lbl, meta_fg);
        WMSetLabelText(r->size_lbl, size_buf);

        WMSetLabelTextColor(r->date_lbl, meta_fg);
        WMSetLabelText(r->date_lbl, date_buf);

        WMSetLabelTextColor(r->mode_lbl, meta_fg);
        WMSetLabelText(r->mode_lbl, mode_buf);

        if (!r->mapped) {
            WMMapWidget(r->frame);
            r->mapped = true;
        }
    }

    sb_redraw(fv);
}

static void scroll_by(FileView *fv, int delta) {
    int prev = fv->scroll_offset;
    fv->scroll_offset += delta;
    clamp_scroll(fv);
    if (fv->scroll_offset != prev) {
        render_rows(fv);
    }
}

static void ensure_row_visible(FileView *fv, int row) {
    if (row < 0 || fv->visible_rows <= 0) {
        return;
    }
    if (row < fv->scroll_offset) {
        fv->scroll_offset = row;
    } else if (row >= fv->scroll_offset + fv->visible_rows) {
        fv->scroll_offset = row - fv->visible_rows + 1;
    }
    clamp_scroll(fv);
}

static void on_row_mouse(XEvent *event, void *data) {
    RowHandle *rh = data;
    FileView *fv = rh->fv;
    if (!fv) {
        return;
    }

    if (event->type == KeyPress) {
        if (fv->on_key) {
            fv->on_key(event, fv->userdata);
        }
        return;
    }

    if (event->type != ButtonPress) {
        return;
    }

    unsigned int btn = event->xbutton.button;
    if (btn == Button4) {
        scroll_by(fv, -3);
        return;
    }
    if (btn == Button5) {
        scroll_by(fv, 3);
        return;
    }

    int row = fv->scroll_offset + rh->slot;
    int total = entry_count(fv);
    if (row < 0 || row >= total) {
        row = -1;
    }

    WMSetFocusToWidget(fv->container);

    if (btn == Button1) {
        if (row < 0) {
            fv->selected_row = -1;
            fv->last_click_row = -1;
            render_rows(fv);
            if (fv->on_select) {
                fv->on_select(-1, fv->userdata);
            }
            return;
        }

        Time now = event->xbutton.time;
        bool is_dbl = (row == fv->last_click_row &&
                       now >= fv->last_click_time &&
                       (now - fv->last_click_time) <= FV_DBLCLICK_MS);
        fv->last_click_time = now;
        fv->last_click_row = row;

        fv->selected_row = row;
        render_rows(fv);
        if (fv->on_select) {
            fv->on_select(row, fv->userdata);
        }
        if (is_dbl && fv->on_open) {
            fv->last_click_row = -1;
            fv->on_open(row, fv->userdata);
        }
    } else if (btn == Button3) {
        fv->selected_row = row;
        render_rows(fv);
        if (fv->on_select) {
            fv->on_select(row, fv->userdata);
        }
        if (fv->on_context) {
            fv->on_context(row, event->xbutton.x_root, event->xbutton.y_root, fv->userdata);
        }
    }
}

static void on_body_event(XEvent *event, void *data) {
    FileView *fv = data;
    if (!fv) {
        return;
    }

    if (event->type == KeyPress) {
        if (fv->on_key) {
            fv->on_key(event, fv->userdata);
        }
        return;
    }

    if (event->type != ButtonPress) {
        return;
    }

    unsigned int btn = event->xbutton.button;
    if (btn == Button4) {
        scroll_by(fv, -3);
    } else if (btn == Button5) {
        scroll_by(fv, 3);
    } else if (btn == Button1) {
        WMSetFocusToWidget(fv->container);
        fv->selected_row = -1;
        fv->last_click_row = -1;
        render_rows(fv);
        if (fv->on_select) {
            fv->on_select(-1, fv->userdata);
        }
    } else if (btn == Button3) {
        WMSetFocusToWidget(fv->container);
        fv->selected_row = -1;
        render_rows(fv);
        if (fv->on_select) {
            fv->on_select(-1, fv->userdata);
        }
        if (fv->on_context) {
            fv->on_context(-1, event->xbutton.x_root, event->xbutton.y_root, fv->userdata);
        }
    }
}

static void on_sb_event(XEvent *event, void *data) {
    FileView *fv = data;
    if (!fv) {
        return;
    }

    if (event->type == Expose) {
        sb_redraw(fv);
        return;
    }

    if (event->type == ButtonPress) {
        unsigned int btn = event->xbutton.button;
        if (btn == Button4) {
            scroll_by(fv, -3);
            return;
        }
        if (btn == Button5) {
            scroll_by(fv, 3);
            return;
        }
        if (btn != Button1) {
            return;
        }

        int my = event->xbutton.y;
        int ms = max_scroll(fv);
        if (ms <= 0) {
            return;
        }

        if (my < FV_ARROW_H) {
            scroll_by(fv, -1);
            return;
        }
        if (my >= fv->body_h - FV_ARROW_H) {
            scroll_by(fv, 1);
            return;
        }

        int ty, th, ky, kh;
        sb_compute_thumb(fv, &ty, &th, &ky, &kh);
        if (my >= ky && my <= ky + kh) {
            fv->sb_dragging = true;
            fv->sb_drag_offset = my - ky;
        } else if (my < ky) {
            int page = (fv->visible_rows > 1) ? (fv->visible_rows - 1) : 1;
            scroll_by(fv, -page);
        } else {
            int page = (fv->visible_rows > 1) ? (fv->visible_rows - 1) : 1;
            scroll_by(fv, page);
        }
    } else if (event->type == MotionNotify && fv->sb_dragging) {
        int ty, th, ky, kh;
        sb_compute_thumb(fv, &ty, &th, &ky, &kh);
        int range = th - kh;
        int ms = max_scroll(fv);
        if (range > 0 && ms > 0) {
            int target_ky = event->xmotion.y - fv->sb_drag_offset;
            if (target_ky < ty) {
                target_ky = ty;
            }
            if (target_ky > ty + range) {
                target_ky = ty + range;
            }
            int next_off = (int)((double)(target_ky - ty) * (double)ms / (double)range + 0.5);
            if (next_off != fv->scroll_offset) {
                fv->scroll_offset = next_off;
                render_rows(fv);
            }
        }
    } else if (event->type == ButtonRelease && event->xbutton.button == Button1) {
        fv->sb_dragging = false;
    }
}

static void on_hdr_name(WMWidget *w, void *data) {
    (void)w;
    FileView *fv = data;
    SortMode next = (fv->sort_mode == SORT_NAME_ASC) ? SORT_NAME_DESC : SORT_NAME_ASC;
    if (fv->on_sort) {
        fv->on_sort(next, fv->userdata);
    }
}

static void on_hdr_size(WMWidget *w, void *data) {
    (void)w;
    FileView *fv = data;
    SortMode next = (fv->sort_mode == SORT_SIZE_DESC) ? SORT_SIZE_ASC : SORT_SIZE_DESC;
    if (fv->on_sort) {
        fv->on_sort(next, fv->userdata);
    }
}

static void on_hdr_date(WMWidget *w, void *data) {
    (void)w;
    FileView *fv = data;
    SortMode next = (fv->sort_mode == SORT_MTIME_DESC) ? SORT_MTIME_ASC : SORT_MTIME_DESC;
    if (fv->on_sort) {
        fv->on_sort(next, fv->userdata);
    }
}

static void on_hdr_mode(WMWidget *w, void *data) {
    (void)w;
    FileView *fv = data;
    SortMode next = (fv->sort_mode == SORT_MODE_ASC) ? SORT_MODE_DESC : SORT_MODE_ASC;
    if (fv->on_sort) {
        fv->on_sort(next, fv->userdata);
    }
}

static void apply_row_geometries(FileView *fv) {
    const ColumnLayout *c = &fv->cols;
    for (int i = 0; i < fv->pool_count; i++) {
        TableRow *r = &fv->rows[i];
        WMMoveWidget(r->frame, 0, i * FV_ROW_H);
        WMResizeWidget(r->frame, (unsigned int)c->table_w, FV_ROW_H);

        WMMoveWidget(r->name_lbl, c->name_x + 6, 1);
        WMResizeWidget(r->name_lbl, (unsigned int)(c->name_w - 10), FV_ROW_H - 2);

        WMMoveWidget(r->size_lbl, c->size_x + 4, 1);
        WMResizeWidget(r->size_lbl, (unsigned int)(c->size_w - 10), FV_ROW_H - 2);

        WMMoveWidget(r->date_lbl, c->date_x + 4, 1);
        WMResizeWidget(r->date_lbl, (unsigned int)(c->date_w - 8), FV_ROW_H - 2);

        WMMoveWidget(r->mode_lbl, c->mode_x + 4, 1);
        WMResizeWidget(r->mode_lbl, (unsigned int)(c->mode_w - 8), FV_ROW_H - 2);
    }
}

static void create_row_pool(FileView *fv) {
    unsigned long mask = ButtonPressMask | KeyPressMask;
    fv->pool_count = FV_MAX_ROWS;
    for (int i = 0; i < fv->pool_count; i++) {
        TableRow *r = &fv->rows[i];
        r->handle.fv = fv;
        r->handle.slot = i;
        r->mapped = false;

        r->frame = WMCreateFrame(fv->body_frame);
        WMSetFrameRelief(r->frame, WRFlat);

        r->name_lbl = WMCreateLabel(r->frame);
        WMSetLabelTextAlignment(r->name_lbl, WALeft);

        r->size_lbl = WMCreateLabel(r->frame);
        WMSetLabelTextAlignment(r->size_lbl, WARight);

        r->date_lbl = WMCreateLabel(r->frame);
        WMSetLabelTextAlignment(r->date_lbl, WALeft);

        r->mode_lbl = WMCreateLabel(r->frame);
        WMSetLabelTextAlignment(r->mode_lbl, WALeft);

        WMCreateEventHandler(WMWidgetView(r->frame), mask, on_row_mouse, &r->handle);
        WMCreateEventHandler(WMWidgetView(r->name_lbl), mask, on_row_mouse, &r->handle);
        WMCreateEventHandler(WMWidgetView(r->size_lbl), mask, on_row_mouse, &r->handle);
        WMCreateEventHandler(WMWidgetView(r->date_lbl), mask, on_row_mouse, &r->handle);
        WMCreateEventHandler(WMWidgetView(r->mode_lbl), mask, on_row_mouse, &r->handle);
    }
}

FileView *file_view_create(WMScreen *scr, WMWidget *parent) {
    FileView *fv = calloc(1, sizeof(*fv));
    if (!fv) {
        return NULL;
    }

    fv->scr = scr;
    fv->dpy = WMScreenDisplay(scr);
    fv->selected_row = -1;
    fv->last_click_row = -1;
    fv->sort_mode = SORT_NAME_ASC;

    fv->font_normal = WMDefaultSystemFont(scr);
    fv->font_bold = WMDefaultBoldSystemFont(scr);

    fv->bg_even = WMWhiteColor(scr);
    fv->bg_odd = WMCreateRGBColor(scr, 0xf200, 0xf200, 0xf500, False);
    fv->bg_sel = WMGrayColor(scr);
    fv->fg_normal = WMBlackColor(scr);
    fv->fg_muted = WMDarkGrayColor(scr);
    fv->fg_link = WMCreateRGBColor(scr, 0x1a00, 0x4500, 0x8a00, False);
    fv->fg_exec = WMCreateRGBColor(scr, 0x1800, 0x5c00, 0x2800, False);

    fv->col_track = WMCreateRGBColor(scr, 0x8000, 0x8000, 0x8000, False);
    fv->col_gray = WMGrayColor(scr);
    fv->col_light = WMWhiteColor(scr);
    fv->col_dark = WMDarkGrayColor(scr);
    fv->col_black = WMBlackColor(scr);

    fv->container = WMCreateFrame(parent);
    WMSetFrameRelief(fv->container, WRSunken);

    fv->hdr_name = WMCreateCommandButton(fv->container);
    WMSetButtonAction(fv->hdr_name, on_hdr_name, fv);
    WMSetButtonTextAlignment(fv->hdr_name, WALeft);

    fv->hdr_size = WMCreateCommandButton(fv->container);
    WMSetButtonAction(fv->hdr_size, on_hdr_size, fv);
    WMSetButtonTextAlignment(fv->hdr_size, WARight);

    fv->hdr_date = WMCreateCommandButton(fv->container);
    WMSetButtonAction(fv->hdr_date, on_hdr_date, fv);
    WMSetButtonTextAlignment(fv->hdr_date, WALeft);

    fv->hdr_mode = WMCreateCommandButton(fv->container);
    WMSetButtonAction(fv->hdr_mode, on_hdr_mode, fv);
    WMSetButtonTextAlignment(fv->hdr_mode, WALeft);

    fv->body_frame = WMCreateFrame(fv->container);
    WMSetFrameRelief(fv->body_frame, WRFlat);
    WMSetWidgetBackgroundColor(fv->body_frame, fv->bg_even);

    fv->sb_frame = WMCreateFrame(fv->container);
    WMSetFrameRelief(fv->sb_frame, WRFlat);

    create_row_pool(fv);
    update_header_titles(fv);
    return fv;
}

void file_view_realize(FileView *fv) {
    if (!fv || fv->sb_gc) {
        return;
    }

    WMMapSubwidgets(fv->container);
    for (int i = 0; i < fv->pool_count; i++) {
        WMMapSubwidgets(fv->rows[i].frame);
        WMUnmapWidget(fv->rows[i].frame);
        fv->rows[i].mapped = false;
    }

    fv->sb_win = WMWidgetXID(fv->sb_frame);
    if (fv->sb_win) {
        XGCValues gcv;
        memset(&gcv, 0, sizeof(gcv));
        fv->sb_gc = XCreateGC(fv->dpy, fv->sb_win, 0, &gcv);
        XSelectInput(fv->dpy, fv->sb_win,
                     ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    }

    WMCreateEventHandler(WMWidgetView(fv->container), KeyPressMask, on_body_event, fv);
    WMCreateEventHandler(WMWidgetView(fv->body_frame),
                         ButtonPressMask | KeyPressMask, on_body_event, fv);
    WMCreateEventHandler(WMWidgetView(fv->sb_frame),
                         ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                         on_sb_event, fv);

    render_rows(fv);
}

void file_view_destroy(FileView *fv) {
    if (!fv) {
        return;
    }
    if (fv->sb_gc && fv->dpy) {
        XFreeGC(fv->dpy, fv->sb_gc);
        fv->sb_gc = NULL;
    }
    if (fv->bg_odd) WMReleaseColor(fv->bg_odd);
    if (fv->fg_link) WMReleaseColor(fv->fg_link);
    if (fv->fg_exec) WMReleaseColor(fv->fg_exec);
    if (fv->col_track) WMReleaseColor(fv->col_track);
    free(fv);
}

WMWidget *file_view_widget(FileView *fv) {
    return fv ? (WMWidget *)fv->container : NULL;
}

void file_view_set_geometry(FileView *fv, int x, int y, int w, int h) {
    if (!fv) {
        return;
    }
    if (w < 240) {
        w = 240;
    }
    if (h < 120) {
        h = 120;
    }

    fv->width = w;
    fv->height = h;
    compute_columns(w, &fv->cols);

    WMMoveWidget(fv->container, x, y);
    WMResizeWidget(fv->container, (unsigned int)w, (unsigned int)h);

    const ColumnLayout *c = &fv->cols;

    WMMoveWidget(fv->hdr_name, FV_BORDER + c->name_x, FV_BORDER);
    WMResizeWidget(fv->hdr_name, (unsigned int)c->name_w, FV_HEADER_H);

    WMMoveWidget(fv->hdr_size, FV_BORDER + c->size_x, FV_BORDER);
    WMResizeWidget(fv->hdr_size, (unsigned int)c->size_w, FV_HEADER_H);

    WMMoveWidget(fv->hdr_date, FV_BORDER + c->date_x, FV_BORDER);
    WMResizeWidget(fv->hdr_date, (unsigned int)c->date_w, FV_HEADER_H);

    WMMoveWidget(fv->hdr_mode, FV_BORDER + c->mode_x, FV_BORDER);
    WMResizeWidget(fv->hdr_mode, (unsigned int)c->mode_w, FV_HEADER_H);

    int body_y = FV_BORDER + FV_HEADER_H;
    int body_h = h - body_y - FV_BORDER;
    if (body_h < FV_ROW_H) {
        body_h = FV_ROW_H;
    }
    fv->body_h = body_h;
    fv->visible_rows = body_h / FV_ROW_H;
    if (fv->visible_rows < 1) {
        fv->visible_rows = 1;
    }
    if (fv->visible_rows > fv->pool_count) {
        fv->visible_rows = fv->pool_count;
    }

    WMMoveWidget(fv->body_frame, FV_BORDER, body_y);
    WMResizeWidget(fv->body_frame, (unsigned int)c->table_w, (unsigned int)body_h);

    WMMoveWidget(fv->sb_frame, FV_BORDER + c->table_w, body_y);
    WMResizeWidget(fv->sb_frame, FV_SCROLL_W, (unsigned int)body_h);

    apply_row_geometries(fv);
    render_rows(fv);
}

void file_view_set_listing(FileView *fv, const DirListing *listing, SortMode sort_mode,
                           int selected_row, bool reset_scroll) {
    if (!fv) {
        return;
    }
    fv->listing = listing;
    fv->sort_mode = sort_mode;
    fv->selected_row = selected_row;
    fv->last_click_row = -1;
    if (reset_scroll) {
        fv->scroll_offset = 0;
    }
    if (selected_row >= 0) {
        ensure_row_visible(fv, selected_row);
    }
    update_header_titles(fv);
    render_rows(fv);
}

void file_view_set_selected(FileView *fv, int row, bool ensure_visible) {
    if (!fv) {
        return;
    }
    int total = entry_count(fv);
    if (row < 0 || row >= total) {
        fv->selected_row = -1;
    } else {
        fv->selected_row = row;
        if (ensure_visible) {
            ensure_row_visible(fv, row);
        }
    }
    render_rows(fv);
}

int file_view_get_selected(const FileView *fv) {
    return fv ? fv->selected_row : -1;
}

void file_view_move_selection(FileView *fv, int delta) {
    if (!fv) {
        return;
    }
    int total = entry_count(fv);
    if (total <= 0) {
        return;
    }
    int next;
    if (fv->selected_row < 0) {
        next = (delta >= 0) ? 0 : (total - 1);
    } else {
        next = fv->selected_row + delta;
        if (next < 0) {
            next = 0;
        }
        if (next >= total) {
            next = total - 1;
        }
    }
    fv->selected_row = next;
    ensure_row_visible(fv, next);
    render_rows(fv);
    if (fv->on_select) {
        fv->on_select(next, fv->userdata);
    }
}

void file_view_select_edge(FileView *fv, bool to_end) {
    if (!fv) {
        return;
    }
    int total = entry_count(fv);
    if (total <= 0) {
        return;
    }
    int next = to_end ? (total - 1) : 0;
    fv->selected_row = next;
    ensure_row_visible(fv, next);
    render_rows(fv);
    if (fv->on_select) {
        fv->on_select(next, fv->userdata);
    }
}

int file_view_visible_rows(const FileView *fv) {
    return (fv && fv->visible_rows > 0) ? fv->visible_rows : 1;
}

void file_view_refresh(FileView *fv) {
    if (!fv) {
        return;
    }
    render_rows(fv);
}

void file_view_set_callbacks(FileView *fv,
                             FileViewSelectCb on_select,
                             FileViewOpenCb on_open,
                             FileViewContextCb on_context,
                             FileViewSortCb on_sort,
                             FileViewKeyCb on_key,
                             void *userdata) {
    if (!fv) {
        return;
    }
    fv->on_select = on_select;
    fv->on_open = on_open;
    fv->on_context = on_context;
    fv->on_sort = on_sort;
    fv->on_key = on_key;
    fv->userdata = userdata;
}
