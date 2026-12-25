#include "playlist.h"
#include "device_drivers/fatfs_module/ff.h"

#include <stdio.h>
#include <string.h>

#define NEW_PLAYLIST_PREFIX "Playlist "

playlist_t playlist;

/* Static: FIL embeds a 512-byte sector buffer, too big for button-callback
    stacks. Every function opens and closes it, so it is never left open. */
static FIL pl_file;
static FIL tmp_file;    /* rewrite target */

/* Entries found missing by playlist_find_missing(), one bit each. */
static uint8_t missing_map[(PLAYLIST_MAX_ENTRIES + 7U) / 8U];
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
    memset(missing_map, 0, sizeof(missing_map));   /* belongs to old index */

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

/* Read entry i from the already-open pl_file and normalise it into out. */
static pl_err_t read_entry(uint32_t i, char *out, size_t len) {
    UINT got = 0;

    if (i >= playlist.count || len < 2U) {
        return PL_ERR_NOT_FOUND;
    }
    if (f_lseek(&pl_file, playlist.off[i]) != FR_OK ||
        f_read(&pl_file, chunk, PLAYLIST_PATH_MAX, &got) != FR_OK) {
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

/* Open the current playlist file into pl_file. */
static pl_err_t open_current(void) {
    char path[PLAYLIST_PATH_MAX];
    if (join_path(PLAYLIST_DIR, playlist.file, path, sizeof(path)) != PL_OK) {
        return PL_ERR_NAME;
    }
    return (f_open(&pl_file, path, FA_READ) == FR_OK) ? PL_OK : PL_ERR_IO;
}

pl_err_t playlist_path(uint32_t i, char *out, size_t len) {
    if (i >= playlist.count) {
        return PL_ERR_NOT_FOUND;
    }
    pl_err_t res = open_current();
    if (res != PL_OK) {
        return res;
    }
    res = read_entry(i, out, len);
    if (f_close(&pl_file) != FR_OK && res == PL_OK) {
        res = PL_ERR_IO;
    }
    return res;
}

/* ---------------------------------------------------------------------- */
/* searching and writing                                                  */
/* ---------------------------------------------------------------------- */

static int path_equal(const char *a, const char *b) {
    while (*a && *b) {
        if (lower(*a++) != lower(*b++)) {
            return 0;
        }
    }
    return *a == *b;
}

int playlist_contains(const char *path) {
    char entry[PLAYLIST_PATH_MAX];
    int found = 0;

    if (playlist.count == 0) {
        return 0;
    }
    if (open_current() != PL_OK) {
        return -1;
    }
    for (uint32_t i = 0; i < playlist.count; i++) {
        pl_err_t r = read_entry(i, entry, sizeof(entry));
        if (r == PL_ERR_IO) {
            found = -1;
            break;
        }
        if (r == PL_OK && path_equal(entry, path)) {
            found = 1;
            break;
        }
    }
    if (f_close(&pl_file) != FR_OK && found == 0) {
        found = -1;
    }
    return found;
}

pl_err_t pl_dir_ensure(void) {
    FRESULT fr = f_mkdir(PLAYLIST_DIR);
    if (fr == FR_OK || fr == FR_EXIST) {
        return PL_OK;
    }
    printf("f_mkdir %s failed: %d\r\n", PLAYLIST_DIR, (int) fr);
    return PL_ERR_IO;
}

/* Write all of buf; FR_DENIED-style short writes (disk full) are errors. */
static FRESULT write_all(FIL *fp, const void *buf, UINT len) {
    UINT bw = 0;
    FRESULT fr = f_write(fp, buf, len, &bw);
    if (fr == FR_OK && bw != len) {
        fr = FR_DENIED;     /* volume full */
    }
    return fr;
}

pl_err_t playlist_append(const char *file, const char *path) {
    char full[PLAYLIST_PATH_MAX];
    FRESULT fr;
    UINT got = 0;
    unsigned char last = '\n';

    if (join_path(PLAYLIST_DIR, file, full, sizeof(full)) != PL_OK) {
        return PL_ERR_NAME;
    }
    fr = f_open(&pl_file, full, FA_OPEN_ALWAYS | FA_READ | FA_WRITE);
    if (fr != FR_OK) {
        printf("append: open %s failed: %d\r\n", full, (int) fr);
        return PL_ERR_IO;
    }

    /* Make sure the file ends with a newline before adding a line. */
    FSIZE_t size = f_size(&pl_file);
    if (size > 0) {
        fr = f_lseek(&pl_file, size - 1U);
        if (fr == FR_OK) {
            fr = f_read(&pl_file, &last, 1, &got);
        }
        if (fr == FR_OK && got != 1U) {
            fr = FR_INT_ERR;
        }
    }
    if (fr == FR_OK) {
        fr = f_lseek(&pl_file, size);   /* end of file */
    }
    if (fr == FR_OK && last != '\n') {
        fr = write_all(&pl_file, "\n", 1);
    }
    if (fr == FR_OK) {
        fr = write_all(&pl_file, path, (UINT) strlen(path));
    }
    if (fr == FR_OK) {
        fr = write_all(&pl_file, "\n", 1);
    }

    /* f_close flushes the data and updates the directory entry: its result
        matters as much as the writes'. Always close, even after an error. */
    FRESULT fc = f_close(&pl_file);
    if (fr == FR_OK) {
        fr = fc;
    }
    if (fr != FR_OK) {
        printf("append to %s failed: %d\r\n", full, (int) fr);
        return PL_ERR_IO;
    }
    return PL_OK;
}

/* If name is "Playlist <n>.m3u" (any case), return n, else 0. */
static uint32_t auto_number(const char *name) {
    size_t p = strlen(NEW_PLAYLIST_PREFIX);
    if (strlen(name) <= p || !ends_with(name, PLAYLIST_EXT)) {
        return 0;
    }
    for (size_t i = 0; i < p; i++) {
        if (lower(name[i]) != lower(NEW_PLAYLIST_PREFIX[i])) {
            return 0;
        }
    }
    const char *d = name + p;
    const char *end = name + strlen(name) - strlen(PLAYLIST_EXT);
    uint32_t n = 0;
    if (d == end) {
        return 0;
    }
    for (; d < end; d++) {
        if (*d < '0' || *d > '9' || n > 100000U) {
            return 0;
        }
        n = n * 10U + (uint32_t) (*d - '0');
    }
    return n;
}

pl_err_t playlist_create_next(char *out, size_t len) {
    DIR dir;
    FILINFO fno;
    uint32_t max = 0;
    char full[PLAYLIST_PATH_MAX];

    if (pl_dir_ensure() != PL_OK) {
        return PL_ERR_IO;
    }
    if (f_opendir(&dir, PLAYLIST_DIR) != FR_OK) {
        return PL_ERR_IO;
    }
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        uint32_t n = auto_number(fno.fname);
        if (n > max) {
            max = n;
        }
    }
    f_closedir(&dir);

    /* FA_CREATE_NEW never overwrites; on a name clash (e.g. a "Playlist
        3.M3U" variant we didn't parse) try the next number. */
    for (uint32_t n = max + 1U; n < max + 10U; n++) {
        if (snprintf(out, len, NEW_PLAYLIST_PREFIX "%lu" PLAYLIST_EXT,
                (unsigned long) n) >= (int) len ||
            join_path(PLAYLIST_DIR, out, full, sizeof(full)) != PL_OK) {
            return PL_ERR_NAME;
        }
        FRESULT fr = f_open(&pl_file, full, FA_CREATE_NEW | FA_WRITE);
        if (fr == FR_EXIST) {
            continue;
        }
        if (fr != FR_OK) {
            printf("create %s failed: %d\r\n", full, (int) fr);
            return PL_ERR_IO;
        }
        if (f_close(&pl_file) != FR_OK) {
            return PL_ERR_IO;
        }
        return PL_OK;
    }
    return PL_ERR_IO;
}

pl_err_t playlist_delete(const char *file) {
    char full[PLAYLIST_PATH_MAX];
    if (join_path(PLAYLIST_DIR, file, full, sizeof(full)) != PL_OK) {
        return PL_ERR_NAME;
    }
    FRESULT fr = f_unlink(full);
    if (fr != FR_OK) {
        printf("delete %s failed: %d\r\n", full, (int) fr);
        return PL_ERR_IO;
    }
    return PL_OK;
}

/* ---------------------------------------------------------------------- */
/* safe rewrite                                                           */
/* ---------------------------------------------------------------------- */

#define TMP_EXT     ".tmp"
#define NO_INDEX    (0xFFFFFFFFU)

/* "x.m3u" <-> "x.tmp" (any case of the source extension). */
static pl_err_t swap_ext(const char *name, const char *from, const char *to,
    char *out, size_t len) {
    size_t n = strlen(name), f = strlen(from);
    if (!ends_with(name, from) || n - f + strlen(to) + 1U > len) {
        return PL_ERR_NAME;
    }
    memcpy(out, name, n - f);
    strcpy(out + (n - f), to);
    return PL_OK;
}

/* Offset just past the '\n' that ends the line containing off (or size). */
static FRESULT line_end(uint32_t off, uint32_t size, uint32_t *end) {
    uint32_t pos = off;
    UINT got = 0;
    while (pos < size) {
        FRESULT fr = f_lseek(&pl_file, pos);
        if (fr == FR_OK) {
            fr = f_read(&pl_file, chunk, sizeof(chunk), &got);
        }
        if (fr != FR_OK) {
            return fr;
        }
        if (got == 0) {
            break;
        }
        for (UINT i = 0; i < got; i++) {
            if (chunk[i] == '\n') {
                *end = pos + i + 1U;
                return FR_OK;
            }
        }
        pos += got;
    }
    *end = size;
    return FR_OK;
}

/* Copy source bytes [a, b) to tmp_file; optionally make sure they end in a
    newline (an entry that was the last line may lack one). */
static FRESULT copy_range(uint32_t a, uint32_t b, int ensure_newline) {
    unsigned char last = '\n';
    FRESULT fr = f_lseek(&pl_file, a);
    while (fr == FR_OK && a < b) {
        UINT want = (b - a > sizeof(chunk)) ? (UINT) sizeof(chunk)
                                            : (UINT) (b - a);
        UINT got = 0;
        fr = f_read(&pl_file, chunk, want, &got);
        if (fr == FR_OK && got != want) {
            fr = FR_INT_ERR;
        }
        if (fr == FR_OK) {
            fr = write_all(&tmp_file, chunk, got);
            last = chunk[got - 1U];
            a += got;
        }
    }
    if (fr == FR_OK && ensure_newline && last != '\n') {
        fr = write_all(&tmp_file, "\n", 1);
    }
    return fr;
}

/* Byte range [start, end) of entry idx's block: its path line plus the
    comment/blank lines between it and the previous entry. */
static FRESULT block_range(uint32_t idx, uint32_t body, uint32_t size,
    uint32_t *start, uint32_t *end) {
    FRESULT fr = FR_OK;
    *start = body;
    if (idx > 0) {
        fr = line_end(playlist.off[idx - 1U], size, start);
    }
    if (fr == FR_OK) {
        fr = line_end(playlist.off[idx], size, end);
    }
    return fr;
}

static int map_get(const uint8_t *map, uint32_t i) {
    return (map[i / 8U] >> (i % 8U)) & 1U;
}

/* Write the opened playlist to name.tmp with entry `skip` (and every entry
    set in skip_map, if given) left out and entries swap_a/swap_b exchanged
    (NO_INDEX for none), then replace the original. */
static pl_err_t rewrite(uint32_t skip, uint32_t swap_a, uint32_t swap_b,
    const uint8_t *skip_map) {
    char file[PLAYLIST_NAME_MAX], tmp[PLAYLIST_NAME_MAX];
    char src_path[PLAYLIST_PATH_MAX], tmp_path[PLAYLIST_PATH_MAX];
    FRESULT fr;

    strcpy(file, playlist.file);
    if (swap_ext(file, PLAYLIST_EXT, TMP_EXT, tmp, sizeof(tmp)) != PL_OK ||
        join_path(PLAYLIST_DIR, file, src_path, sizeof(src_path)) != PL_OK ||
        join_path(PLAYLIST_DIR, tmp, tmp_path, sizeof(tmp_path)) != PL_OK) {
        return PL_ERR_NAME;
    }

    if (f_open(&pl_file, src_path, FA_READ) != FR_OK) {
        return PL_ERR_IO;
    }
    fr = f_open(&tmp_file, tmp_path, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr != FR_OK) {
        f_close(&pl_file);
        printf("rewrite: create %s failed: %d\r\n", tmp_path, (int) fr);
        return PL_ERR_IO;
    }

    uint32_t size = (uint32_t) f_size(&pl_file);
    uint32_t body = 0;          /* where entry 0's block may start */
    UINT got = 0;

    /* Keep a BOM and an #EXTM3U header line at the top. */
    fr = f_read(&pl_file, chunk, 10, &got);
    if (fr == FR_OK) {
        if (got >= 3U && chunk[0] == 0xEFU && chunk[1] == 0xBBU &&
            chunk[2] == 0xBFU) {
            body = 3;
        }
        if (got >= body + 7U && memcmp(chunk + body, "#EXTM3U", 7) == 0) {
            fr = line_end(body, size, &body);
        }
    }
    if (fr == FR_OK) {
        fr = copy_range(0, body, body > 3U);
    }

    /* Entries in their new order, each with its comment lines. */
    for (uint32_t k = 0; fr == FR_OK && k < playlist.count; k++) {
        uint32_t idx = (k == swap_a) ? swap_b : (k == swap_b) ? swap_a : k;
        if (idx == skip || (skip_map && map_get(skip_map, idx))) {
            continue;
        }
        uint32_t a = 0, b = 0;
        fr = block_range(idx, body, size, &a, &b);
        if (fr == FR_OK) {
            fr = copy_range(a, b, 1);
        }
    }

    /* Anything after the last entry (trailing comments, entries beyond the
        index limit) stays at the end. */
    if (fr == FR_OK && playlist.count > 0) {
        uint32_t tail = 0;
        fr = line_end(playlist.off[playlist.count - 1U], size, &tail);
        if (fr == FR_OK) {
            fr = copy_range(tail, size, 0);
        }
    }

    /* Close both; tmp_file's close is what commits it to the card. */
    FRESULT fc_src = f_close(&pl_file);
    FRESULT fc_tmp = f_close(&tmp_file);
    if (fr == FR_OK) {
        fr = (fc_tmp != FR_OK) ? fc_tmp : fc_src;
    }
    if (fr != FR_OK) {
        printf("rewrite of %s failed: %d\r\n", file, (int) fr);
        f_unlink(tmp_path);     /* original untouched */
        return PL_ERR_IO;
    }

    /* Swap the files. Crash/failure from here on is resolved by
        pl_recover(): .tmp + .m3u -> keep .m3u; only .tmp -> rename it. */
    fr = f_unlink(src_path);
    if (fr != FR_OK) {
        printf("rewrite: unlink %s failed: %d\r\n", src_path, (int) fr);
        f_unlink(tmp_path);
        return PL_ERR_IO;
    }
    fr = f_rename(tmp_path, src_path);
    if (fr != FR_OK) {
        printf("rewrite: rename failed: %d (recovered at boot)\r\n", (int) fr);
        return PL_ERR_IO;
    }

    return playlist_open(file);     /* re-index the new contents */
}

pl_err_t playlist_remove(uint32_t i) {
    if (i >= playlist.count) {
        return PL_ERR_NOT_FOUND;
    }
    return rewrite(i, NO_INDEX, NO_INDEX, NULL);
}

pl_err_t playlist_move(uint32_t i, int dir) {
    if (i >= playlist.count || (dir < 0 && i == 0) ||
        (dir > 0 && i + 1U >= playlist.count)) {
        return PL_ERR_NOT_FOUND;
    }
    uint32_t j = (dir < 0) ? i - 1U : i + 1U;
    return rewrite(NO_INDEX, i, j, NULL);
}

pl_err_t playlist_find_missing(uint32_t *n_missing) {
    char entry[PLAYLIST_PATH_MAX];
    FILINFO fno;
    pl_err_t res = PL_OK;

    *n_missing = 0;
    memset(missing_map, 0, sizeof(missing_map));
    if (playlist.count == 0) {
        return PL_OK;
    }
    if (open_current() != PL_OK) {
        return PL_ERR_IO;
    }
    for (uint32_t i = 0; i < playlist.count; i++) {
        pl_err_t r = read_entry(i, entry, sizeof(entry));
        if (r == PL_ERR_IO) {
            res = PL_ERR_IO;
            break;
        }
        if (r != PL_OK) {
            continue;   /* unreadable line: leave it alone */
        }
        FRESULT fr = f_stat(entry, &fno);
        if (fr == FR_NO_FILE || fr == FR_NO_PATH) {
            missing_map[i / 8U] |= (uint8_t) (1U << (i % 8U));
            (*n_missing)++;
        } else if (fr != FR_OK) {
            /* A disk error or timeout is not "missing": a loose wire must
                never cost playlist entries. Give up, remove nothing. */
            res = PL_ERR_IO;
            break;
        }
    }
    if (f_close(&pl_file) != FR_OK && res == PL_OK) {
        res = PL_ERR_IO;
    }
    if (res != PL_OK) {
        *n_missing = 0;
        memset(missing_map, 0, sizeof(missing_map));
    }
    return res;
}

pl_err_t playlist_remove_missing(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < playlist.count; i++) {
        n += (uint32_t) map_get(missing_map, i);
    }
    if (n == 0) {
        return PL_OK;
    }
    return rewrite(NO_INDEX, NO_INDEX, NO_INDEX, missing_map);
}

