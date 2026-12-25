#include "ff_nav.h"
#include "device_drivers/fatfs_module/ff.h"
#include "states/gbl_ctx.h"
#include "user_input/buttons.h"
#include "device_drivers/SSD1306/graphics_lib.h"
#include "device_drivers/SSD1306/ssd1306_driver.h"

#include "audio_playback.h"     /* for state transition to audio_playback */
#include "mp3_check.h"
#include "playlist.h"
#include "pl_menu.h"

#include <stdio.h>
#include <string.h>

#define BIT(x) (1U << (x))
#define CWD_SIZE    (512)

#define WIN_DEF_START   (0)
#define WIN_DEF_END     (6)

#define FILETYPE_PX_OFFSET  (12)
#define FILENAME_PX_OFFSET  (24)

#define CWD_MARGIN_OFFSET      (30)
#define MARGIN1_OFFSET      (FILETYPE_PX_OFFSET - 4)
#define MARGIN2_OFFSET      (FILENAME_PX_OFFSET - 4)

/* If this structure is to be modified via interrupts, best to make the
    members volatile. If we are to do polling, then the volatile keyword
    won't be necessary. We'll play it safe. */
typedef struct ff_nav_state {
    volatile uint32_t index;
    volatile uint32_t dirent_count;
    char    cwd[CWD_SIZE];
} FF_NAV_T;

static FF_NAV_T ff_nav = {0};

/* Info sub-menu (RIGHT on an item). Drawn over the browser; LEFT/CANCEL
    closes it again with the cursor and directory unchanged. */
static struct {
    uint8_t open;
    uint8_t playable;
    FILINFO fno;            /* the hovered item */
    mp3_check_t check;      /* files: validation result */
    mp3_info_t mp3;         /* files: stream details */
    uint32_t ndirs, nsongs; /* folders: contents */
} info;

static void ff_nav_up();
static void ff_nav_down();
static void ff_nav_select();
static void ff_nav_cancel();
static void ff_nav_left();   /* open the playlist menu */
static void ff_nav_right();  /* open the info sub-menu */
static void hook_browser_buttons(void);

/* Validates the file's frame headers, not just its extension, and checks
    it matches what playback supports (see states/mp3_check.h).
    0 on success, non-zero on error.  */
static int check_is_mp3_file(const char *str);

/* ---------------------------------------------------------------------- */
/* What the browser shows                                                 */
/* ---------------------------------------------------------------------- */

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char) (c - 'A' + 'a') : c;
}

static int name_equal(const char *a, const char *b) {
    while (*a && *b) {
        if (lower(*a++) != lower(*b++)) {
            return 0;
        }
    }
    return *a == *b;
}

static int is_mp3_name(const char *name) {
    size_t n = strlen(name);
    return n >= 4 && name_equal(name + n - 4, ".mp3");
}

static int cwd_is_root(void) {
    return ff_nav.cwd[0] == '/' && ff_nav.cwd[1] == '\0';
}

/* Folders and .mp3 files only. Skips hidden/system entries, names starting
    with '.' (macOS "._song.mp3" files), and the playlist folder at the root,
    which has its own menu (LEFT). */
static int nav_visible(const FILINFO *fno, int at_root) {
    if ((fno->fattrib & (AM_HID | AM_SYS)) || fno->fname[0] == '.') {
        return 0;
    }
    if (fno->fattrib & AM_DIR) {
        return !(at_root && name_equal(fno->fname, PLAYLIST_DIR + 1));
    }
    return is_mp3_name(fno->fname);
}

/* Fetch the index-th visible entry of dir path. 0 on success. */
static int nav_get(const char *path, uint32_t index, FILINFO *out) {
    DIR dirobj;
    uint32_t n = 0;
    int res = -1;
    int root = cwd_is_root();

    if (f_opendir(&dirobj, path) != FR_OK) {
        return -1;
    }
    while (f_readdir(&dirobj, out) == FR_OK && out->fname[0] != '\0') {
        if (nav_visible(out, root) && n++ == index) {
            res = 0;
            break;
        }
    }
    f_closedir(&dirobj);
    return res;
}

