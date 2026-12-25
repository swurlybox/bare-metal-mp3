/* Playlist menu state: the list of playlists, and the track list inside one.

    Browse mode (step 1):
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

/* Return from playback into the opened playlist's track list, with the
    cursor on track i. */
void pl_menu_return_to_track(uint32_t i);

#endif
