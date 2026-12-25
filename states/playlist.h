/* Playlist storage: .m3u files in /playlists.

    Format (UTF-8): one path per line, "/"-separated, from the card root.
    Blank lines and lines starting with '#' are ignored; CRLF line endings and
    a leading UTF-8 BOM are handled.

    Paths are never all loaded into RAM. Opening a playlist builds an index of
    the byte offset where each entry's line starts; a path is read from the
    card only when it is needed (e.g. when its track starts).

    No UI or audio code here, so this module can be tested off-target. */
#ifndef PLAYLIST_H
#define PLAYLIST_H

#include <stdint.h>
#include <stddef.h>

#define PLAYLIST_DIR            "/playlists"
#define PLAYLIST_EXT            ".m3u"
#define PLAYLIST_MAX_ENTRIES    (512U)  /* index is 4 bytes per entry */
#define PLAYLIST_PATH_MAX       (256U)  /* incl. terminator; = MAX_FN_SIZE */
#define PLAYLIST_NAME_MAX       (64U)   /* playlist file name incl. .m3u */

typedef enum {
    PL_OK = 0,
    PL_ERR_IO,          /* a FatFs call failed */
    PL_ERR_NOT_FOUND,   /* no such playlist / index out of range */
    PL_ERR_NAME,        /* name too long */
    PL_ERR_FULL,        /* playlist already has PLAYLIST_MAX_ENTRIES */
} pl_err_t;

typedef struct {
    char file[PLAYLIST_NAME_MAX];   /* e.g. "Playlist 1.m3u" */
    uint32_t count;                 /* number of indexed entries */
    uint32_t skipped;               /* entries dropped: too long or over max */
    uint32_t off[PLAYLIST_MAX_ENTRIES]; /* byte offset of each entry's line */
} playlist_t;

/* The one currently opened playlist. */
extern playlist_t playlist;

/* --- the playlist directory --- */

/* Number of playlists (*.m3u files) in PLAYLIST_DIR. 0 if it is missing. */
uint32_t pl_dir_count(void);

/* File name of the i-th playlist in directory order. */
pl_err_t pl_dir_name(uint32_t i, char *out, size_t len);

/* --- the opened playlist --- */

/* Open PLAYLIST_DIR/file and build its entry index into `playlist`. */
pl_err_t playlist_open(const char *file);

/* Read entry i's path into out (absolute, "/"-separated, NUL-terminated). */
pl_err_t playlist_path(uint32_t i, char *out, size_t len);

/* Is path (case-insensitive, as FAT is) already in the opened playlist?
    Returns 1 if found, 0 if not, -1 on a read error. */
int playlist_contains(const char *path);

/* --- writing ---
    Every FatFs return code is checked; on failure the file is closed and an
    error returned. Writes can stall the card for ~100s of ms: only call
    these while audio is stopped. */

/* Create PLAYLIST_DIR if it doesn't exist. */
pl_err_t pl_dir_ensure(void);

/* Append path as a new line to PLAYLIST_DIR/file, first adding a newline if
    the file doesn't already end with one. Creates the file if missing. */
pl_err_t playlist_append(const char *file, const char *path);

/* Create an empty "Playlist N.m3u", N one higher than any existing
    "Playlist <n>.m3u". Its file name is written to out. */
pl_err_t playlist_create_next(char *out, size_t len);

/* Delete PLAYLIST_DIR/file. */
pl_err_t playlist_delete(const char *file);

/* Remove entry i from the opened playlist / swap entry i with its
    neighbour (dir = -1 up, +1 down). Both rewrite the file safely:
        write name.tmp, close it, delete name.m3u, rename name.tmp
    so a crash at any point leaves either the old or the new file (plus at
    most a .tmp that pl_recover() resolves). Comment lines directly above an
    entry (#EXTINF) move with it; a BOM and #EXTM3U header stay on top.
    The playlist is re-indexed afterwards. */
pl_err_t playlist_remove(uint32_t i);
pl_err_t playlist_move(uint32_t i, int dir);

/* Check every entry of the opened playlist on the card. Only "no such file
    / folder" counts as missing; any other error (disk error, timeout) aborts
    with PL_ERR_IO and marks nothing, so a bad connection can't cause
    entries to be removed. Files that exist but aren't playable aren't
    missing. Remembers the result for playlist_remove_missing(). */
pl_err_t playlist_find_missing(uint32_t *n_missing);

/* Remove every entry the last playlist_find_missing() marked, in one safe
    rewrite (same guarantees as playlist_remove()). The playlist file stays,
    even if it ends up empty. */
pl_err_t playlist_remove_missing(void);

/* Boot-time cleanup of interrupted rewrites in PLAYLIST_DIR:
    name.tmp without name.m3u -> rename it (the .tmp is complete: the old
    file is only deleted after the .tmp is closed); both present -> delete
    the .tmp (the .m3u is the intact old version). */
pl_err_t pl_recover(void);

/* --- helpers --- */

/* Pointer to the last path component (the file name) inside path. */
const char *pl_basename(const char *path);

/* Copy a playlist file name without its .m3u extension, for display. */
void pl_display_name(const char *file, char *out, size_t len);

#endif
