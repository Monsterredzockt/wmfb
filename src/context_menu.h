#ifndef WMFB_CONTEXT_MENU_H
#define WMFB_CONTEXT_MENU_H

#include <WINGs/WINGs.h>
#include <stdbool.h>

typedef void (*ContextMenuAction)(int item_id, void *userdata);

typedef struct {
    int id;
    const char *label;      /* NULL for separator */
    const char *shortcut;   /* Optional right-aligned hint, e.g. "Ctrl+C" */
    bool enabled;
    bool is_separator;
} ContextMenuItem;

typedef struct ContextMenu ContextMenu;

ContextMenu *context_menu_create(WMScreen *scr);
void context_menu_destroy(ContextMenu *menu);

/* Shows a popup menu at root screen coordinates (root_x, root_y). */
void context_menu_popup(ContextMenu *menu,
                        const ContextMenuItem *items,
                        int count,
                        int root_x,
                        int root_y,
                        ContextMenuAction on_action,
                        void *userdata);

void context_menu_hide(ContextMenu *menu);
bool context_menu_is_open(const ContextMenu *menu);

#endif
