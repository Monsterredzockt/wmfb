#define _XOPEN_SOURCE 700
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

#define PAD 8
#define NAV_H 38
#define ACTION_H 38
#define STATUS_H 26
#define SIDEBAR_W 180
#define HEADER_H 20
#define INIT_WIN_W 980
#define INIT_WIN_H 580
#define MIN_WIN_W 880
#define MIN_WIN_H 420

typedef enum {
    CLIP_NONE = 0,
    CLIP_COPY,
    CLIP_CUT
} ClipMode;

typedef struct {
    ClipMode mode;
    char path[PATH_MAX];
    char name[NAME_MAX + 1];
} ClipboardState;

typedef struct {
    WMScreen *scr;
    WMWindow *win;

    /* Navigation bar */
    WMFrame *nav_frame;
    WMButton *back_btn;
    WMButton *fwd_btn;
    WMButton *up_btn;
    WMButton *home_btn;
    WMButton *refresh_btn;
    WMTextField *path_field;
    WMButton *go_btn;

    /* Action & view bar */
    WMFrame *action_frame;
    WMButton *open_btn;
    WMButton *mkdir_btn;
    WMButton *rename_btn;
    WMButton *copy_btn;
    WMButton *cut_btn;
    WMButton *paste_btn;
    WMButton *delete_btn;
    WMButton *info_btn;
    WMButton *hidden_chk;
    WMPopUpButton *sort_popup;

    /* Main content area */
    WMLabel *places_label;
    WMList *places_list;
    WMLabel *header_label;
    WMList *file_list;

    /* Status bar */
    WMFrame *status_frame;
    WMLabel *status_label;
    WMLabel *clip_label;

    /* Properties dialog */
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

static void update_button_states(AppState *app) {
    WMSetButtonEnabled(app->back_btn, history_can_back(&app->history));
    WMSetButtonEnabled(app->fwd_btn, history_can_forward(&app->history));
    WMSetButtonEnabled(app->up_btn, strcmp(app->listing.path, "/") != 0);

    const FileEntry *e = get_selected_entry(app);
    bool has_entry = (e != NULL);
    bool has_real_entry = (e != NULL && !e->is_parent);

    WMSetButtonEnabled(app->open_btn, has_entry);
    WMSetButtonEnabled(app->rename_btn, has_real_entry);
    WMSetButtonEnabled(app->copy_btn, has_real_entry);
    WMSetButtonEnabled(app->cut_btn, has_real_entry);
    WMSetButtonEnabled(app->delete_btn, has_real_entry);
    WMSetButtonEnabled(app->info_btn, has_entry);
    WMSetButtonEnabled(app->paste_btn, app->clip.mode != CLIP_NONE);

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
                             const char *select_name) {
    DirListing next;
    dir_listing_init(&next);

    int err = fs_read_dir(path, app->show_hidden, app->sort_mode, &next);
    if (err != 0) {
        show_errno_alert(app, "Verzeichnis öffnen", path, err);
        dir_listing_free(&next);
        /* Restore path bar to current valid directory. */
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

    app->updating_ui = true;
    WMClearList(app->file_list);

    int sel_row = -1;
    char row_buf[PATH_MAX + 256];
    for (int i = 0; i < app->listing.count; i++) {
        fs_format_entry_row(&app->listing.entries[i], row_buf, sizeof(row_buf));
        WMAddListItem(app->file_list, row_buf);
        if (select_name && strcmp(app->listing.entries[i].name, select_name) == 0) {
            sel_row = i;
        }
    }

    if (sel_row >= 0) {
        WMSelectListItem(app->file_list, sel_row);
        app->selected_row = sel_row;
    } else {
        WMUnselectAllListItems(app->file_list);
        app->selected_row = -1;
    }
    app->updating_ui = false;

    WMSetTextFieldText(app->path_field, app->listing.path);
    update_window_title(app);
    sync_places_selection(app);
    update_button_states(app);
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
    reload_directory(app, resolved, true, NULL);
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
    AppState *app = data;
    close_info_dialog(app);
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
        reload_directory(app, e->full_path, true, NULL);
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
        reload_directory(app, copy, false, NULL);
    }
}

static void action_forward(AppState *app) {
    const char *next = history_forward(&app->history);
    if (next) {
        char copy[PATH_MAX];
        snprintf(copy, sizeof(copy), "%s", next);
        reload_directory(app, copy, false, NULL);
    }
}

static void action_up(AppState *app) {
    if (strcmp(app->listing.path, "/") == 0) {
        return;
    }
    char parent[PATH_MAX];
    if (fs_parent_path(app->listing.path, parent, sizeof(parent)) == 0) {
        reload_directory(app, parent, true, NULL);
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
    if (reload_directory(app, app->listing.path, false, prev_name[0] ? prev_name : NULL)) {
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

    reload_directory(app, app->listing.path, false, name);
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

    reload_directory(app, app->listing.path, false, new_name);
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
    update_button_states(app);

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
            update_button_states(app);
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

    reload_directory(app, app->listing.path, false, pasted_name);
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

    reload_directory(app, app->listing.path, false, NULL);
    char msg[NAME_MAX + 64];
    snprintf(msg, sizeof(msg), "Gelöscht: „%s“.", target_name);
    set_status(app, msg);
}

static void action_toggle_hidden(AppState *app, bool from_key) {
    if (from_key) {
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
    reload_directory(app, app->listing.path, false, prev_name[0] ? prev_name : NULL);
}

/* Widget callbacks */
static void on_back_clicked(WMWidget *w, void *data) { (void)w; action_back(data); }
static void on_fwd_clicked(WMWidget *w, void *data) { (void)w; action_forward(data); }
static void on_up_clicked(WMWidget *w, void *data) { (void)w; action_up(data); }
static void on_home_clicked(WMWidget *w, void *data) { (void)w; action_home(data); }
static void on_refresh_clicked(WMWidget *w, void *data) { (void)w; action_refresh(data); }
static void on_go_clicked(WMWidget *w, void *data) { (void)w; action_go_path_bar(data); }
static void on_open_clicked(WMWidget *w, void *data) { (void)w; open_selected_entry(data); }
static void on_mkdir_clicked(WMWidget *w, void *data) { (void)w; action_mkdir(data); }
static void on_rename_clicked(WMWidget *w, void *data) { (void)w; action_rename(data); }
static void on_copy_clicked(WMWidget *w, void *data) { (void)w; action_clipboard_set(data, CLIP_COPY); }
static void on_cut_clicked(WMWidget *w, void *data) { (void)w; action_clipboard_set(data, CLIP_CUT); }
static void on_paste_clicked(WMWidget *w, void *data) { (void)w; action_paste(data); }
static void on_delete_clicked(WMWidget *w, void *data) { (void)w; action_delete(data); }
static void on_info_clicked(WMWidget *w, void *data) { (void)w; show_info_dialog(data); }
static void on_hidden_toggled(WMWidget *w, void *data) { (void)w; action_toggle_hidden(data, false); }

static void on_sort_changed(WMWidget *w, void *data) {
    (void)w;
    AppState *app = data;
    int idx = WMGetPopUpButtonSelectedItem(app->sort_popup);
    if (idx < 0 || idx > (int)SORT_TYPE_ASC) {
        return;
    }
    app->sort_mode = (SortMode)idx;
    const FileEntry *e = get_selected_entry(app);
    char prev_name[NAME_MAX + 1] = {0};
    if (e) {
        snprintf(prev_name, sizeof(prev_name), "%s", e->name);
    }
    reload_directory(app, app->listing.path, false, prev_name[0] ? prev_name : NULL);
}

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

static void on_file_selected(WMWidget *w, void *data) {
    (void)w;
    AppState *app = data;
    if (app->updating_ui) {
        return;
    }
    app->selected_row = WMGetListSelectedItemRow(app->file_list);
    update_button_states(app);
    update_status_summary(app);
}

static void on_file_double_clicked(WMWidget *w, void *data) {
    (void)w;
    AppState *app = data;
    app->selected_row = WMGetListSelectedItemRow(app->file_list);
    open_selected_entry(app);
}

static void layout_widgets(AppState *app, int win_w, int win_h) {
    if (win_w < MIN_WIN_W) {
        win_w = MIN_WIN_W;
    }
    if (win_h < MIN_WIN_H) {
        win_h = MIN_WIN_H;
    }

    int inner_w = win_w - 2 * PAD;

    /* Row 1: Navigation toolbar */
    WMMoveWidget(app->nav_frame, PAD, PAD);
    WMResizeWidget(app->nav_frame, (unsigned int)inner_w, NAV_H);

    WMMoveWidget(app->back_btn, 6, 6);
    WMResizeWidget(app->back_btn, 32, 26);

    WMMoveWidget(app->fwd_btn, 42, 6);
    WMResizeWidget(app->fwd_btn, 32, 26);

    WMMoveWidget(app->up_btn, 78, 6);
    WMResizeWidget(app->up_btn, 50, 26);

    WMMoveWidget(app->home_btn, 132, 6);
    WMResizeWidget(app->home_btn, 54, 26);

    WMMoveWidget(app->refresh_btn, 190, 6);
    WMResizeWidget(app->refresh_btn, 46, 26);

    int go_x = inner_w - 6 - 44;
    int path_x = 242;
    int path_w = go_x - 6 - path_x;
    if (path_w < 80) {
        path_w = 80;
    }
    WMMoveWidget(app->path_field, path_x, 7);
    WMResizeWidget(app->path_field, (unsigned int)path_w, 24);

    WMMoveWidget(app->go_btn, go_x, 6);
    WMResizeWidget(app->go_btn, 44, 26);

    /* Row 2: Action & View bar */
    int action_y = PAD + NAV_H + 6;
    WMMoveWidget(app->action_frame, PAD, action_y);
    WMResizeWidget(app->action_frame, (unsigned int)inner_w, ACTION_H);

    WMMoveWidget(app->open_btn, 6, 6);
    WMResizeWidget(app->open_btn, 58, 26);

    WMMoveWidget(app->mkdir_btn, 68, 6);
    WMResizeWidget(app->mkdir_btn, 98, 26);

    WMMoveWidget(app->rename_btn, 170, 6);
    WMResizeWidget(app->rename_btn, 96, 26);

    WMMoveWidget(app->copy_btn, 270, 6);
    WMResizeWidget(app->copy_btn, 68, 26);

    WMMoveWidget(app->cut_btn, 342, 6);
    WMResizeWidget(app->cut_btn, 96, 26);

    WMMoveWidget(app->paste_btn, 442, 6);
    WMResizeWidget(app->paste_btn, 68, 26);

    WMMoveWidget(app->delete_btn, 514, 6);
    WMResizeWidget(app->delete_btn, 64, 26);

    WMMoveWidget(app->info_btn, 582, 6);
    WMResizeWidget(app->info_btn, 44, 26);

    int sort_w = 112;
    int sort_x = inner_w - 6 - sort_w;
    int chk_w = 92;
    int chk_x = sort_x - 8 - chk_w;
    WMMoveWidget(app->hidden_chk, chk_x, 7);
    WMResizeWidget(app->hidden_chk, (unsigned int)chk_w, 24);

    WMMoveWidget(app->sort_popup, sort_x, 6);
    WMResizeWidget(app->sort_popup, (unsigned int)sort_w, 26);

    /* Main content area */
    int main_y = action_y + ACTION_H + 8;
    int status_y = win_h - PAD - STATUS_H;
    int main_h = status_y - PAD - main_y;
    if (main_h < 120) {
        main_h = 120;
    }

    WMMoveWidget(app->places_label, PAD, main_y);
    WMResizeWidget(app->places_label, SIDEBAR_W, HEADER_H);

    WMMoveWidget(app->places_list, PAD, main_y + HEADER_H + 2);
    WMResizeWidget(app->places_list, SIDEBAR_W, (unsigned int)(main_h - HEADER_H - 2));

    int right_x = PAD + SIDEBAR_W + PAD;
    int right_w = win_w - right_x - PAD;
    if (right_w < 200) {
        right_w = 200;
    }

    WMMoveWidget(app->header_label, right_x, main_y);
    WMResizeWidget(app->header_label, (unsigned int)right_w, HEADER_H);

    WMMoveWidget(app->file_list, right_x, main_y + HEADER_H + 2);
    WMResizeWidget(app->file_list, (unsigned int)right_w, (unsigned int)(main_h - HEADER_H - 2));

    /* Bottom status bar */
    WMMoveWidget(app->status_frame, PAD, status_y);
    WMResizeWidget(app->status_frame, (unsigned int)inner_w, STATUS_H);

    int clip_w = 260;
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
    layout_widgets(app, w, h);
}

static void on_path_key_press(XEvent *event, void *data) {
    AppState *app = data;
    if (!app || event->type != KeyPress) {
        return;
    }
    KeySym ks = XLookupKeysym(&event->xkey, 0);
    unsigned int mod = event->xkey.state;

    if (ks == XK_Return || ks == XK_KP_Enter) {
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

static void on_key_press(XEvent *event, void *data) {
    AppState *app = data;
    if (!app || event->type != KeyPress) {
        return;
    }
    KeySym ks = XLookupKeysym(&event->xkey, 0);
    unsigned int mod = event->xkey.state;
    bool ctrl = ((mod & ControlMask) != 0);
    bool alt = ((mod & Mod1Mask) != 0);
    bool shift = ((mod & ShiftMask) != 0);

    if (alt && ks == XK_Left) {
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
    }
}

static void cleanup_app(AppState *app) {
    close_info_dialog(app);
    dir_listing_free(&app->listing);
    history_free(&app->history);
    places_free(&app->places);
}

static void on_close_window(WMWidget *w, void *data) {
    (void)w;
    AppState *app = data;
    cleanup_app(app);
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

    app.win = WMCreateWindow(app.scr, "mainWindow");
    WMSetWindowTitle(app.win, "wmfb");
    WMSetWindowMinSize(app.win, MIN_WIN_W, MIN_WIN_H);
    WMResizeWidget(app.win, INIT_WIN_W, INIT_WIN_H);
    WMSetWindowCloseAction(app.win, on_close_window, &app);

    /* Row 1: Navigation frame */
    app.nav_frame = WMCreateFrame(app.win);
    WMSetFrameRelief(app.nav_frame, WRRaised);

    app.back_btn = make_cmd_btn(app.nav_frame, "<", on_back_clicked, &app);
    app.fwd_btn = make_cmd_btn(app.nav_frame, ">", on_fwd_clicked, &app);
    app.up_btn = make_cmd_btn(app.nav_frame, "Hoch", on_up_clicked, &app);
    app.home_btn = make_cmd_btn(app.nav_frame, "Home", on_home_clicked, &app);
    app.refresh_btn = make_cmd_btn(app.nav_frame, "Neu", on_refresh_clicked, &app);

    app.path_field = WMCreateTextField(app.nav_frame);
    app.go_btn = make_cmd_btn(app.nav_frame, "Los", on_go_clicked, &app);

    /* Row 2: Action & View frame */
    app.action_frame = WMCreateFrame(app.win);
    WMSetFrameRelief(app.action_frame, WRGroove);

    app.open_btn = make_cmd_btn(app.action_frame, "Öffnen", on_open_clicked, &app);
    app.mkdir_btn = make_cmd_btn(app.action_frame, "Neuer Ordner", on_mkdir_clicked, &app);
    app.rename_btn = make_cmd_btn(app.action_frame, "Umbenennen", on_rename_clicked, &app);
    app.copy_btn = make_cmd_btn(app.action_frame, "Kopieren", on_copy_clicked, &app);
    app.cut_btn = make_cmd_btn(app.action_frame, "Ausschneiden", on_cut_clicked, &app);
    app.paste_btn = make_cmd_btn(app.action_frame, "Einfügen", on_paste_clicked, &app);
    app.delete_btn = make_cmd_btn(app.action_frame, "Löschen", on_delete_clicked, &app);
    app.info_btn = make_cmd_btn(app.action_frame, "Info", on_info_clicked, &app);

    app.hidden_chk = WMCreateSwitchButton(app.action_frame);
    WMSetButtonText(app.hidden_chk, "Versteckte");
    WMSetButtonSelected(app.hidden_chk, 0);
    WMSetButtonAction(app.hidden_chk, on_hidden_toggled, &app);

    app.sort_popup = WMCreatePopUpButton(app.action_frame);
    WMAddPopUpButtonItem(app.sort_popup, "Name A-Z");
    WMAddPopUpButtonItem(app.sort_popup, "Name Z-A");
    WMAddPopUpButtonItem(app.sort_popup, "Größe groß");
    WMAddPopUpButtonItem(app.sort_popup, "Größe klein");
    WMAddPopUpButtonItem(app.sort_popup, "Neueste");
    WMAddPopUpButtonItem(app.sort_popup, "Typ A-Z");
    WMSetPopUpButtonSelectedItem(app.sort_popup, (int)SORT_NAME_ASC);
    WMSetPopUpButtonAction(app.sort_popup, on_sort_changed, &app);

    /* Main content area */
    app.places_label = WMCreateLabel(app.win);
    WMSetLabelRelief(app.places_label, WRSunken);
    WMSetLabelText(app.places_label, " Orte");

    app.places_list = WMCreateList(app.win);
    WMSetListAllowEmptySelection(app.places_list, True);
    WMSetListAction(app.places_list, on_place_selected, &app);

    app.header_label = WMCreateLabel(app.win);
    WMSetLabelRelief(app.header_label, WRSunken);
    WMSetLabelText(app.header_label, " Typ / Name   |   Größe   |   Geändert   |   Rechte");

    app.file_list = WMCreateList(app.win);
    WMSetListAllowEmptySelection(app.file_list, True);
    WMSetListAction(app.file_list, on_file_selected, &app);
    WMSetListDoubleAction(app.file_list, on_file_double_clicked, &app);

    /* Status bar */
    app.status_frame = WMCreateFrame(app.win);
    WMSetFrameRelief(app.status_frame, WRSunken);

    app.status_label = WMCreateLabel(app.status_frame);
    WMSetLabelText(app.status_label, "Bereit.");

    app.clip_label = WMCreateLabel(app.status_frame);
    WMSetLabelText(app.clip_label, "");

    /* Initial geometry before mapping */
    app.last_w = INIT_WIN_W;
    app.last_h = INIT_WIN_H;
    layout_widgets(&app, INIT_WIN_W, INIT_WIN_H);

    WMRealizeWidget(app.win);
    WMMapSubwidgets(app.nav_frame);
    WMMapSubwidgets(app.action_frame);
    WMMapSubwidgets(app.status_frame);
    WMMapSubwidgets(app.win);
    WMMapWidget(app.win);

    /* Events for window resize and keyboard shortcuts */
    WMCreateEventHandler(WMWidgetView(app.win), StructureNotifyMask, on_window_configure, &app);
    WMCreateEventHandler(WMWidgetView(app.win), KeyPressMask, on_key_press, &app);
    WMCreateEventHandler(WMWidgetView(app.file_list), KeyPressMask, on_key_press, &app);
    WMCreateEventHandler(WMWidgetView(app.places_list), KeyPressMask, on_key_press, &app);
    WMCreateEventHandler(WMWidgetView(app.path_field), KeyPressMask, on_path_key_press, &app);

    populate_places_list(&app);

    const char *start_dir = (argc > 1 && argv[1] && argv[1][0] != '\0') ? argv[1] : fs_home_dir();
    if (!reload_directory(&app, start_dir, true, NULL)) {
        reload_directory(&app, fs_home_dir(), true, NULL);
    }

    WMSetFocusToWidget(app.file_list);
    WMScreenMainLoop(app.scr);

    cleanup_app(&app);
    return 0;
}
