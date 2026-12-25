#include "playlist.h"
#include "device_drivers/fatfs_module/ff.h"

#include <stdio.h>
#include <string.h>

playlist_t playlist;

/* Static: FIL embeds a 512-byte sector buffer, too big for button-callback
    stacks. Every function opens and closes it, so it is never left open. */
static FIL pl_file;
static unsigned char chunk[512];

/* ---------------------------------------------------------------------- */
/* helpers                                                                */
/* ---------------------------------------------------------------------- */

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char) (c - 'A' + 'a') : c;
}

/* case-insensitive "name ends with ext" */
static int ends_with(const char *name, const char *ext) {
    size_t n = strlen(name), e = strlen(ext);
    if (n < e) {
        return 0;
    }
    for (size_t i = 0; i < e; i++) {
        if (lower(name[n - e + i]) != lower(ext[i])) {
            return 0;
        }
    }
    return 1;
}

/* out = dir + "/" + name. PL_ERR_NAME if it doesn't fit. */
static pl_err_t join_path(const char *dir, const char *name, char *out,
    size_t len) {
    size_t d = strlen(dir), n = strlen(name);
    if (d + 1U + n + 1U > len) {
        return PL_ERR_NAME;
    }
    memcpy(out, dir, d);
    out[d] = '/';
    memcpy(out + d + 1U, name, n + 1U);
    return PL_OK;
}

static int is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

/* A directory entry counts as a playlist if it is a visible *.m3u file.
    Names starting with '.' are skipped: macOS litters FAT cards with
    "._name.m3u" resource-fork files. */
static int is_playlist(const FILINFO *fno) {
    return !(fno->fattrib & (AM_DIR | AM_HID | AM_SYS)) &&
           fno->fname[0] != '.' && ends_with(fno->fname, PLAYLIST_EXT);
}

const char *pl_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

void pl_display_name(const char *file, char *out, size_t len) {
    if (len == 0) {
        return;
    }
    size_t n = strlen(file);
    if (ends_with(file, PLAYLIST_EXT)) {
        n -= strlen(PLAYLIST_EXT);
    }
    if (n > len - 1U) {
        n = len - 1U;
    }
    memcpy(out, file, n);
    out[n] = '\0';
}

/* ---------------------------------------------------------------------- */
/* playlist directory                                                     */
/* ---------------------------------------------------------------------- */

uint32_t pl_dir_count(void) {
    DIR dir;
    FILINFO fno;
    uint32_t n = 0;

    if (f_opendir(&dir, PLAYLIST_DIR) != FR_OK) {
        return 0;   /* missing directory = no playlists */
    }
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        if (is_playlist(&fno)) {
            n++;
        }
    }
    f_closedir(&dir);
    return n;
}

pl_err_t pl_dir_name(uint32_t i, char *out, size_t len) {
    DIR dir;
    FILINFO fno;
    uint32_t n = 0;
    pl_err_t res = PL_ERR_NOT_FOUND;

    if (f_opendir(&dir, PLAYLIST_DIR) != FR_OK) {
        return PL_ERR_IO;
    }
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        if (!is_playlist(&fno)) {
            continue;
        }
        if (n++ == i) {
            if (strlen(fno.fname) + 1U > len) {
                res = PL_ERR_NAME;
            } else {
                strcpy(out, fno.fname);
                res = PL_OK;
            }
            break;
        }
    }
    f_closedir(&dir);
    return res;
}

/* ---------------------------------------------------------------------- */
/* opened playlist                                                        */
/* ---------------------------------------------------------------------- */

/* Per-line state while indexing. */
typedef struct {
    uint32_t start;     /* file offset of the line's first byte */
    uint32_t len;       /* bytes so far, excluding '\n' */
    char first;         /* first non-whitespace byte, 0 if none yet */
    char last;          /* last byte seen (to strip a CR) */
} line_t;

static void index_line(const line_t *ln) {
    if (ln->first == '\0' || ln->first == '#') {
        return;     /* blank / whitespace-only, or a comment */
    }
    uint32_t len = ln->len - (ln->last == '\r' ? 1U : 0U);
    /* -2: room for the terminator and a '/' we may need to prepend */
    if (len > PLAYLIST_PATH_MAX - 2U || playlist.count >= PLAYLIST_MAX_ENTRIES) {
        playlist.skipped++;
        return;
    }
    playlist.off[playlist.count++] = ln->start;
}