/* ---------------------------------------------------------------------- */
/* boot recovery                                                          */
/* ---------------------------------------------------------------------- */

/* Find one visible *.tmp file in PLAYLIST_DIR. 1 if found. */
static int find_tmp(char *out, size_t len) {
    DIR dir;
    FILINFO fno;
    int found = 0;
    if (f_opendir(&dir, PLAYLIST_DIR) != FR_OK) {
        return 0;
    }
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        if (!(fno.fattrib & AM_DIR) && fno.fname[0] != '.' &&
            ends_with(fno.fname, TMP_EXT) && strlen(fno.fname) < len) {
            strcpy(out, fno.fname);
            found = 1;
            break;
        }
    }
    f_closedir(&dir);
    return found;
}

pl_err_t pl_recover(void) {
    char tmp[PLAYLIST_NAME_MAX], m3u[PLAYLIST_NAME_MAX];
    char tmp_path[PLAYLIST_PATH_MAX], m3u_path[PLAYLIST_PATH_MAX];
    pl_err_t res = PL_OK;

    /* Change the directory only between scans, never while iterating it.
        Bounded in case a file can't be removed. */
    for (int n = 0; n < 16 && find_tmp(tmp, sizeof(tmp)); n++) {
        if (swap_ext(tmp, TMP_EXT, PLAYLIST_EXT, m3u, sizeof(m3u)) != PL_OK ||
            join_path(PLAYLIST_DIR, tmp, tmp_path, sizeof(tmp_path)) != PL_OK ||
            join_path(PLAYLIST_DIR, m3u, m3u_path, sizeof(m3u_path)) != PL_OK) {
            return PL_ERR_NAME;
        }
        FILINFO fno;
        FRESULT fr = f_stat(m3u_path, &fno);
        if (fr == FR_OK) {
            printf("recover: %s and %s both exist, deleting the .tmp\r\n",
                tmp, m3u);
            fr = f_unlink(tmp_path);
        } else if (fr == FR_NO_FILE) {
            printf("recover: renaming %s to %s\r\n", tmp, m3u);
            fr = f_rename(tmp_path, m3u_path);
        }
        if (fr != FR_OK) {
            printf("recover: %s failed: %d\r\n", tmp, (int) fr);
            res = PL_ERR_IO;
            break;
        }
    }
    return res;
}
