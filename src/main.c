#define _XOPEN_SOURCE 700
#include "context_menu.h"
#include "file_view.h"
#include "fs_ops.h"
#include "history.h"
#include "places.h"

#include <WINGs/WINGs.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD        8
#define NAV_H      40
#define STATUS_H   26
#define SIDEBAR_W  176
#define HDR_H      24
#define INIT_WIN_W 980
#define INIT_WIN_H 580
#define MIN_WIN_W  760
#define MIN_WIN_H  420

typedef enum {
    CLIP_NONE = 0,
    CLIP_COPY,
    CLIP_CUT
} ClipMode;

typedef enum {
    CTX_OPEN = 1,
    CTX_CUT,
    CTX_COPY,
    CTX_PASTE,
    CTX_RENAME,
    CTX_DELETE,
    CTX_MKDIR,
    CTX_REFRESH,
    CTX_TOGGLE_HIDDEN,
    CTX_PROPERTIES
} ContextItemId;

typedef struct {
    ClipMode mode;
    char path[PATH_MAX];
    char name[NAME_MAX + 1];
} ClipboardState;

typedef struct {
    WMScreen *scr;
    WMWindow *win;

    /* Single slim navigation toolbar */
    WMFrame *nav_frame;
    WMButton *back_btn;
    WMButton *fwd_btn;
    WMButton *up_btn;
    WMButton *home_btn;
    WMTextField *path_field;
    WMButton *go_btn;
    WMButton *refresh_btn;
    WMButton *hidden_chk;

    /* Main content area */
    WMLabel *places_label;
    WMList *places_list;
    FileView *file_view;

    /* Status bar */
    WMFrame *status_frame;
    WMLabel *status_label;
    WMLabel *clip_label;

    /* Context menu & Properties dialog */
    ContextMenu *ctx_menu;
    WMWindow *info_win;

    /* State */
    DirListing listing;
    NavHistory history;
    PlaceList places;
    ClipboardState clip;
    bool show_hidden;
    SortMode sort_mode;
    int selected_row;
    bool updating_ui;
    int last_w;
    int last_h;
} AppState;

static void set_status(AppState *app, const char *msg) {
    if (app && app->status_label && msg) {
        WMSetLabelText(app->status_label, msg);
    }
}

static void update_clipboard_label(AppState *app) {
    if (!app || !app->clip_label) {
        return;
    }
    if (app->clip.mode == CLIP_NONE) {
        WMSetLabelText(app->clip_label, "");
    } else {
        const char *mode_str = (app->clip.mode == CLIP_CUT) ? "Ausschneiden" : "Kopieren";
        char buf[NAME_MAX + 64];
        snprintf(buf, sizeof(buf), "Ablage: %s „%.40s“", mode_str, app->clip.name);
        WMSetLabelText(app->clip_label, buf);
    }
}

static void show_error_alert(AppState *app, const char *title, const char *msg) {
    WMRunAlertPanel(app->scr, app->win, title, msg, "OK", NULL, NULL);
}

static void show_errno_alert(AppState *app, const char *action, const char *target, int err) {
    char msg[PATH_MAX + 192];
    const char *reason = (err > 0) ? strerror(err) : "Unbekannter Fehler";
    if (target && target[0] != '\0') {
        snprintf(msg, sizeof(msg), "%s fehlgeschlagen:\n%s\n\nGrund: %s", action, target, reason);
    } else {
        snprintf(msg, sizeof(msg), "%s fehlgeschlagen.\n\nGrund: %s", action, reason);
    }
    show_error_alert(app, "Fehler", msg);
}

static const FileEntry *get_selected_entry(const AppState *app) {
    if (!app || app->selected_row < 0 || app->selected_row >= app->listing.count) {
        return NULL;
    }
    return &app->listing.entries[app->selected_row];
}

static void update_nav_states(AppState *app) {
    WMSetButtonEnabled(app->back_btn, history_can_back(&app->history));
    WMSetButtonEnabled(app->fwd_btn, history_can_forward(&app->history));
    WMSetButtonEnabled(app->up_btn, strcmp(app->listing.path, "/") != 0);
    update_clipboard_label(app);
}

static void update_status_summary(AppState *app) {
    char buf[PATH_MAX + 192];
    const FileEntry *e = get_selected_entry(app);
    if (e) {
        char entry_buf[PATH_MAX + 64];
        fs_format_entry_summary(e, entry_buf, sizeof(entry_buf));
        snprintf(buf, sizeof(buf), "%d Ordner, %d Dateien  |  %s",
                 app->listing.dir_count, app->listing.file_count, entry_buf);
    } else {
        snprintf(buf, sizeof(buf), "%d Einträge (%d Ordner, %d Dateien)",
                 app->listing.dir_count + app->listing.file_count,
                 app->listing.dir_count, app->listing.file_count);
    }
    set_status(app, buf);
}

