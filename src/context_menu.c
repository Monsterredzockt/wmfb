#define _XOPEN_SOURCE 700
#include "context_menu.h"

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <stdlib.h>
#include <string.h>

#define CM_MAX_ITEMS 24
#define CM_ITEM_H    22
#define CM_SEP_H     7
#define CM_PAD_X     4
#define CM_PAD_Y     4
#define CM_MIN_W     210
#define CM_SHORT_W   72

typedef struct {
    ContextMenu *menu;
    int index;
} MenuItemHandle;

typedef struct {
    int id;
    bool enabled;
    bool is_separator;
    WMFrame *frame;
    WMLabel *label;
    WMLabel *shortcut_lbl;
    MenuItemHandle handle;
} MenuRow;

struct ContextMenu {
    WMScreen *scr;
    Display *dpy;

    WMWindow *win;
    WMFrame *outer;
    Window win_xid;
    int x;
    int y;
    int w;
    int h;

    MenuRow rows[CM_MAX_ITEMS];
    int row_count;
    int hover_index;
    bool open;
    bool grabbed;

    WMColor *bg_normal;
    WMColor *bg_hover;
    WMColor *fg_normal;
    WMColor *fg_muted;

    ContextMenuAction on_action;
    void *userdata;
};

static void set_row_hover(ContextMenu *m, int idx, bool hover) {
    if (idx < 0 || idx >= m->row_count) {
        return;
    }
    MenuRow *r = &m->rows[idx];
    if (r->is_separator || !r->enabled) {
        return;
    }
    WMColor *bg = hover ? m->bg_hover : m->bg_normal;
    WMSetWidgetBackgroundColor(r->frame, bg);
    if (r->label) {
        WMSetWidgetBackgroundColor(r->label, bg);
    }
    if (r->shortcut_lbl) {
        WMSetWidgetBackgroundColor(r->shortcut_lbl, bg);
    }
}

static bool point_inside_menu(const ContextMenu *m, int root_x, int root_y) {
    return (root_x >= m->x && root_x < m->x + m->w &&
            root_y >= m->y && root_y < m->y + m->h);
}

static int item_at_root_y(const ContextMenu *m, int root_x, int root_y) {
    if (!point_inside_menu(m, root_x, root_y)) {
        return -1;
    }
    int local_y = root_y - m->y - CM_PAD_Y;
    int cy = 0;
    for (int i = 0; i < m->row_count; i++) {
        int rh = m->rows[i].is_separator ? CM_SEP_H : CM_ITEM_H;
        if (local_y >= cy && local_y < cy + rh) {
            return i;
        }
        cy += rh;
    }
    return -1;
}

static void on_menu_item_event(XEvent *event, void *data) {
    MenuItemHandle *h = data;
    ContextMenu *m = h->menu;
    if (!m || !m->open) {
        return;
    }

    if (event->type == KeyPress) {
        KeySym ks = XLookupKeysym(&event->xkey, 0);
        if (ks == XK_Escape) {
            context_menu_hide(m);
        }
        return;
    }

    if (event->type == MotionNotify) {
        int idx = item_at_root_y(m, event->xmotion.x_root, event->xmotion.y_root);
        if (idx != m->hover_index) {
            set_row_hover(m, m->hover_index, false);
            m->hover_index = idx;
            set_row_hover(m, m->hover_index, true);
        }
        return;
    }

    if (event->type == EnterNotify) {
        if (h->index != m->hover_index) {
            set_row_hover(m, m->hover_index, false);
            m->hover_index = h->index;
            set_row_hover(m, m->hover_index, true);
        }
        return;
    }

    if (event->type == LeaveNotify) {
        if (m->hover_index == h->index) {
            set_row_hover(m, m->hover_index, false);
            m->hover_index = -1;
        }
        return;
    }

    if (event->type == ButtonPress) {
        int rx = event->xbutton.x_root;
        int ry = event->xbutton.y_root;
        int idx = item_at_root_y(m, rx, ry);
        if (idx < 0 || idx >= m->row_count) {
            context_menu_hide(m);
            return;
        }
        MenuRow *r = &m->rows[idx];
        if (r->is_separator || !r->enabled) {
            return;
        }
        if (event->xbutton.button == Button1 || event->xbutton.button == Button3) {
            int chosen_id = r->id;
            ContextMenuAction cb = m->on_action;
            void *ud = m->userdata;
            /* Always ungrab and close before running callback so modal dialogs never deadlock. */
            context_menu_hide(m);
            if (cb) {
                cb(chosen_id, ud);
            }
        }
    }
}

