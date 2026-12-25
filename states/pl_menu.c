#include "pl_menu.h"
#include "playlist.h"
#include "list_view.h"
#include "ff_nav.h"
#include "audio_playback.h"
#include "gbl_ctx.h"
#include "user_input/buttons.h"
#include "peripherals/systick.h"

#include <stdio.h>
#include <string.h>

#define BIT(x) (1U << (x))

#define MSG_MS  (1200U)

typedef enum { VIEW_PLAYLISTS = 0, VIEW_TRACKS } pl_view_t;
typedef enum { MODE_BROWSE = 0, MODE_CHOOSE } pl_mode_t;

/* RIGHT opens an options pop-up for the highlighted playlist or track;
    destructive options go through a No/Yes confirmation first. */
typedef enum { POP_NONE = 0, POP_OPTIONS, POP_CONFIRM } pl_popup_t;

/* What a confirmation is about. */
typedef enum { CONF_DELETE_PL = 0, CONF_REMOVE_TRACK, CONF_PRUNE } pl_confirm_t;

/* Where to go once a playlist is opened (after the missing-track check). */
typedef enum { AFTER_TRACKS = 0, AFTER_PLAY } pl_after_t;

enum { PL_OPT_PLAY = 0, PL_OPT_DELETE, PL_OPT_COUNT };
static const char *const pl_opts[PL_OPT_COUNT] = { "Play", "Delete playlist" };

enum { TR_OPT_REMOVE = 0, TR_OPT_UP, TR_OPT_DOWN, TR_OPT_COUNT };
static const char *const tr_opts[TR_OPT_COUNT] = { "Remove", "Move up",
    "Move down" };

static struct {
    pl_mode_t mode;
    char song[PLAYLIST_PATH_MAX];   /* choose mode: song to add */
    pl_view_t view;
    uint32_t pl_index;      /* cursor in the playlists view */
    uint32_t pl_count;
    uint32_t track_index;   /* cursor in the tracks view */
    pl_popup_t popup;
    uint32_t pop_index;     /* cursor in the options pop-up */
    uint8_t confirm_yes;    /* confirmation cursor: 0 = No (default) */
    pl_confirm_t confirm;   /* what the confirmation is for */
    pl_after_t after;       /* CONF_PRUNE: destination once answered */
    char target[PLAYLIST_NAME_MAX];     /* playlist the options are for */
    char subject[PLAYLIST_NAME_MAX];    /* name shown in pop-up titles */
} menu;

static void enter_state(void) {
    ctx.execute = pl_menu_main;
    ctx.status |= BIT(0);
}

void pl_menu_open(void) {
    menu.popup = POP_NONE;
    menu.mode = MODE_BROWSE;
    menu.view = VIEW_PLAYLISTS;
    menu.pl_index = 0;
    enter_state();
}

void pl_menu_choose(const char *song_path) {
    strncpy(menu.song, song_path, sizeof(menu.song) - 1U);
    menu.song[sizeof(menu.song) - 1U] = '\0';
    menu.popup = POP_NONE;
    menu.mode = MODE_CHOOSE;
    menu.view = VIEW_PLAYLISTS;
    menu.pl_index = 0;
    enter_state();
}

void pl_menu_return_to_track(uint32_t i) {
    menu.popup = POP_NONE;
    menu.mode = MODE_BROWSE;
    menu.view = VIEW_TRACKS;
    menu.track_index = i;
    enter_state();
}

/* --- drawing --- */

/* Rows in the playlists view: choose mode adds "New playlist" at the end. */
static uint32_t playlists_rows(void) {
    return menu.pl_count + (menu.mode == MODE_CHOOSE ? 1U : 0U);
}

static void playlist_label(uint32_t i, char *out, size_t len) {
    char file[PLAYLIST_NAME_MAX];
    if (i == menu.pl_count) {
        strncpy(out, "New playlist", len);
        return;
    }
    if (pl_dir_name(i, file, sizeof(file)) == PL_OK) {
        pl_display_name(file, out, len);
    } else {
        strncpy(out, "?", len);
    }
}

static void track_label(uint32_t i, char *out, size_t len) {
    char path[PLAYLIST_PATH_MAX];
    if (playlist_path(i, path, sizeof(path)) == PL_OK) {
        strncpy(out, pl_basename(path), len - 1U);
        out[len - 1U] = '\0';
    } else {
        strncpy(out, "?", len);
    }
}