static void update_window_title(AppState *app) {
    char title[PATH_MAX + 16];
    snprintf(title, sizeof(title), "wmfb - %s", app->listing.path);
    WMSetWindowTitle(app->win, title);
}

static void sync_places_selection(AppState *app) {
    app->updating_ui = true;
    int match = -1;
    for (int i = 0; i < app->places.count; i++) {
        if (strcmp(app->places.entries[i].path, app->listing.path) == 0) {
            match = i;
            break;
        }
    }
    if (match >= 0) {
        WMSelectListItem(app->places_list, match);
    } else {
        WMUnselectAllListItems(app->places_list);
    }
    app->updating_ui = false;
}

static void populate_places_list(AppState *app) {
    app->updating_ui = true;
    places_discover(&app->places);
    WMClearList(app->places_list);
    for (int i = 0; i < app->places.count; i++) {
        WMAddListItem(app->places_list, app->places.entries[i].label);
    }
    app->updating_ui = false;
    sync_places_selection(app);
}

static bool reload_directory(AppState *app, const char *path, bool push_history,
                             const char *select_name, bool reset_scroll) {
    DirListing next;
    dir_listing_init(&next);

    int err = fs_read_dir(path, app->show_hidden, app->sort_mode, &next);
    if (err != 0) {
        show_errno_alert(app, "Verzeichnis öffnen", path, err);
        dir_listing_free(&next);
        if (app->listing.path[0] != '\0') {
            WMSetTextFieldText(app->path_field, app->listing.path);
        }
        return false;
    }

    dir_listing_free(&app->listing);
    app->listing = next;

    if (push_history) {
        history_push(&app->history, app->listing.path);
    }

    int sel_row = -1;
    if (select_name && select_name[0] != '\0') {
        for (int i = 0; i < app->listing.count; i++) {
            if (strcmp(app->listing.entries[i].name, select_name) == 0) {
                sel_row = i;
                break;
            }
        }
    }
    app->selected_row = sel_row;

    file_view_set_listing(app->file_view, &app->listing, app->sort_mode, sel_row, reset_scroll);
    WMSetTextFieldText(app->path_field, app->listing.path);
    update_window_title(app);
    sync_places_selection(app);
    update_nav_states(app);
    update_status_summary(app);
    return true;
}

static void navigate_to(AppState *app, const char *path) {
    if (!path || path[0] == '\0') {
        return;
    }
    char resolved[PATH_MAX];
    if (fs_resolve_path(path, resolved, sizeof(resolved)) != 0) {
        show_errno_alert(app, "Pfad öffnen", path, errno ? errno : ENOENT);
        WMSetTextFieldText(app->path_field, app->listing.path);
        return;
    }
    reload_directory(app, resolved, true, NULL, true);
}

static void close_info_dialog(AppState *app) {
    if (app && app->info_win) {
        WMUnmapWidget(app->info_win);
        WMDestroyWidget(app->info_win);
        app->info_win = NULL;
    }
}

static void on_info_close(WMWidget *w, void *data) {
    (void)w;
    close_info_dialog(data);
}

static void show_info_dialog(AppState *app) {
    const FileEntry *e = get_selected_entry(app);
    if (!e) {
        return;
    }

    close_info_dialog(app);

    char details[PATH_MAX * 2 + 512];
    fs_format_entry_details(e, details, sizeof(details));

    app->info_win = WMCreateWindow(app->scr, "propertiesDialog");
    WMSetWindowTitle(app->info_win, "Eigenschaften");
    WMResizeWidget(app->info_win, 460, 230);
    WMSetWindowCloseAction(app->info_win, on_info_close, app);

    WMLabel *lbl = WMCreateLabel(app->info_win);
    WMMoveWidget(lbl, 14, 14);
    WMResizeWidget(lbl, 432, 162);
    WMSetLabelRelief(lbl, WRSunken);
    WMSetLabelWraps(lbl, True);
    WMSetLabelText(lbl, details);

    WMButton *close_btn = WMCreateCommandButton(app->info_win);
    WMMoveWidget(close_btn, 346, 188);
    WMResizeWidget(close_btn, 100, 28);
    WMSetButtonText(close_btn, "Schließen");
    WMSetButtonAction(close_btn, on_info_close, app);

    WMRealizeWidget(app->info_win);
    WMMapSubwidgets(app->info_win);
    WMMapWidget(app->info_win);
}

static void open_selected_entry(AppState *app) {
    const FileEntry *e = get_selected_entry(app);
    if (!e) {
        return;
    }
    if (e->is_dir) {
        reload_directory(app, e->full_path, true, NULL, true);
        return;
    }
    int err = fs_open_external(e->full_path);
    if (err != 0) {
        show_errno_alert(app, "Datei öffnen (xdg-open)", e->full_path, err);
    } else {
        char msg[NAME_MAX + 64];
        snprintf(msg, sizeof(msg), "Öffne „%s“ via xdg-open...", e->name);
        set_status(app, msg);
    }
}