/* ~80 line function, pretty long already but its fine. */
uint32_t list_directory(const char *path) {
    DIR dirobj;
    FRESULT res;
    FILINFO fno;
    uint32_t count = 0;
    int root = cwd_is_root();

    /*  Open the associated directory. */
    res = f_opendir(&dirobj, path);
    if (res != FR_OK) {
        printf("Couldn't open directory: %s\r\n", path);
        return 0;
    }

    /* Count the visible entries (UART output for debugging). */
    while (1) {
        res = f_readdir(&dirobj, &fno);
        if (res != FR_OK || fno.fname[0] == 0) { break; }
        if (!nav_visible(&fno, root)) { continue; }

        char c = (count == ff_nav.index) ? '>' : ' ';
        printf("%5c %s: %s\r\n", c, (fno.fattrib & AM_DIR) ? "DIR" : "FIL",
            fno.fname);
        count++;
    }
    ff_nav.dirent_count = count;
    if (ff_nav.index >= count) {
        ff_nav.index = 0;   /* e.g. the entry went away */
    }

    /* DISPLAY OUTPUT */
    uint8_t row = 1;
    uint32_t win_start;
    uint32_t win_end;

    graphics_clear();
    graphics_draw_line_chars("CWD: ", 0, 0, 5);
    graphics_draw_line_chars(ff_nav.cwd, 0, CWD_MARGIN_OFFSET , 20);
    graphics_draw_horizontal_line(0, 0, 128);

    if (count == 0) {
        graphics_draw_line_chars("No songs or folders", 3, 6, 19);
    }

    /* Sliding window calculation to determine the 7 entries to display. */
    if (count <= 7 || ff_nav.index <= 2) {
        win_start = WIN_DEF_START;
        win_end =   WIN_DEF_END;
    }
    else if (count - ff_nav.index <= 3) {
        win_start = count - 7U;
        win_end =   count - 1U;
    }
    else {
        win_start = ff_nav.index - 3U;
        win_end =   ff_nav.index + 3U;
    }

    uint32_t index = 0;
    f_rewinddir(&dirobj);
    while (count > 0) {
        res = f_readdir(&dirobj, &fno);
        if (res != FR_OK || fno.fname[0] == 0) { break; }
        if (!nav_visible(&fno, root)) { continue; }

        if (index >= win_start && index <= win_end) {
            if (index == ff_nav.index) {
                graphics_draw_line_chars(">", row, 0, 1);
            }
            if (fno.fattrib & AM_DIR) {
                graphics_draw_line_chars("D", row, FILETYPE_PX_OFFSET, 1);
            }
            else {
                graphics_draw_line_chars("F", row, FILETYPE_PX_OFFSET, 1);
            }
            graphics_draw_line_chars(fno.fname, row, FILENAME_PX_OFFSET, 20);
            graphics_draw_horizontal_line(row, MARGIN1_OFFSET, 128);
            graphics_draw_vertical_dotted_line(MARGIN1_OFFSET, (uint8_t) (row * 8), 8);
            graphics_draw_vertical_dotted_line(MARGIN2_OFFSET, (uint8_t) (row * 8), 8);
            row++;
        }
        index++;
    }

    /* NOTE: Notable latency between button event and display update.
        So there is room for improvement. */
    display_update();

    /* Cleanup */
    f_closedir(&dirobj);
    return ff_nav.dirent_count;
}

/* ---------------------------------------------------------------------- */
/* Info sub-menu                                                          */
/* ---------------------------------------------------------------------- */

static uint8_t len8(const char *s, uint32_t max) {
    size_t n = strlen(s);
    return (uint8_t) (n > max ? max : n);
}

static void info_line(const char *s, uint8_t row) {
    graphics_draw_line_chars((char *) s, row, 0, len8(s, GRAPHICS_ROW_CHARS));
}

