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

static struct {
    pl_mode_t mode;
    char song[PLAYLIST_PATH_MAX];   /* choose mode: song to add */
    pl_view_t view;
    uint32_t pl_index;      /* cursor in the playlists view */
    uint32_t pl_count;
    uint32_t track_index;   /* cursor in the tracks view */
} menu;

static void enter_state(void) {
    ctx.execute = pl_menu_main;
    ctx.status |= BIT(0);
}

void pl_menu_open(void) {
    menu.mode = MODE_BROWSE;
    menu.view = VIEW_PLAYLISTS;
    menu.pl_index = 0;
    enter_state();
}

void pl_menu_choose(const char *song_path) {
    strncpy(menu.song, song_path, sizeof(menu.song) - 1U);
    menu.song[sizeof(menu.song) - 1U] = '\0';
    menu.mode = MODE_CHOOSE;
    menu.view = VIEW_PLAYLISTS;
    menu.pl_index = 0;
    enter_state();
}

void pl_menu_return_to_track(uint32_t i) {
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

static void redraw(void) {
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
    if (menu.view == VIEW_PLAYLISTS) {
        menu.pl_index = list_view_up(menu.pl_index, playlists_rows());
    } else {
        menu.track_index = list_view_up(menu.track_index, playlist.count);
    }
    redraw();
}

static void on_down(void *args) {
    (void) args;
    if (menu.view == VIEW_PLAYLISTS) {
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

static void on_select(void *args) {
    (void) args;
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
        if (playlist_open(file) != PL_OK) {
            ui_message("Can't read playlist", NULL);
            delay(1500);
            redraw();
            return;
        }
        menu.view = VIEW_TRACKS;
        menu.track_index = 0;
        redraw();
    } else {
        if (playlist.count == 0) {
            return;
        }
        audio_playback_start_playlist(menu.track_index);
    }
}

static void on_back(void *args) {
    (void) args;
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
        /* RIGHT (playlist / track options) arrives in step 3. */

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