static void action_back(AppState *app) {
    const char *prev = history_back(&app->history);
    if (prev) {
        char copy[PATH_MAX];
        snprintf(copy, sizeof(copy), "%s", prev);
        reload_directory(app, copy, false, NULL, true);
    }
}

static void action_forward(AppState *app) {
    const char *next = history_forward(&app->history);
    if (next) {
        char copy[PATH_MAX];
        snprintf(copy, sizeof(copy), "%s", next);
        reload_directory(app, copy, false, NULL, true);
    }
}

static void action_up(AppState *app) {
    if (strcmp(app->listing.path, "/") == 0) {
        return;
    }
    char parent[PATH_MAX];
    if (fs_parent_path(app->listing.path, parent, sizeof(parent)) == 0) {
        reload_directory(app, parent, true, NULL, true);
    }
}

static void action_home(AppState *app) {
    navigate_to(app, fs_home_dir());
}

static void action_refresh(AppState *app) {
    const FileEntry *e = get_selected_entry(app);
    char prev_name[NAME_MAX + 1] = {0};
    if (e) {
        snprintf(prev_name, sizeof(prev_name), "%s", e->name);
    }
    populate_places_list(app);
    if (reload_directory(app, app->listing.path, false,
                         prev_name[0] ? prev_name : NULL, false)) {
        set_status(app, "Status: neu geladen.");
    }
}

static void action_go_path_bar(AppState *app) {
    char *txt = WMGetTextFieldText(app->path_field);
    if (!txt) {
        return;
    }
    navigate_to(app, txt);
    wfree(txt);
}

static void action_mkdir(AppState *app) {
    char *name = WMRunInputPanel(app->scr, app->win,
                                 "Neuer Ordner",
                                 "Name des neuen Ordners:",
                                 "",
                                 "Erstellen",
                                 "Abbrechen");
    if (!name) {
        return;
    }

    if (!fs_is_valid_name(name)) {
        wfree(name);
        show_error_alert(app, "Ungültiger Name",
                         "Der Ordnername darf nicht leer sein, kein '/' enthalten\n"
                         "und weder '.' noch '..' heißen.");
        return;
    }

    int err = fs_create_dir(app->listing.path, name);
    if (err != 0) {
        show_errno_alert(app, "Ordner erstellen", name, err);
        wfree(name);
        return;
    }

    reload_directory(app, app->listing.path, false, name, false);
    char msg[NAME_MAX + 64];
    snprintf(msg, sizeof(msg), "Ordner „%s“ erstellt.", name);
    set_status(app, msg);
    wfree(name);
}

static void action_rename(AppState *app) {
    const FileEntry *e = get_selected_entry(app);
    if (!e || e->is_parent) {
        return;
    }

    char old_name[NAME_MAX + 1];
    snprintf(old_name, sizeof(old_name), "%s", e->name);

    char *new_name = WMRunInputPanel(app->scr, app->win,
                                     "Umbenennen",
                                     "Neuer Name:",
                                     old_name,
                                     "Umbenennen",
                                     "Abbrechen");
    if (!new_name) {
        return;
    }

    if (strcmp(old_name, new_name) == 0) {
        wfree(new_name);
        return;
    }

    if (!fs_is_valid_name(new_name)) {
        wfree(new_name);
        show_error_alert(app, "Ungültiger Name",
                         "Der Name darf nicht leer sein, kein '/' enthalten\n"
                         "und weder '.' noch '..' heißen.");
        return;
    }

    int err = fs_rename_entry(app->listing.path, old_name, new_name);
    if (err != 0) {
        show_errno_alert(app, "Umbenennen", new_name, err);
        wfree(new_name);
        return;
    }

    reload_directory(app, app->listing.path, false, new_name, false);
    char msg[NAME_MAX + 64];
    snprintf(msg, sizeof(msg), "Umbenannt in „%s“.", new_name);
    set_status(app, msg);
    wfree(new_name);
}

static void action_clipboard_set(AppState *app, ClipMode mode) {
    const FileEntry *e = get_selected_entry(app);
    if (!e || e->is_parent) {
        return;
    }

    app->clip.mode = mode;
    snprintf(app->clip.path, sizeof(app->clip.path), "%s", e->full_path);
    snprintf(app->clip.name, sizeof(app->clip.name), "%s", e->name);
    update_nav_states(app);

    char msg[NAME_MAX + 64];
    snprintf(msg, sizeof(msg), "%s: „%s“ vorgemerkt.",
             (mode == CLIP_CUT) ? "Ausschneiden" : "Kopieren", app->clip.name);
    set_status(app, msg);
}