static void on_menu_window_event(XEvent *event, void *data) {
    ContextMenu *m = data;
    if (!m || !m->open) {
        return;
    }

    if (event->type == KeyPress) {
        KeySym ks = XLookupKeysym(&event->xkey, 0);
        if (ks == XK_Escape) {
            context_menu_hide(m);
        }
    } else if (event->type == MotionNotify) {
        int idx = item_at_root_y(m, event->xmotion.x_root, event->xmotion.y_root);
        if (idx != m->hover_index) {
            set_row_hover(m, m->hover_index, false);
            m->hover_index = idx;
            set_row_hover(m, m->hover_index, true);
        }
    } else if (event->type == ButtonPress) {
        int rx = event->xbutton.x_root;
        int ry = event->xbutton.y_root;
        int idx = item_at_root_y(m, rx, ry);
        if (idx < 0 || idx >= m->row_count) {
            context_menu_hide(m);
            return;
        }
        MenuRow *r = &m->rows[idx];
        if (r->is_separator || !r->enabled) {
            return;
        }
        if (event->xbutton.button == Button1 || event->xbutton.button == Button3) {
            int chosen_id = r->id;
            ContextMenuAction cb = m->on_action;
            void *ud = m->userdata;
            context_menu_hide(m);
            if (cb) {
                cb(chosen_id, ud);
            }
        }
    }
}

ContextMenu *context_menu_create(WMScreen *scr) {
    ContextMenu *m = calloc(1, sizeof(*m));
    if (!m) {
        return NULL;
    }
    m->scr = scr;
    m->dpy = WMScreenDisplay(scr);
    m->hover_index = -1;
    m->bg_normal = WMGrayColor(scr);
    m->bg_hover = WMWhiteColor(scr);
    m->fg_normal = WMBlackColor(scr);
    m->fg_muted = WMDarkGrayColor(scr);
    return m;
}

void context_menu_hide(ContextMenu *m) {
    if (!m) {
        return;
    }
    if (m->grabbed && m->dpy) {
        XUngrabPointer(m->dpy, CurrentTime);
        XFlush(m->dpy);
        m->grabbed = false;
    }
    if (m->win) {
        WMUnmapWidget(m->win);
        WMDestroyWidget(m->win);
        m->win = NULL;
        m->outer = NULL;
        m->win_xid = 0;
    }
    memset(m->rows, 0, sizeof(m->rows));
    m->row_count = 0;
    m->hover_index = -1;
    m->open = false;
}

void context_menu_destroy(ContextMenu *m) {
    if (!m) {
        return;
    }
    context_menu_hide(m);
    free(m);
}

bool context_menu_is_open(const ContextMenu *m) {
    return (m && m->open);
}