static uint32_t opt_count(void) {
    return (menu.view == VIEW_PLAYLISTS) ? PL_OPT_COUNT : TR_OPT_COUNT;
}

static void opt_label(uint32_t i, char *out, size_t len) {
    const char *s = (menu.view == VIEW_PLAYLISTS) ? pl_opts[i] : tr_opts[i];
    strncpy(out, s, len - 1U);
    out[len - 1U] = '\0';
}

static void redraw(void) {
    if (menu.popup == POP_OPTIONS) {
        list_view_draw(menu.subject, NULL, opt_count(), menu.pop_index,
            opt_label, "");
        return;
    }
    if (menu.popup == POP_CONFIRM) {
        static const char *const question[] = {
            [CONF_DELETE_PL] = "Delete playlist?",
            [CONF_REMOVE_TRACK] = "Remove from playlist?",
            [CONF_PRUNE] = "Remove missing?",
        };
        ui_confirm(question[menu.confirm], menu.subject, menu.confirm_yes);
        return;
    }
    if (menu.view == VIEW_PLAYLISTS) {
        list_view_draw(menu.mode == MODE_CHOOSE ? "ADD TO PLAYLIST"
                                                : "PLAYLISTS",
            NULL, playlists_rows(), menu.pl_index, playlist_label,
            "No playlists");
    } else {
        char title[PLAYLIST_NAME_MAX];
        char count[12];
        pl_display_name(playlist.file, title, sizeof(title));
        snprintf(count, sizeof(count), "%lu", (unsigned long) playlist.count);
        list_view_draw(title, count, playlist.count, menu.track_index,
            track_label, "Empty playlist");
    }
}

/* --- button handlers --- */

static void on_up(void *args) {
    (void) args;
    if (menu.popup == POP_OPTIONS) {
        menu.pop_index = list_view_up(menu.pop_index, opt_count());
    } else if (menu.popup == POP_CONFIRM) {
        menu.confirm_yes = !menu.confirm_yes;
    } else if (menu.view == VIEW_PLAYLISTS) {
        menu.pl_index = list_view_up(menu.pl_index, playlists_rows());
    } else {
        menu.track_index = list_view_up(menu.track_index, playlist.count);
    }
    redraw();
}

static void on_down(void *args) {
    (void) args;
    if (menu.popup == POP_OPTIONS) {
        menu.pop_index = list_view_down(menu.pop_index, opt_count());
    } else if (menu.popup == POP_CONFIRM) {
        menu.confirm_yes = !menu.confirm_yes;
    } else if (menu.view == VIEW_PLAYLISTS) {
        menu.pl_index = list_view_down(menu.pl_index, playlists_rows());
    } else {
        menu.track_index = list_view_down(menu.track_index, playlist.count);
    }
    redraw();
}

static void back_to_browser(void) {
    ctx.execute = ff_nav_main;
    ctx.status |= BIT(0);
}

/* Show a message for a moment, then return to the browser. */
static void finish_choose(const char *l1, const char *l2) {
    ui_message(l1, l2);
    delay(MSG_MS);
    back_to_browser();
}

/* Choose mode: add menu.song to the highlighted playlist (or a new one).
    Audio is stopped in this state, so SD write stalls are harmless. */
static void choose_select(void) {
    char file[PLAYLIST_NAME_MAX];
    char shown[PLAYLIST_NAME_MAX];

    if (menu.pl_index == menu.pl_count) {
        /* "New playlist": create Playlist N, then add the song to it. */
        if (playlist_create_next(file, sizeof(file)) != PL_OK) {
            finish_choose("SD write failed", NULL);
            return;
        }
        if (playlist_append(file, menu.song) != PL_OK) {
            playlist_delete(file);  /* don't leave an empty one behind */
            finish_choose("SD write failed", NULL);
            return;
        }
        pl_display_name(file, shown, sizeof(shown));
        finish_choose("Added to", shown);
        return;
    }

    if (pl_dir_name(menu.pl_index, file, sizeof(file)) != PL_OK ||
        playlist_open(file) != PL_OK) {
        finish_choose("Can't read playlist", NULL);
        return;
    }
    pl_display_name(file, shown, sizeof(shown));
    if (playlist.count + playlist.skipped >= PLAYLIST_MAX_ENTRIES) {
        finish_choose("Playlist full", shown);
        return;
    }
    int found = playlist_contains(menu.song);
    if (found < 0) {
        finish_choose("Can't read playlist", NULL);
    } else if (found) {
        finish_choose("Already in", shown);
    } else if (playlist_append(file, menu.song) != PL_OK) {
        finish_choose("SD write failed", NULL);
    } else {
        finish_choose("Added to", shown);
    }
}

