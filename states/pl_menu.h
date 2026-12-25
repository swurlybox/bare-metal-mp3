/* Playlist menu state: the list of playlists, and the track list inside one.

    Choose mode (from "Add to playlist" in the browser's info sub-menu):
        Playlists + "New playlist": UP/DOWN move, SELECT adds the song (or
                        creates "Playlist N" with it) and returns to the
                        browser, CANCEL/LEFT returns without adding.

    Browse mode (LEFT from the browser):
        Playlists view: UP/DOWN move, SELECT opens the playlist,
                        CANCEL/LEFT back to the file browser.
        Tracks view:    UP/DOWN move, SELECT plays from that track,
                        CANCEL/LEFT back to the playlists view. */
#ifndef PL_MENU_H
#define PL_MENU_H

#include <stdint.h>

/* State function for ctx.execute. */
void pl_menu_main(void *args);

/* Enter the playlist menu from the file browser (playlists view). */
void pl_menu_open(void);

/* Enter choose mode to add song_path (absolute) to a playlist. */
void pl_menu_choose(const char *song_path);

/* Return from playback into the opened playlist's track list, with the
    cursor on track i. */
void pl_menu_return_to_track(uint32_t i);

#endif