/* Absolute path of the hovered item: cwd + "/" + name. */
static int hovered_path(char *out, size_t len) {
    const char *sep = cwd_is_root() ? "" : "/";
    int n = snprintf(out, len, "%s%s%s", ff_nav.cwd, sep, info.fno.fname);
    return (n > 0 && (size_t) n < len) ? 0 : -1;
}

static const char *cant_play_reason(mp3_check_t r) {
    switch (r) {
    case MP3_ERR_NOT_MPEG1:   return "CAN'T PLAY: NOT MPEG1";
    case MP3_ERR_SAMPLE_RATE: return "CAN'T PLAY: NOT 48KHZ";
    case MP3_ERR_MONO:        return "CAN'T PLAY: MONO";
    case MP3_ERR_NO_FRAMES:   return "NOT A VALID MP3";
    default:                  return "READ ERROR";
    }
}

static void info_draw(void) {
    char buf[32];
    graphics_clear();
    info_line(info.fno.fname, 0);
    graphics_draw_horizontal_line(0, 0, 128);

    if (info.fno.fattrib & AM_DIR) {
        snprintf(buf, sizeof(buf), "FOLDERS %lu", (unsigned long) info.ndirs);
        info_line(buf, 2);
        snprintf(buf, sizeof(buf), "SONGS %lu", (unsigned long) info.nsongs);
        info_line(buf, 3);
    } else {
        /* size with one decimal, integer maths only */
        uint32_t sz = (uint32_t) info.fno.fsize;
        if (sz >= 1024U * 1024U) {
            uint32_t tenths = (uint32_t) ((uint64_t) sz * 10U / (1024U * 1024U));
            snprintf(buf, sizeof(buf), "SIZE %lu.%luMB",
                (unsigned long) (tenths / 10U), (unsigned long) (tenths % 10U));
        } else {
            snprintf(buf, sizeof(buf), "SIZE %luKB",
                (unsigned long) ((sz + 1023U) / 1024U));
        }
        info_line(buf, 1);

        if (info.mp3.sample_rate) {
            snprintf(buf, sizeof(buf), "%luKHZ %luK %s",
                (unsigned long) (info.mp3.sample_rate / 1000U),
                (unsigned long) info.mp3.bitrate_kbps,
                info.mp3.channels == 2 ? "STEREO" : "MONO");
            info_line(buf, 2);
            snprintf(buf, sizeof(buf), "LENGTH %lu:%02lu",
                (unsigned long) (info.mp3.duration_s / 60U),
                (unsigned long) (info.mp3.duration_s % 60U));
            info_line(buf, 3);
        }
        info_line(info.playable ? "PLAYABLE" : cant_play_reason(info.check), 4);

        if (info.playable) {
            info_line(" ADD TO PLAYLIST", 6);
            graphics_invert(6, 0, (uint8_t) (17U * GRAPHICS_CHAR_W));
        }
    }
    info_line("< BACK", 7);
    display_update();
}

static void info_close(void *args) {
    (void) args;
    info.open = 0;
    hook_browser_buttons();
    list_directory(ff_nav.cwd);
}

static void info_select(void *args) {
    (void) args;
    char path[MAX_FN_SIZE];
    if (!info.playable || hovered_path(path, sizeof(path)) != 0) {
        return;
    }
    info.open = 0;
    pl_menu_choose(path);
}

static void ff_nav_right() {
    if (ff_nav.dirent_count == 0 ||
        nav_get(ff_nav.cwd, ff_nav.index, &info.fno) != 0) {
        return;
    }
    memset(&info.mp3, 0, sizeof(info.mp3));
    info.playable = 0;
    info.ndirs = info.nsongs = 0;

    if (info.fno.fattrib & AM_DIR) {
        /* count what the browser would show inside it */
        DIR d;
        FILINFO f;
        if (f_opendir(&d, info.fno.fname) == FR_OK) {
            while (f_readdir(&d, &f) == FR_OK && f.fname[0] != '\0') {
                if (!nav_visible(&f, 0)) {
                    continue;
                }
                if (f.fattrib & AM_DIR) {
                    info.ndirs++;
                } else {
                    info.nsongs++;
                }
            }
            f_closedir(&d);
        }
    } else {
        /* Nothing is playing in this state: borrow the playback buffer. */
        info.check = mp3_probe(info.fno.fname, audio_player.input_buf,
            INPUT_BUF_SIZE, &info.mp3);
        info.playable = (info.check == MP3_OK);
    }

    info.open = 1;
    buttons_clear_handlers();
    button_arr[LEFT].release = info_close;
    button_arr[CANCEL].release = info_close;
    button_arr[SELECT].release = info_select;
    info_draw();
}