/* ---------------------------------------------------------------------- */
/* options pop-ups (step 3)                                                */
/* ---------------------------------------------------------------------- */

static void close_popup(void) {
    menu.popup = POP_NONE;
    redraw();
}

static void show_error(const char *l1) {
    ui_message(l1, NULL);
    delay(MSG_MS);
}

/* After a failed rewrite the index may be stale: re-read the file, or fall
    back to the playlists view if it can't be read. 0 if still readable. */
static int after_failed_edit(void) {
    char file[PLAYLIST_NAME_MAX];
    show_error("SD write failed");
    strcpy(file, playlist.file);
    if (playlist_open(file) != PL_OK) {
        menu.view = VIEW_PLAYLISTS;
        menu.pl_count = pl_dir_count();
        if (menu.pl_index >= menu.pl_count) {
            menu.pl_index = 0;
        }
        return -1;
    }
    return 0;
}

static void open_options(void) {
    if (menu.mode == MODE_CHOOSE) {
        return;
    }
    if (menu.view == VIEW_PLAYLISTS) {
        if (menu.pl_count == 0 ||
            pl_dir_name(menu.pl_index, menu.target, sizeof(menu.target)) != PL_OK) {
            return;
        }
        pl_display_name(menu.target, menu.subject, sizeof(menu.subject));
    } else {
        char path[PLAYLIST_PATH_MAX];
        if (playlist.count == 0 ||
            playlist_path(menu.track_index, path, sizeof(path)) != PL_OK) {
            return;
        }
        strncpy(menu.subject, pl_basename(path), sizeof(menu.subject) - 1U);
        menu.subject[sizeof(menu.subject) - 1U] = '\0';
    }
    menu.popup = POP_OPTIONS;
    menu.pop_index = 0;
    redraw();
}

static void do_move(int dir) {
    uint32_t i = menu.track_index;
    if ((dir < 0 && i == 0) || (dir > 0 && i + 1U >= playlist.count)) {
        close_popup();      /* already at the edge */
        return;
    }
    ui_message("Saving...", NULL);
    if (playlist_move(i, dir) == PL_OK) {
        menu.track_index = (dir < 0) ? i - 1U : i + 1U;   /* follow it */
    } else {
        (void) after_failed_edit();
    }
    close_popup();
}

static void do_remove(void) {
    ui_message("Saving...", NULL);
    if (playlist_remove(menu.track_index) == PL_OK) {
        if (menu.track_index >= playlist.count && menu.track_index > 0) {
            menu.track_index = playlist.count - 1U;
        }
        if (playlist.count == 0) {
            menu.track_index = 0;
        }
    } else {
        (void) after_failed_edit();
    }
    close_popup();
}

static void do_delete_playlist(void) {
    if (playlist_delete(menu.target) != PL_OK) {
        show_error("SD write failed");
    }
    menu.pl_count = pl_dir_count();
    if (menu.pl_index >= menu.pl_count) {
        menu.pl_index = menu.pl_count ? menu.pl_count - 1U : 0U;
    }
    close_popup();
}

static void ask(pl_confirm_t what) {
    menu.popup = POP_CONFIRM;
    menu.confirm = what;
    menu.confirm_yes = 0;   /* No first */
    redraw();
}

/* Second half of opening a playlist: show its tracks or start playing. */
static void proceed_after_open(void) {
    menu.popup = POP_NONE;
    if (menu.after == AFTER_PLAY) {
        if (playlist.count == 0) {
            show_error("Empty playlist");
            redraw();
        } else {
            audio_playback_start_playlist(0);
        }
        return;
    }
    menu.view = VIEW_TRACKS;
    menu.track_index = 0;
    redraw();
}

/* Open a playlist, checking that its tracks still exist on the card. If
    some don't (e.g. the songs were moved), ask before removing those lines;
    with No they stay and are skipped during playback. Audio is stopped in
    this state, so the check and any rewrite can't cause dropouts. */