static void action_paste(AppState *app) {
    if (app->clip.mode == CLIP_NONE || app->clip.path[0] == '\0') {
        return;
    }

    char dst[PATH_MAX];
    if (fs_join_path(app->listing.path, app->clip.name, dst, sizeof(dst)) != 0) {
        show_error_alert(app, "Einfügen", "Der Zielpfad ist zu lang.");
        return;
    }

    if (strcmp(app->clip.path, dst) == 0) {
        if (app->clip.mode == CLIP_CUT) {
            app->clip.mode = CLIP_NONE;
            app->clip.path[0] = '\0';
            app->clip.name[0] = '\0';
            update_nav_states(app);
            set_status(app, "Status: Quelle und Ziel sind identisch.");
        } else {
            show_error_alert(app, "Kopieren",
                             "Quelle und Ziel sind identisch.\n"
                             "Bitte ein anderes Zielverzeichnis wählen.");
        }
        return;
    }

    bool overwrite = false;
    if (fs_path_exists(dst)) {
        char prompt[NAME_MAX + 128];
        snprintf(prompt, sizeof(prompt),
                 "„%s“ existiert hier bereits.\nSoll der vorhandene Eintrag überschrieben werden?",
                 app->clip.name);
        int res = WMRunAlertPanel(app->scr, app->win,
                                  "Überschreiben bestätigen",
                                  prompt,
                                  "Abbrechen",
                                  "Überschreiben",
                                  NULL);
        if (res != 1) {
            return;
        }
        overwrite = true;
    }

    int err;
    char pasted_name[NAME_MAX + 1];
    snprintf(pasted_name, sizeof(pasted_name), "%s", app->clip.name);

    if (app->clip.mode == CLIP_CUT) {
        err = fs_move_path(app->clip.path, dst, overwrite);
        if (err == 0) {
            app->clip.mode = CLIP_NONE;
            app->clip.path[0] = '\0';
            app->clip.name[0] = '\0';
        }
    } else {
        err = fs_copy_path(app->clip.path, dst, overwrite);
    }

    if (err != 0) {
        show_errno_alert(app,
                         (app->clip.mode == CLIP_CUT) ? "Verschieben" : "Kopieren",
                         dst, err);
        return;
    }

    reload_directory(app, app->listing.path, false, pasted_name, false);
    char msg[NAME_MAX + 64];
    snprintf(msg, sizeof(msg), "Eingefügt: „%s“.", pasted_name);
    set_status(app, msg);
}

static void action_delete(AppState *app) {
    const FileEntry *e = get_selected_entry(app);
    if (!e || e->is_parent) {
        return;
    }

    char target_path[PATH_MAX];
    char target_name[NAME_MAX + 1];
    snprintf(target_path, sizeof(target_path), "%s", e->full_path);
    snprintf(target_name, sizeof(target_name), "%s", e->name);

    char prompt[NAME_MAX + 192];
    if (e->is_symlink) {
        snprintf(prompt, sizeof(prompt),
                 "Symbolischen Link „%s“ wirklich löschen?\n"
                 "(Das Linkziel bleibt erhalten.)",
                 target_name);
    } else if (e->is_dir) {
        snprintf(prompt, sizeof(prompt),
                 "Ordner „%s“ und den gesamten Inhalt endgültig löschen?\n"
                 "Dieser Vorgang kann nicht rückgängig gemacht werden.",
                 target_name);
    } else {
        snprintf(prompt, sizeof(prompt),
                 "Datei „%s“ endgültig löschen?\n"
                 "Dieser Vorgang kann nicht rückgängig gemacht werden.",
                 target_name);
    }

    int res = WMRunAlertPanel(app->scr, app->win,
                              "Löschen bestätigen",
                              prompt,
                              "Abbrechen",
                              "Löschen",
                              NULL);
    if (res != 1) {
        return;
    }

    int err = fs_delete_path(target_path);
    if (err != 0) {
        show_errno_alert(app, "Löschen", target_name, err);
        return;
    }

    if (app->clip.mode != CLIP_NONE && strcmp(app->clip.path, target_path) == 0) {
        app->clip.mode = CLIP_NONE;
        app->clip.path[0] = '\0';
        app->clip.name[0] = '\0';
    }

    reload_directory(app, app->listing.path, false, NULL, false);
    char msg[NAME_MAX + 64];
    snprintf(msg, sizeof(msg), "Gelöscht: „%s“.", target_name);
    set_status(app, msg);
}

static void action_toggle_hidden(AppState *app, bool from_external) {
    if (from_external) {
        app->show_hidden = !app->show_hidden;
        WMSetButtonSelected(app->hidden_chk, app->show_hidden ? 1 : 0);
    } else {
        app->show_hidden = (WMGetButtonSelected(app->hidden_chk) != 0);
    }
    const FileEntry *e = get_selected_entry(app);
    char prev_name[NAME_MAX + 1] = {0};
    if (e) {
        snprintf(prev_name, sizeof(prev_name), "%s", e->name);
    }
    reload_directory(app, app->listing.path, false,
                     prev_name[0] ? prev_name : NULL, false);
}