void context_menu_popup(ContextMenu *m,
                        const ContextMenuItem *items,
                        int count,
                        int root_x,
                        int root_y,
                        ContextMenuAction on_action,
                        void *userdata) {
    if (!m || !items || count <= 0) {
        return;
    }

    context_menu_hide(m);

    if (count > CM_MAX_ITEMS) {
        count = CM_MAX_ITEMS;
    }

    WMFont *font = WMDefaultSystemFont(m->scr);
    int max_label_w = 80;
    int total_h = 2 * CM_PAD_Y;

    for (int i = 0; i < count; i++) {
        if (items[i].is_separator || !items[i].label) {
            total_h += CM_SEP_H;
        } else {
            total_h += CM_ITEM_H;
            int lw = WMWidthOfString(font, items[i].label, (int)strlen(items[i].label));
            if (lw > max_label_w) {
                max_label_w = lw;
            }
        }
    }

    int menu_w = max_label_w + CM_SHORT_W + 24;
    if (menu_w < CM_MIN_W) {
        menu_w = CM_MIN_W;
    }

    int scr_w = (int)WMScreenWidth(m->scr);
    int scr_h = (int)WMScreenHeight(m->scr);
    int px = root_x;
    int py = root_y;
    if (px + menu_w > scr_w - 4) {
        px = scr_w - menu_w - 4;
    }
    if (py + total_h > scr_h - 4) {
        py = scr_h - total_h - 4;
    }
    if (px < 0) {
        px = 0;
    }
    if (py < 0) {
        py = 0;
    }

    m->x = px;
    m->y = py;
    m->w = menu_w;
    m->h = total_h;
    m->on_action = on_action;
    m->userdata = userdata;
    m->row_count = count;
    m->hover_index = -1;

    m->win = WMCreateWindow(m->scr, "contextMenu");
    WMResizeWidget(m->win, (unsigned int)menu_w, (unsigned int)total_h);

    m->outer = WMCreateFrame(m->win);
    WMMoveWidget(m->outer, 0, 0);
    WMResizeWidget(m->outer, (unsigned int)menu_w, (unsigned int)total_h);
    WMSetFrameRelief(m->outer, WRRaised);
    WMSetWidgetBackgroundColor(m->outer, m->bg_normal);

    unsigned long item_mask = ButtonPressMask | EnterWindowMask | LeaveWindowMask |
                              PointerMotionMask | KeyPressMask;
    int cy = CM_PAD_Y;
    int inner_w = menu_w - 2 * CM_PAD_X;

    for (int i = 0; i < count; i++) {
        MenuRow *r = &m->rows[i];
        r->id = items[i].id;
        r->enabled = items[i].enabled;
        r->is_separator = (items[i].is_separator || !items[i].label);
        r->handle.menu = m;
        r->handle.index = i;

        if (r->is_separator) {
            r->frame = WMCreateFrame(m->outer);
            WMMoveWidget(r->frame, CM_PAD_X + 2, cy + 2);
            WMResizeWidget(r->frame, (unsigned int)(inner_w - 4), 2);
            WMSetFrameRelief(r->frame, WRGroove);
            cy += CM_SEP_H;
            continue;
        }

        r->frame = WMCreateFrame(m->outer);
        WMMoveWidget(r->frame, CM_PAD_X, cy);
        WMResizeWidget(r->frame, (unsigned int)inner_w, CM_ITEM_H);
        WMSetFrameRelief(r->frame, WRFlat);
        WMSetWidgetBackgroundColor(r->frame, m->bg_normal);

        int label_w = inner_w - CM_SHORT_W - 10;
        r->label = WMCreateLabel(r->frame);
        WMMoveWidget(r->label, 8, 1);
        WMResizeWidget(r->label, (unsigned int)label_w, CM_ITEM_H - 2);
        WMSetLabelTextAlignment(r->label, WALeft);
        WMSetWidgetBackgroundColor(r->label, m->bg_normal);
        WMSetLabelTextColor(r->label, r->enabled ? m->fg_normal : m->fg_muted);
        WMSetLabelText(r->label, items[i].label);

        if (items[i].shortcut && items[i].shortcut[0] != '\0') {
            r->shortcut_lbl = WMCreateLabel(r->frame);
            WMMoveWidget(r->shortcut_lbl, inner_w - CM_SHORT_W - 6, 1);
            WMResizeWidget(r->shortcut_lbl, CM_SHORT_W, CM_ITEM_H - 2);
            WMSetLabelTextAlignment(r->shortcut_lbl, WARight);
            WMSetWidgetBackgroundColor(r->shortcut_lbl, m->bg_normal);
            WMSetLabelTextColor(r->shortcut_lbl, m->fg_muted);
            WMSetLabelText(r->shortcut_lbl, items[i].shortcut);
        }

        WMCreateEventHandler(WMWidgetView(r->frame), item_mask, on_menu_item_event, &r->handle);
        WMCreateEventHandler(WMWidgetView(r->label), item_mask, on_menu_item_event, &r->handle);
        if (r->shortcut_lbl) {
            WMCreateEventHandler(WMWidgetView(r->shortcut_lbl), item_mask,
                                 on_menu_item_event, &r->handle);
        }

        cy += CM_ITEM_H;
    }

    WMRealizeWidget(m->win);
    m->win_xid = WMWidgetXID(m->win);
    if (m->win_xid) {
        XSetWindowAttributes swa;
        swa.override_redirect = True;
        swa.save_under = True;
        XChangeWindowAttributes(m->dpy, m->win_xid, CWOverrideRedirect | CWSaveUnder, &swa);
        XMoveWindow(m->dpy, m->win_xid, px, py);
    }

    for (int i = 0; i < count; i++) {
        if (!m->rows[i].is_separator) {
            WMMapSubwidgets(m->rows[i].frame);
        }
    }
    WMMapSubwidgets(m->outer);
    WMMapSubwidgets(m->win);
    WMMapWidget(m->win);
    if (m->win_xid) {
        XRaiseWindow(m->dpy, m->win_xid);
    }

    WMCreateEventHandler(WMWidgetView(m->win),
                         ButtonPressMask | PointerMotionMask | KeyPressMask,
                         on_menu_window_event, m);
    WMCreateEventHandler(WMWidgetView(m->outer),
                         ButtonPressMask | PointerMotionMask | KeyPressMask,
                         on_menu_window_event, m);

    if (m->win_xid) {
        int status = XGrabPointer(m->dpy, m->win_xid, False,
                                  ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                                  GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
        m->grabbed = (status == GrabSuccess);
    }

    m->open = true;
    XFlush(m->dpy);
}