static void open_playlist(const char *file, pl_after_t after) {
    uint32_t n = 0;

    menu.after = after;
    if (playlist_open(file) != PL_OK) {
        show_error("Can't read playlist");
        close_popup();
        return;
    }
    if (playlist.count > 20U) {
        ui_message("Checking tracks...", NULL);
    }
    /* A read error during the check marks nothing: just carry on. */
    if (playlist_find_missing(&n) == PL_OK && n > 0) {
        snprintf(menu.subject, sizeof(menu.subject), "%lu %s not found",
            (unsigned long) n, n == 1U ? "track" : "tracks");
        ask(CONF_PRUNE);
        return;
    }
    proceed_after_open();
}

static void do_prune(void) {
    char msg[24];
    uint32_t before = playlist.count;

    ui_message("Saving...", NULL);
    if (playlist_remove_missing() != PL_OK) {
        if (after_failed_edit() != 0) {
            close_popup();      /* playlist unreadable: stay in the list */
            return;
        }
        /* still readable: open it as is, missing tracks get skipped */
    } else {
        snprintf(msg, sizeof(msg), "Removed %lu",
            (unsigned long) (before - playlist.count));
        ui_message(msg, NULL);
        delay(MSG_MS);
    }
    proceed_after_open();
}

static void options_select(void) {
    if (menu.view == VIEW_PLAYLISTS) {
        if (menu.pop_index == PL_OPT_PLAY) {
            open_playlist(menu.target, AFTER_PLAY);
            return;
        }
        ask(CONF_DELETE_PL);            /* PL_OPT_DELETE */
        return;
    }
    switch (menu.pop_index) {
    case TR_OPT_REMOVE:
        ask(CONF_REMOVE_TRACK);
        break;
    case TR_OPT_UP:   do_move(-1); break;
    case TR_OPT_DOWN: do_move(+1); break;
    default: close_popup(); break;
    }
}

static void confirm_select(void) {
    if (menu.confirm == CONF_PRUNE) {
        if (menu.confirm_yes) {
            do_prune();
        } else {
            proceed_after_open();   /* keep them; skipped when played */
        }
    } else if (!menu.confirm_yes) {
        close_popup();
    } else if (menu.confirm == CONF_DELETE_PL) {
        do_delete_playlist();
    } else {
        do_remove();
    }
}

static void on_right(void *args) {
    (void) args;
    if (menu.popup == POP_NONE) {
        open_options();
    }
}

static void on_select(void *args) {
    (void) args;
    if (menu.popup == POP_OPTIONS) {
        options_select();
        return;
    }
    if (menu.popup == POP_CONFIRM) {
        confirm_select();
        return;
    }
    if (menu.view == VIEW_PLAYLISTS && menu.mode == MODE_CHOOSE) {
        choose_select();
        return;
    }
    if (menu.view == VIEW_PLAYLISTS) {
        char file[PLAYLIST_NAME_MAX];
        if (menu.pl_count == 0 ||
            pl_dir_name(menu.pl_index, file, sizeof(file)) != PL_OK) {
            return;
        }
        open_playlist(file, AFTER_TRACKS);
    } else {
        if (playlist.count == 0) {
            return;
        }
        audio_playback_start_playlist(menu.track_index);
    }
}

static void on_back(void *args) {
    (void) args;
    if (menu.popup == POP_CONFIRM && menu.confirm == CONF_PRUNE) {
        proceed_after_open();   /* Cancel means No: keep, then open */
        return;
    }
    if (menu.popup != POP_NONE) {
        close_popup();      /* Cancel in a confirmation means No */
        return;
    }
    if (menu.view == VIEW_TRACKS) {
        menu.view = VIEW_PLAYLISTS;
        redraw();
    } else {
        back_to_browser();
    }
}

void pl_menu_main(void *args) {
    (void) args;
    if (ctx.status & BIT(0)) {
        buttons_clear_handlers();
        button_arr[UP].release = on_up;
        button_arr[DOWN].release = on_down;
        button_arr[SELECT].release = on_select;
        button_arr[CANCEL].release = on_back;
        button_arr[LEFT].release = on_back;
        button_arr[RIGHT].release = on_right;

        /* The card may have been swapped since boot: make sure the
            playlist folder exists before listing or adding to it. */
        if (pl_dir_ensure() != PL_OK) {
            printf("couldn't create %s\r\n", PLAYLIST_DIR);
        }
        menu.pl_count = pl_dir_count();
        if (menu.pl_index >= playlists_rows()) {
            menu.pl_index = 0;
        }
        if (menu.view == VIEW_TRACKS && menu.track_index >= playlist.count) {
            menu.track_index = 0;
        }
        redraw();
        ctx.status &= (uint8_t) ~BIT(0);
    }
    buttons_listen();
}