static void on_context_menu_action(int item_id, void *data) {
    AppState *app = data;
    switch (item_id) {
        case CTX_OPEN:
            open_selected_entry(app);
            break;
        case CTX_CUT:
            action_clipboard_set(app, CLIP_CUT);
            break;
        case CTX_COPY:
            action_clipboard_set(app, CLIP_COPY);
            break;
        case CTX_PASTE:
            action_paste(app);
            break;
        case CTX_RENAME:
            action_rename(app);
            break;
        case CTX_DELETE:
            action_delete(app);
            break;
        case CTX_MKDIR:
            action_mkdir(app);
            break;
        case CTX_REFRESH:
            action_refresh(app);
            break;
        case CTX_TOGGLE_HIDDEN:
            action_toggle_hidden(app, true);
            break;
        case CTX_PROPERTIES:
            show_info_dialog(app);
            break;
        default:
            break;
    }
}

/* FileView callbacks */
static void on_file_view_select(int row, void *data) {
    AppState *app = data;
    app->selected_row = row;
    update_status_summary(app);
}

static void on_file_view_open(int row, void *data) {
    AppState *app = data;
    app->selected_row = row;
    open_selected_entry(app);
}

static void on_file_view_sort(SortMode mode, void *data) {
    AppState *app = data;
    app->sort_mode = mode;
    const FileEntry *e = get_selected_entry(app);
    char prev_name[NAME_MAX + 1] = {0};
    if (e) {
        snprintf(prev_name, sizeof(prev_name), "%s", e->name);
    }
    reload_directory(app, app->listing.path, false,
                     prev_name[0] ? prev_name : NULL, false);
}

static void on_file_view_context(int row, int root_x, int root_y, void *data) {
    AppState *app = data;
    app->selected_row = row;
    update_status_summary(app);

    const FileEntry *e = get_selected_entry(app);
    bool can_paste = (app->clip.mode != CLIP_NONE);
    const char *hidden_label = app->show_hidden ? "Versteckte ausblenden" : "Versteckte anzeigen";

    ContextMenuItem items[16];
    int n = 0;

    if (!e) {
        items[n++] = (ContextMenuItem){ CTX_MKDIR, "Neuer Ordner...", "Ctrl+Shift+N", true, false };
        items[n++] = (ContextMenuItem){ CTX_PASTE, "Einfügen", "Ctrl+V", can_paste, false };
        items[n++] = (ContextMenuItem){ 0, NULL, NULL, false, true };
        items[n++] = (ContextMenuItem){ CTX_REFRESH, "Neu laden", "F5", true, false };
        items[n++] = (ContextMenuItem){ CTX_TOGGLE_HIDDEN, hidden_label, "Ctrl+H", true, false };
    } else if (e->is_parent) {
        items[n++] = (ContextMenuItem){ CTX_OPEN, "Öffnen", "Enter", true, false };
        items[n++] = (ContextMenuItem){ 0, NULL, NULL, false, true };
        items[n++] = (ContextMenuItem){ CTX_PROPERTIES, "Eigenschaften...", "Ctrl+I", true, false };
    } else {
        items[n++] = (ContextMenuItem){ CTX_OPEN, "Öffnen", "Enter", true, false };
        items[n++] = (ContextMenuItem){ 0, NULL, NULL, false, true };
        items[n++] = (ContextMenuItem){ CTX_CUT, "Ausschneiden", "Ctrl+X", true, false };
        items[n++] = (ContextMenuItem){ CTX_COPY, "Kopieren", "Ctrl+C", true, false };
        items[n++] = (ContextMenuItem){ CTX_PASTE, "Einfügen", "Ctrl+V", can_paste, false };
        items[n++] = (ContextMenuItem){ 0, NULL, NULL, false, true };
        items[n++] = (ContextMenuItem){ CTX_RENAME, "Umbenennen...", "F2", true, false };
        items[n++] = (ContextMenuItem){ CTX_DELETE, "Löschen...", "Entf", true, false };
        items[n++] = (ContextMenuItem){ 0, NULL, NULL, false, true };
        items[n++] = (ContextMenuItem){ CTX_MKDIR, "Neuer Ordner...", "Ctrl+Shift+N", true, false };
        items[n++] = (ContextMenuItem){ CTX_REFRESH, "Neu laden", "F5", true, false };
        items[n++] = (ContextMenuItem){ CTX_TOGGLE_HIDDEN, hidden_label, "Ctrl+H", true, false };
        items[n++] = (ContextMenuItem){ 0, NULL, NULL, false, true };
        items[n++] = (ContextMenuItem){ CTX_PROPERTIES, "Eigenschaften...", "Ctrl+I", true, false };
    }

    context_menu_popup(app->ctx_menu, items, n, root_x, root_y,
                       on_context_menu_action, app);
}