/* ---------------------------------------------------------------------- */
/* State                                                                  */
/* ---------------------------------------------------------------------- */

static void hook_browser_buttons(void) {
    buttons_clear_handlers();
    button_arr[LEFT].release = ff_nav_left;
    button_arr[RIGHT].release = ff_nav_right;
    button_arr[UP].release = ff_nav_up;
    button_arr[DOWN].release = ff_nav_down;
    button_arr[SELECT].release = ff_nav_select;
    button_arr[CANCEL].release = ff_nav_cancel;
}

void ff_nav_main(void *args) {
    (void) args;

    /* Code that executes only once. Only on a fresh entry into this state. */
    if ((ctx.status & 1U)) {
        info.open = 0;
        f_getcwd(ff_nav.cwd, CWD_SIZE);
        list_directory(ff_nav.cwd);
        hook_browser_buttons();

        printf("Enter ff_nav\r\n");
        ctx.status &= (uint8_t) ~BIT(0);
    }

    /* Do any work that needs to be done. */
    buttons_listen();
}

/* Filesystem navigation functions.*/
static void ff_nav_left() {
    pl_menu_open();
}

static void ff_nav_cancel() {
    /* Go to parent directory. */
    f_chdir("..");
    f_getcwd(ff_nav.cwd, CWD_SIZE);
    ff_nav.index = 0;
    list_directory(ff_nav.cwd);
}

static void ff_nav_select() {
    FILINFO fno;

    if (ff_nav.dirent_count == 0 ||
        nav_get(ff_nav.cwd, ff_nav.index, &fno) != 0) {
        return;
    }

    if (fno.fattrib & AM_DIR) {
        /* If you are a directory, change to it. */
        f_chdir(fno.fname);
        f_getcwd(ff_nav.cwd, CWD_SIZE);
        ff_nav.index = 0;
    } else {
        /* Selected a file. */
        printf("file selected: %s\r\n", fno.fname);
        /* we're using LFN, so the file name is long enough */
        strcpy(ctx.selected_file, fno.fname);
        if (check_is_mp3_file(ctx.selected_file) == 0) {
            audio_playback_start_single(ctx.selected_file);
            return;     /* playback draws its own screen */
        }
    }

    list_directory(ff_nav.cwd);
}

static void ff_nav_up() {
    if (ff_nav.dirent_count == 0) {
        return;
    }
    if (ff_nav.index == 0) {
        ff_nav.index = ff_nav.dirent_count - 1;
    }
    else {
        ff_nav.index--;
    }
    list_directory(ff_nav.cwd);
}

static void ff_nav_down() {
    if (ff_nav.dirent_count == 0) {
        return;
    }
    if (ff_nav.index == ff_nav.dirent_count - 1) {
        ff_nav.index = 0;
    }
    else {
        ff_nav.index++;
    }
    list_directory(ff_nav.cwd);
}

static int check_is_mp3_file(const char *filename) {
    /* Borrow the playback input buffer as scratch space: we're in the
        filesystem navigation state, so nothing is decoding right now. */
    mp3_check_t res = mp3_check_file(filename, audio_player.input_buf,
        INPUT_BUF_SIZE);
    if (res == MP3_OK) {
        printf("%s is a playable mp3 file!\r\n", filename);
        return 0;
    }
    printf("%s rejected: %s\r\n", filename, mp3_check_str(res));
    return -1;
}