pl_err_t playlist_open(const char *file) {
    char path[PLAYLIST_PATH_MAX];
    UINT got = 0;
    FRESULT fr;

    if (strlen(file) + 1U > sizeof(playlist.file) ||
        join_path(PLAYLIST_DIR, file, path, sizeof(path)) != PL_OK) {
        return PL_ERR_NAME;
    }
    fr = f_open(&pl_file, path, FA_READ);
    if (fr == FR_NO_FILE || fr == FR_NO_PATH) {
        return PL_ERR_NOT_FOUND;
    }
    if (fr != FR_OK) {
        return PL_ERR_IO;
    }

    strcpy(playlist.file, file);
    playlist.count = 0;
    playlist.skipped = 0;

    line_t ln = { 0, 0, '\0', '\0' };
    uint32_t off = 0;       /* file offset of chunk[0] */
    int first_chunk = 1;
    pl_err_t res = PL_OK;

    for (;;) {
        fr = f_read(&pl_file, chunk, sizeof(chunk), &got);
        if (fr != FR_OK) {
            res = PL_ERR_IO;
            break;
        }
        if (got == 0) {
            break;
        }

        UINT i = 0;
        if (first_chunk) {
            first_chunk = 0;
            /* UTF-8 BOM: skip it, the first line starts after it. */
            if (got >= 3U && chunk[0] == 0xEFU && chunk[1] == 0xBBU &&
                chunk[2] == 0xBFU) {
                i = 3;
                ln.start = 3;
            }
        }

        for (; i < got; i++) {
            unsigned char c = chunk[i];
            if (c == '\n') {
                index_line(&ln);
                ln.start = off + i + 1U;
                ln.len = 0;
                ln.first = '\0';
                ln.last = '\0';
                continue;
            }
            if (ln.first == '\0' && !is_space(c)) {
                ln.first = (char) c;
            }
            ln.last = (char) c;
            ln.len++;
        }
        off += got;
    }
    if (res == PL_OK && ln.len > 0) {
        index_line(&ln);    /* last line without a trailing newline */
    }

    if (f_close(&pl_file) != FR_OK && res == PL_OK) {
        res = PL_ERR_IO;
    }
    if (playlist.skipped > 0) {
        printf("%s: skipped %lu entries (too long or over %u)\r\n", file,
            (unsigned long) playlist.skipped, PLAYLIST_MAX_ENTRIES);
    }
    return res;
}

pl_err_t playlist_path(uint32_t i, char *out, size_t len) {
    char path[PLAYLIST_PATH_MAX];
    UINT got = 0;

    if (i >= playlist.count || len < 2U) {
        return PL_ERR_NOT_FOUND;
    }
    if (join_path(PLAYLIST_DIR, playlist.file, path, sizeof(path)) != PL_OK) {
        return PL_ERR_NAME;
    }
    if (f_open(&pl_file, path, FA_READ) != FR_OK) {
        return PL_ERR_IO;
    }
    FRESULT fr = f_lseek(&pl_file, playlist.off[i]);
    if (fr == FR_OK) {
        fr = f_read(&pl_file, chunk, PLAYLIST_PATH_MAX, &got);
    }
    if (f_close(&pl_file) != FR_OK || fr != FR_OK) {
        return PL_ERR_IO;
    }

    /* Trim leading whitespace, stop at end of line. */
    UINT s = 0;
    while (s < got && (chunk[s] == ' ' || chunk[s] == '\t')) {
        s++;
    }
    UINT e = s;
    while (e < got && chunk[e] != '\n' && chunk[e] != '\r') {
        e++;
    }
    while (e > s && (chunk[e - 1U] == ' ' || chunk[e - 1U] == '\t')) {
        e--;    /* trailing whitespace */
    }
    if (e == s) {
        return PL_ERR_NOT_FOUND;    /* empty line: index is stale */
    }

    /* Be lenient with hand-written files: accept "\" separators and a
        missing leading "/" (paths are always from the card root). */
    size_t o = 0;
    if (chunk[s] != '/' && chunk[s] != '\\') {
        out[o++] = '/';
    }
    for (UINT k = s; k < e; k++) {
        if (o + 1U >= len) {
            return PL_ERR_NAME;
        }
        out[o++] = (chunk[k] == '\\') ? '/' : (char) chunk[k];
    }
    out[o] = '\0';
    return PL_OK;
}