/* Toolbar & sidebar callbacks */
static void on_back_clicked(WMWidget *w, void *data) { (void)w; action_back(data); }
static void on_fwd_clicked(WMWidget *w, void *data) { (void)w; action_forward(data); }
static void on_up_clicked(WMWidget *w, void *data) { (void)w; action_up(data); }
static void on_home_clicked(WMWidget *w, void *data) { (void)w; action_home(data); }
static void on_refresh_clicked(WMWidget *w, void *data) { (void)w; action_refresh(data); }
static void on_go_clicked(WMWidget *w, void *data) { (void)w; action_go_path_bar(data); }
static void on_hidden_toggled(WMWidget *w, void *data) { (void)w; action_toggle_hidden(data, false); }

static void on_place_selected(WMWidget *w, void *data) {
    (void)w;
    AppState *app = data;
    if (app->updating_ui) {
        return;
    }
    int row = WMGetListSelectedItemRow(app->places_list);
    if (row < 0 || row >= app->places.count) {
        return;
    }
    if (strcmp(app->places.entries[row].path, app->listing.path) != 0) {
        navigate_to(app, app->places.entries[row].path);
    }
}

static void layout_widgets(AppState *app, int win_w, int win_h) {
    if (win_w < MIN_WIN_W) {
        win_w = MIN_WIN_W;
    }
    if (win_h < MIN_WIN_H) {
        win_h = MIN_WIN_H;
    }

    int inner_w = win_w - 2 * PAD;

    /* Single sleek navigation toolbar */
    WMMoveWidget(app->nav_frame, PAD, PAD);
    WMResizeWidget(app->nav_frame, (unsigned int)inner_w, NAV_H);

    WMMoveWidget(app->back_btn, 6, 7);
    WMResizeWidget(app->back_btn, 30, 26);

    WMMoveWidget(app->fwd_btn, 40, 7);
    WMResizeWidget(app->fwd_btn, 30, 26);

    WMMoveWidget(app->up_btn, 74, 7);
    WMResizeWidget(app->up_btn, 48, 26);

    WMMoveWidget(app->home_btn, 126, 7);
    WMResizeWidget(app->home_btn, 52, 26);

    int chk_w = 88;
    int chk_x = inner_w - 6 - chk_w;
    int ref_w = 44;
    int ref_x = chk_x - 6 - ref_w;
    int go_w = 42;
    int go_x = ref_x - 4 - go_w;
    int path_x = 186;
    int path_w = go_x - 4 - path_x;
    if (path_w < 100) {
        path_w = 100;
    }

    WMMoveWidget(app->path_field, path_x, 8);
    WMResizeWidget(app->path_field, (unsigned int)path_w, 24);

    WMMoveWidget(app->go_btn, go_x, 7);
    WMResizeWidget(app->go_btn, (unsigned int)go_w, 26);

    WMMoveWidget(app->refresh_btn, ref_x, 7);
    WMResizeWidget(app->refresh_btn, (unsigned int)ref_w, 26);

    WMMoveWidget(app->hidden_chk, chk_x, 8);
    WMResizeWidget(app->hidden_chk, (unsigned int)chk_w, 24);

    /* Main content area */
    int main_y = PAD + NAV_H + PAD;
    int status_y = win_h - PAD - STATUS_H;
    int main_h = status_y - PAD - main_y;
    if (main_h < 140) {
        main_h = 140;
    }

    WMMoveWidget(app->places_label, PAD, main_y);
    WMResizeWidget(app->places_label, SIDEBAR_W, HDR_H);

    WMMoveWidget(app->places_list, PAD, main_y + HDR_H + 2);
    WMResizeWidget(app->places_list, SIDEBAR_W, (unsigned int)(main_h - HDR_H - 2));

    int right_x = PAD + SIDEBAR_W + PAD;
    int right_w = win_w - right_x - PAD;
    if (right_w < 240) {
        right_w = 240;
    }
    file_view_set_geometry(app->file_view, right_x, main_y, right_w, main_h);

    /* Status bar */
    WMMoveWidget(app->status_frame, PAD, status_y);
    WMResizeWidget(app->status_frame, (unsigned int)inner_w, STATUS_H);

    int clip_w = 240;
    int status_w = inner_w - 16 - clip_w - 8;
    if (status_w < 120) {
        status_w = 120;
    }
    WMMoveWidget(app->status_label, 8, 4);
    WMResizeWidget(app->status_label, (unsigned int)status_w, 18);

    WMMoveWidget(app->clip_label, inner_w - 8 - clip_w, 4);
    WMResizeWidget(app->clip_label, (unsigned int)clip_w, 18);
}

static void on_window_configure(XEvent *event, void *data) {
    AppState *app = data;
    if (!app || event->type != ConfigureNotify) {
        return;
    }
    if (event->xconfigure.window != WMWidgetXID(app->win)) {
        return;
    }
    int w = event->xconfigure.width;
    int h = event->xconfigure.height;
    if (w == app->last_w && h == app->last_h) {
        return;
    }
    app->last_w = w;
    app->last_h = h;
    context_menu_hide(app->ctx_menu);
    layout_widgets(app, w, h);
}

static void on_path_key_press(XEvent *event, void *data) {
    AppState *app = data;
    if (!app || event->type != KeyPress) {
        return;
    }
    KeySym ks = XLookupKeysym(&event->xkey, 0);
    unsigned int mod = event->xkey.state;

    if (ks == XK_Escape && context_menu_is_open(app->ctx_menu)) {
        context_menu_hide(app->ctx_menu);
    } else if (ks == XK_Return || ks == XK_KP_Enter) {
        action_go_path_bar(app);
    } else if ((mod & Mod1Mask) && ks == XK_Left) {
        action_back(app);
    } else if ((mod & Mod1Mask) && ks == XK_Right) {
        action_forward(app);
    } else if ((mod & Mod1Mask) && ks == XK_Up) {
        action_up(app);
    } else if ((mod & ControlMask) && (ks == XK_l || ks == XK_L)) {
        WMSetFocusToWidget(app->path_field);
    }
}

static void handle_key_event(XEvent *event, void *data) {
    AppState *app = data;
    if (!app || event->type != KeyPress) {
        return;
    }
    KeySym ks = XLookupKeysym(&event->xkey, 0);
    unsigned int mod = event->xkey.state;
    bool ctrl = ((mod & ControlMask) != 0);
    bool alt = ((mod & Mod1Mask) != 0);
    bool shift = ((mod & ShiftMask) != 0);

    if (ks == XK_Escape && context_menu_is_open(app->ctx_menu)) {
        context_menu_hide(app->ctx_menu);
    } else if (alt && ks == XK_Left) {
        action_back(app);
    } else if (alt && ks == XK_Right) {
        action_forward(app);
    } else if (alt && ks == XK_Up) {
        action_up(app);
    } else if (ctrl && shift && (ks == XK_n || ks == XK_N)) {
        action_mkdir(app);
    } else if (ctrl && (ks == XK_h || ks == XK_H)) {
        action_toggle_hidden(app, true);
    } else if (ctrl && (ks == XK_l || ks == XK_L)) {
        WMSetFocusToWidget(app->path_field);
    } else if (ctrl && (ks == XK_c || ks == XK_C)) {
        action_clipboard_set(app, CLIP_COPY);
    } else if (ctrl && (ks == XK_x || ks == XK_X)) {
        action_clipboard_set(app, CLIP_CUT);
    } else if (ctrl && (ks == XK_v || ks == XK_V)) {
        action_paste(app);
    } else if (ctrl && (ks == XK_r || ks == XK_R)) {
        action_refresh(app);
    } else if (ctrl && (ks == XK_i || ks == XK_I)) {
        show_info_dialog(app);
    } else if (ks == XK_F5) {
        action_refresh(app);
    } else if (ks == XK_F2) {
        action_rename(app);
    } else if (ks == XK_Delete) {
        action_delete(app);
    } else if (ks == XK_BackSpace) {
        action_up(app);
    } else if (ks == XK_Return || ks == XK_KP_Enter) {
        open_selected_entry(app);
    } else if (ks == XK_Up) {
        file_view_move_selection(app->file_view, -1);
    } else if (ks == XK_Down) {
        file_view_move_selection(app->file_view, 1);
    } else if (ks == XK_Page_Up) {
        int step = file_view_visible_rows(app->file_view);
        file_view_move_selection(app->file_view, -(step > 1 ? step - 1 : 1));
    } else if (ks == XK_Page_Down) {
        int step = file_view_visible_rows(app->file_view);
        file_view_move_selection(app->file_view, step > 1 ? step - 1 : 1);
    } else if (ks == XK_Home) {
        file_view_select_edge(app->file_view, false);
    } else if (ks == XK_End) {
        file_view_select_edge(app->file_view, true);
    }
}

static void cleanup_app(AppState *app) {
    if (app->ctx_menu) {
        context_menu_destroy(app->ctx_menu);
        app->ctx_menu = NULL;
    }
    close_info_dialog(app);
    if (app->file_view) {
        file_view_destroy(app->file_view);
        app->file_view = NULL;
    }
    dir_listing_free(&app->listing);
    history_free(&app->history);
    places_free(&app->places);
}

static void on_close_window(WMWidget *w, void *data) {
    (void)w;
    cleanup_app(data);
    exit(0);
}

static WMButton *make_cmd_btn(WMWidget *parent, const char *text, WMAction *action, void *data) {
    WMButton *btn = WMCreateCommandButton(parent);
    WMSetButtonText(btn, text);
    WMSetButtonAction(btn, action, data);
    return btn;
}

int main(int argc, char **argv) {
    WMInitializeApplication("WMFileBrowser", &argc, argv);

    Display *dpy = XOpenDisplay("");
    if (!dpy) {
        fprintf(stderr, "Konnte X-Display nicht öffnen.\n");
        return 1;
    }

    AppState app;
    memset(&app, 0, sizeof(app));
    app.selected_row = -1;
    app.show_hidden = false;
    app.sort_mode = SORT_NAME_ASC;
    dir_listing_init(&app.listing);
    history_init(&app.history);
    places_init(&app.places);

    app.scr = WMCreateScreen(dpy, DefaultScreen(dpy));
    app.ctx_menu = context_menu_create(app.scr);

    app.win = WMCreateWindow(app.scr, "mainWindow");
    WMSetWindowTitle(app.win, "wmfb");
    WMSetWindowMinSize(app.win, MIN_WIN_W, MIN_WIN_H);
    WMResizeWidget(app.win, INIT_WIN_W, INIT_WIN_H);
    WMSetWindowCloseAction(app.win, on_close_window, &app);

    /* Single sleek navigation toolbar */
    app.nav_frame = WMCreateFrame(app.win);
    WMSetFrameRelief(app.nav_frame, WRRaised);

    app.back_btn = make_cmd_btn(app.nav_frame, "<", on_back_clicked, &app);
    app.fwd_btn = make_cmd_btn(app.nav_frame, ">", on_fwd_clicked, &app);
    app.up_btn = make_cmd_btn(app.nav_frame, "Hoch", on_up_clicked, &app);
    app.home_btn = make_cmd_btn(app.nav_frame, "Home", on_home_clicked, &app);
    app.path_field = WMCreateTextField(app.nav_frame);
    app.go_btn = make_cmd_btn(app.nav_frame, "Los", on_go_clicked, &app);
    app.refresh_btn = make_cmd_btn(app.nav_frame, "Neu", on_refresh_clicked, &app);

    app.hidden_chk = WMCreateSwitchButton(app.nav_frame);
    WMSetButtonText(app.hidden_chk, "Versteckte");
    WMSetButtonSelected(app.hidden_chk, 0);
    WMSetButtonAction(app.hidden_chk, on_hidden_toggled, &app);

    /* Places sidebar */
    app.places_label = WMCreateLabel(app.win);
    WMSetLabelRelief(app.places_label, WRRaised);
    WMSetLabelText(app.places_label, " Orte");

    app.places_list = WMCreateList(app.win);
    WMSetListAllowEmptySelection(app.places_list, True);
    WMSetListAction(app.places_list, on_place_selected, &app);

    /* Multi-column file table view */
    app.file_view = file_view_create(app.scr, app.win);
    file_view_set_callbacks(app.file_view,
                            on_file_view_select,
                            on_file_view_open,
                            on_file_view_context,
                            on_file_view_sort,
                            handle_key_event,
                            &app);

    /* Status bar */
    app.status_frame = WMCreateFrame(app.win);
    WMSetFrameRelief(app.status_frame, WRSunken);

    app.status_label = WMCreateLabel(app.status_frame);
    WMSetLabelText(app.status_label, "Bereit.");

    app.clip_label = WMCreateLabel(app.status_frame);
    WMSetLabelTextAlignment(app.clip_label, WARight);
    WMSetLabelText(app.clip_label, "");

    app.last_w = INIT_WIN_W;
    app.last_h = INIT_WIN_H;
    layout_widgets(&app, INIT_WIN_W, INIT_WIN_H);

    WMRealizeWidget(app.win);
    WMMapSubwidgets(app.nav_frame);
    WMMapSubwidgets(app.status_frame);
    file_view_realize(app.file_view);
    WMMapSubwidgets(app.win);
    WMMapWidget(app.win);

    WMCreateEventHandler(WMWidgetView(app.win), StructureNotifyMask, on_window_configure, &app);
    WMCreateEventHandler(WMWidgetView(app.win), KeyPressMask, handle_key_event, &app);
    WMCreateEventHandler(WMWidgetView(app.places_list), KeyPressMask, handle_key_event, &app);
    WMCreateEventHandler(WMWidgetView(app.path_field), KeyPressMask, on_path_key_press, &app);

    populate_places_list(&app);

    const char *start_dir = (argc > 1 && argv[1] && argv[1][0] != '\0') ? argv[1] : fs_home_dir();
    if (!reload_directory(&app, start_dir, true, NULL, true)) {
        reload_directory(&app, fs_home_dir(), true, NULL, true);
    }

    WMSetFocusToWidget(file_view_widget(app.file_view));
    WMScreenMainLoop(app.scr);

    cleanup_app(&app);
    return 0;
}
