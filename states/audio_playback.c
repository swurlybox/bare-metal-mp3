#define MINIMP3_ONLY_MP3
#define MINIMP3_IMPLEMENTATION

#include "audio_playback.h"
#include "gbl_ctx.h"
#include "mp3_check.h"
#include "playlist.h"
#include "pl_menu.h"
#include "list_view.h"
#include "ff_nav.h"
#include "user_input/buttons.h"
#include "peripherals/spi.h"    /* i2s3_start / i2s3_stop */
#include "peripherals/dma.h"    /* DMA1 CT bit */
#include "peripherals/systick.h"
#include "device_drivers/SSD1306/graphics_lib.h"
#include "device_drivers/SSD1306/ssd1306_driver.h"
#include "device_drivers/TLV320DAC3100/tlv320dac3100_driver.h"

#include <stdio.h>
#include <string.h>

#define BIT(n) (1U << (n))

#define PLAYING (0)
#define PAUSED  (1)

/* One MPEG-1 Layer III frame = 1152 samples = 24ms at 48kHz. "Prev" restarts
    the current track instead of going back once we're past 3 seconds. */
#define SAMPLES_PER_FRAME   (1152U)
#define PREV_RESTART_FRAMES (3000U * 48U / SAMPLES_PER_FRAME)

#define SEEK_STEP_MS        (10000U)    /* the -10 / +10 buttons */
#define SECTOR_MASK         (~511U)     /* file reads stay sector-aligned */

/* Screen rows (8px pages). Only ROW_INFO, ROW_STATUS and ROW_BAR are redrawn
    while audio plays, one page at a time (~4ms each), never the full screen
    (~34ms, longer than the PCM double buffer covers). */
#define ROW_HEADER  (0)
#define ROW_NAME    (2)     /* track name spans ROW_NAME and ROW_NAME + 1 */
#define ROW_INFO    (4)
#define ROW_STATUS  (5)
#define ROW_BAR     (7)

audio_player_t audio_player;
static uint8_t play_state = PAUSED;
static uint8_t amps_on = 0;     /* output amps unmuted (off after dac_init) */

typedef enum { SRC_SINGLE = 0, SRC_PLAYLIST } src_t;
typedef enum { LOOP_OFF = 0, LOOP_ALL, LOOP_ONE } loop_t;

/* control bar buttons, left to right */
enum { BTN_PREV = 0, BTN_BACK10, BTN_PLAY, BTN_FWD10, BTN_NEXT, BTN_LOOP,
    BTN_COUNT };

static struct {
    src_t src;
    loop_t loop;                    /* persists between playback sessions */
    uint32_t track;                 /* playlist index of current track */
    uint8_t cursor;                 /* highlighted control bar button */
    uint8_t file_open;
    uint8_t info_drawn;             /* ROW_INFO filled from first frame */
    uint32_t frames;                /* frames decoded in current track,
                                        i.e. the playback position */
    uint32_t shown_s;               /* elapsed second on screen */
    uint32_t total_ms;              /* track length, 0 if unknown */
    mp3_info_t mp3;                 /* probe of the current track */
    char path[PLAYLIST_PATH_MAX];   /* current track */
} pb;

/* ---------------------------------------------------------------------- */
/* input streaming (unchanged from the choppy-audio fix)                   */
/* ---------------------------------------------------------------------- */

/* reset the streaming input buffer and decoder, e.g. on open or rewind. */
static void input_reset(void) {
    audio_player.buf_pos = 0;
    audio_player.buf_len = 0;
    audio_player.eof = 0;
    mp3dec_init(&audio_player.mp3d);
}

/* Top up input_buf with at most REFILL_CHUNK new bytes from the file.

    Unread bytes are kept; only the space freed by decoded frames is
    refilled. Since the file is only ever read forward, in multiples of 512
    bytes, every f_read starts on a sector boundary and FatFs can transfer
    whole sectors straight into our buffer (one CMD18), with no re-reads. */
static int input_refill(void) {
    audio_player_t *ap = &audio_player;
    if (ap->eof) {
        return 0;
    }

    /* compact: slide unread bytes to the front when tail space runs low. */
    if (INPUT_BUF_SIZE - ap->buf_len < REFILL_CHUNK && ap->buf_pos > 0) {
        memmove(ap->input_buf, ap->input_buf + ap->buf_pos,
            ap->buf_len - ap->buf_pos);
        ap->buf_len -= ap->buf_pos;
        ap->buf_pos = 0;
    }

    unsigned int space = INPUT_BUF_SIZE - ap->buf_len;
    if (space > REFILL_CHUNK) {
        space = REFILL_CHUNK;
    }
    space &= ~511U; /* whole sectors only, to stay sector-aligned */
    if (space == 0) {
        return 0;
    }

    unsigned int count = 0;
    if (f_read(&ap->mp3_file, ap->input_buf + ap->buf_len, space, &count)
        != FR_OK) {
        printf("failed to read chunk from file\r\n");
        return -1;
    }
    ap->buf_len += count;
    if (count < space) {
        ap->eof = 1;
    }
    return 0;
}

/* ---------------------------------------------------------------------- */
/* drawing                                                                */
/* ---------------------------------------------------------------------- */

static uint8_t len8(const char *s, uint32_t max) {
    size_t n = strlen(s);
    return (uint8_t) (n > max ? max : n);
}

/* Playback position from the decoded frame count. */
static uint32_t elapsed_ms(void) {
    uint32_t rate = pb.mp3.sample_rate ? pb.mp3.sample_rate : 48000U;
    return (uint32_t) ((uint64_t) pb.frames * SAMPLES_PER_FRAME * 1000U /
        rate);
}

static void fmt_time(char *out, size_t len, uint32_t s) {
    snprintf(out, len, "%lu:%02lu", (unsigned long) (s / 60U),
        (unsigned long) (s % 60U));
}

/* "PLAYING          1:23/4:56" */
static void draw_status(void) {
    char t[40], el[16], tot[16];    /* sized for any uint32_t time */
    graphics_clear_row(ROW_STATUS);
    const char *s = (play_state == PLAYING) ? "PLAYING" : "PAUSED";
    graphics_draw_line_chars((char *) s, ROW_STATUS, 0, len8(s, 21));

    pb.shown_s = elapsed_ms() / 1000U;
    fmt_time(el, sizeof(el), pb.shown_s);
    if (pb.total_ms) {
        /* an estimated length can be short: never show 3:27/2:21 */
        uint32_t total_s = pb.total_ms / 1000U;
        fmt_time(tot, sizeof(tot), total_s > pb.shown_s ? total_s : pb.shown_s);
        snprintf(t, sizeof(t), "%s/%s", el, tot);
    } else {
        snprintf(t, sizeof(t), "%s", el);
    }
    uint8_t n = len8(t, 13);
    graphics_draw_line_chars(t, ROW_STATUS,
        (uint8_t) (128U - n * GRAPHICS_CHAR_W), n);
}

static void draw_info(void) {
    char buf[24];
    graphics_clear_row(ROW_INFO);
    if (pb.info_drawn) {
        snprintf(buf, sizeof(buf), "%dKHZ %dK %s", audio_player.info.hz / 1000,
            audio_player.info.bitrate_kbps,
            audio_player.info.channels == 2 ? "STEREO" : "MONO");
        graphics_draw_line_chars(buf, ROW_INFO, 0, len8(buf, 21));
    }
}

static void draw_bar(void) {
    static const char loop_mode[] = { '-', 'A', '1' };
    char loop_label[3] = { GLYPH_LOOP[0], loop_mode[pb.loop], '\0' };
    const char *label[BTN_COUNT] = {
        GLYPH_PREV, "-10",
        (play_state == PLAYING) ? GLYPH_PAUSE : GLYPH_PLAY,
        "+10", GLYPH_NEXT, loop_label
    };
    const uint8_t gap = 9;

    uint32_t total = 0;
    for (int i = 0; i < BTN_COUNT; i++) {
        total += strlen(label[i]) * GRAPHICS_CHAR_W;
    }
    total += gap * (BTN_COUNT - 1U);

    graphics_clear_row(ROW_BAR);
    uint8_t x = (uint8_t) ((128U - total) / 2U);
    for (int i = 0; i < BTN_COUNT; i++) {
        uint8_t w = (uint8_t) (strlen(label[i]) * GRAPHICS_CHAR_W);
        graphics_draw_line_chars((char *) label[i], ROW_BAR, x,
            (uint8_t) strlen(label[i]));
        if (i == pb.cursor) {
            graphics_invert(ROW_BAR, (uint8_t) (x - 2U), (uint8_t) (w + 2U));
        }
        x = (uint8_t) (x + w + gap);
    }
}

/* Full redraw. Only called while I2S is stopped (on track changes). */
static void draw_screen(void) {
    char buf[PLAYLIST_NAME_MAX + 16];
    graphics_clear();

    if (pb.src == SRC_PLAYLIST) {
        char name[PLAYLIST_NAME_MAX];
        pl_display_name(playlist.file, name, sizeof(name));
        snprintf(buf, sizeof(buf), "%lu/%lu %s", (unsigned long) pb.track + 1U,
            (unsigned long) playlist.count, name);
    } else {
        strcpy(buf, "NOW PLAYING");
    }
    graphics_draw_line_chars(buf, ROW_HEADER, 0, len8(buf, 21));
    graphics_draw_horizontal_line(ROW_HEADER, 0, 128);

    /* track name over two rows */
    const char *name = pl_basename(pb.path);
    size_t n = strlen(name);
    graphics_draw_line_chars((char *) name, ROW_NAME, 0, len8(name, 21));
    if (n > 21) {
        graphics_draw_line_chars((char *) name + 21, ROW_NAME + 1, 0,
            len8(name + 21, 21));
    }

    draw_info();
    draw_status();
    draw_bar();
    display_update();
}

/* ---------------------------------------------------------------------- */
/* track control                                                          */
/* ---------------------------------------------------------------------- */

/* Zero both PCM buffers and mark them queued, so after a track change or
    seek the DMA plays ~48ms of silence instead of stale audio. Call only
    with I2S stopped. */
static void silence_pcm(void) {
    memset(audio_player.pcm0.arr, 0, sizeof(audio_player.pcm0.arr));
    memset(audio_player.pcm1.arr, 0, sizeof(audio_player.pcm1.arr));
    audio_player.pcm0.status = DATA_R;
    audio_player.pcm1.status = DATA_R;
}

/* Stop I2S with the output amps muted. The mute only takes effect while I2S
    is clocking the DAC, so it may have to be started again briefly. */
static void stop_muted(void) {
    if (amps_on) {
        i2s3_start();
        dac_mute(1);
        delay(DAC_MUTE_MS);
        amps_on = 0;
    }
    i2s3_stop();
}

static void set_playing(uint8_t playing) {
    play_state = playing ? PLAYING : PAUSED;
    if (playing) {
        i2s3_start();
        if (!amps_on) {
            dac_mute(0);
            amps_on = 1;
        }
    } else {
        stop_muted();
    }
}

static void close_track(void) {
    if (pb.file_open) {
        if (f_close(&audio_player.mp3_file) != FR_OK) {
            printf("f_close failed\r\n");
        }
        pb.file_open = 0;
    }
}

/* Validate and open path as the current track. On failure the previously
    open track stays open (but input_buf was used as scratch: rewind it). */
static int open_track(const char *path) {
    static mp3_info_t probe;    /* static: keep it off the callback stack */
    mp3_check_t r = mp3_probe(path, audio_player.input_buf, INPUT_BUF_SIZE,
        &probe);
    if (r != MP3_OK) {
        printf("skip %s: %s\r\n", path, mp3_check_str(r));
        return -1;
    }
    close_track();
    if (f_open(&audio_player.mp3_file, path, FA_READ) != FR_OK) {
        printf("skip %s: open failed\r\n", path);
        return -1;
    }
    pb.file_open = 1;
    pb.mp3 = probe;
    pb.total_ms = mp3_duration_ms(&pb.mp3);
    printf("open %s: %lukbps %s, start %lu, %s, toc %s, %lums\r\n", path,
        (unsigned long) pb.mp3.bitrate_kbps, pb.mp3.vbr ? "VBR" : "CBR",
        (unsigned long) pb.mp3.audio_start,
        pb.mp3.frames ? "exact length" : "estimated length",
        pb.mp3.has_toc ? "yes" : "no", (unsigned long) pb.total_ms);
    if (path != pb.path) {
        strncpy(pb.path, path, sizeof(pb.path) - 1U);
        pb.path[sizeof(pb.path) - 1U] = '\0';
    }
    /* Start reading at the first frame's sector: no need to stream through
        an ID3 tag (album art can be hundreds of KB). */
    if (f_lseek(&audio_player.mp3_file, pb.mp3.audio_start & SECTOR_MASK)
        != FR_OK) {
        close_track();
        return -1;
    }
    input_reset();
    pb.frames = 0;
    pb.info_drawn = 0;
    return 0;
}

/* Continue decoding from `ms` into the current track. I2S must be stopped.
    Returns 1 if ms is at or past the end (nothing changed), -1 on error. */
static int seek_track(uint32_t ms) {
    if (!pb.file_open && open_track(pb.path) != 0) {
        return -1;
    }
    uint32_t off = mp3_seek_offset(&pb.mp3, ms);
    printf("seek %lums -> byte %lu of %lu\r\n", (unsigned long) ms,
        (unsigned long) off, (unsigned long) pb.mp3.file_size);
    if (off >= pb.mp3.file_size) {
        return 1;
    }
    /* Round down to a sector so input_refill() keeps whole-sector reads;
        the decoder skips the <512 bytes before the next frame header. */
    if (f_lseek(&audio_player.mp3_file, off & SECTOR_MASK) != FR_OK) {
        return -1;
    }
    input_reset();      /* fresh decoder state: no stale bit reservoir */
    pb.frames = (uint32_t) ((uint64_t) ms * pb.mp3.sample_rate /
        (SAMPLES_PER_FRAME * 1000U));
    silence_pcm();
    return 0;
}

/* Back to the start of the current track. I2S must be stopped. */
static int rewind_track(void) {
    return (seek_track(0) == 0) ? 0 : -1;
}

/* Starting at playlist index `start`, step by dir until a playable track
    opens. wrap: continue past either end (loop all / initial start).
    Returns 0 (opened), -1 (ran off the end), -2 (nothing playable). */
static int open_from(int32_t start, int32_t dir, int wrap) {
    char cand[PLAYLIST_PATH_MAX];
    int32_t n = (int32_t) playlist.count;

    for (int32_t k = 0; k < n; k++) {
        int32_t idx = start + dir * k;
        if (idx < 0 || idx >= n) {
            if (!wrap) {
                return -1;
            }
            idx = ((idx % n) + n) % n;
        }
        if (playlist_path((uint32_t) idx, cand, sizeof(cand)) == PL_OK &&
            open_track(cand) == 0) {
            pb.track = (uint32_t) idx;
            return 0;
        }
    }
    return -2;
}

/* Leave playback for wherever it was started from. */
static void leave_state(void) {
    stop_muted();
    play_state = PAUSED;
    close_track();
    silence_pcm();
    if (pb.src == SRC_PLAYLIST) {
        pl_menu_return_to_track(pb.track);
    } else {
        ctx.execute = ff_nav_main;
        ctx.status |= BIT(0);
    }
}

static void no_playable_tracks(void) {
    ui_message("No playable tracks", NULL);
    delay(1500);
    leave_state();
}

/* A new track was opened: silence, redraw, (re)start. */
static void begin_track(uint8_t playing) {
    silence_pcm();
    play_state = playing ? PLAYING : PAUSED;
    draw_screen();
    set_playing(playing);
}

/* Stop at the start of the current track, paused. */
static void stop_at_start(void) {
    if (rewind_track() != 0) {
        no_playable_tracks();
        return;
    }
    begin_track(0);
}

/* Move to the next playlist track; at the end, wrap (loop all) or stop. */
static void playlist_next(uint8_t playing) {
    int r = open_from((int32_t) pb.track + 1, +1, pb.loop == LOOP_ALL);
    if (r == 0) {
        begin_track(playing);
    } else if (r == -1) {
        stop_at_start();            /* end of playlist */
    } else {
        no_playable_tracks();
    }
}

/* The current track finished (or single-file "jump to end"). */
static void track_finished(void) {
    i2s3_stop();
    if (pb.loop == LOOP_ONE) {
        if (rewind_track() != 0) {
            no_playable_tracks();
            return;
        }
        set_playing(1);
    } else if (pb.src == SRC_SINGLE) {
        stop_at_start();
    } else {
        playlist_next(1);
    }
}

/* ---------------------------------------------------------------------- */
/* control bar actions                                                    */
/* ---------------------------------------------------------------------- */

static void act_prev(void) {
    uint8_t playing = (play_state == PLAYING);
    i2s3_stop();
    if (pb.src == SRC_PLAYLIST && pb.frames < PREV_RESTART_FRAMES) {
        int r = open_from((int32_t) pb.track - 1, -1, pb.loop == LOOP_ALL);
        if (r == 0) {
            begin_track(playing);
            return;
        }
        /* r == -1: first track, fall through and restart it */
    }
    if (rewind_track() != 0) {
        no_playable_tracks();
        return;
    }
    set_playing(playing);
}

static void act_next(void) {
    if (pb.src == SRC_SINGLE) {
        track_finished();           /* jump to end */
        return;
    }
    uint8_t playing = (play_state == PLAYING);
    i2s3_stop();
    playlist_next(playing);         /* manual next ignores loop one */
}

/* -10 s (to the start at most) / +10 s (past the end counts as the track
    finishing, like Next on a single file). Keeps playing or paused. */
static void act_seek(int dir) {
    uint8_t playing = (play_state == PLAYING);
    uint32_t now = elapsed_ms();
    uint32_t target;

    if (dir < 0) {
        target = (now > SEEK_STEP_MS) ? now - SEEK_STEP_MS : 0U;
    } else {
        target = now + SEEK_STEP_MS;
    }
    i2s3_stop();
    int r = seek_track(target);
    if (r == 1) {
        track_finished();
        return;
    }
    if (r != 0) {
        printf("seek failed\r\n");
        no_playable_tracks();
        return;
    }
    draw_status();
    display_update_page(ROW_STATUS);
    set_playing(playing);
}

static void act_play_pause(void) {
    set_playing(play_state != PLAYING);
    draw_status();
    draw_bar();
    display_update_page(ROW_STATUS);
    display_update_page(ROW_BAR);
}

static void act_loop(void) {
    if (pb.src == SRC_SINGLE) {
        pb.loop = (pb.loop == LOOP_OFF) ? LOOP_ONE : LOOP_OFF;
    } else {
        pb.loop = (loop_t) ((pb.loop + 1) % 3);
    }
    draw_bar();
    display_update_page(ROW_BAR);
}

/* ---------------------------------------------------------------------- */
/* buttons                                                                */
/* ---------------------------------------------------------------------- */

static void on_left(void *args) {
    (void) args;
    pb.cursor = (uint8_t) (pb.cursor == 0 ? BTN_COUNT - 1 : pb.cursor - 1);
    draw_bar();
    display_update_page(ROW_BAR);
}

static void on_right(void *args) {
    (void) args;
    pb.cursor = (uint8_t) ((pb.cursor + 1) % BTN_COUNT);
    draw_bar();
    display_update_page(ROW_BAR);
}

static void on_select(void *args) {
    (void) args;
    switch (pb.cursor) {
    case BTN_PREV:   act_prev(); break;
    case BTN_PLAY:   act_play_pause(); break;
    case BTN_NEXT:   act_next(); break;
    case BTN_LOOP:   act_loop(); break;
    case BTN_BACK10: act_seek(-1); break;
    case BTN_FWD10:  act_seek(+1); break;
    default: break;
    }
}

static void on_cancel(void *args) {
    (void) args;
    leave_state();
}

/* ---------------------------------------------------------------------- */
/* entry points                                                           */
/* ---------------------------------------------------------------------- */

void audio_playback_start_single(const char *path) {
    strncpy(pb.path, path, sizeof(pb.path) - 1U);
    pb.path[sizeof(pb.path) - 1U] = '\0';
    pb.src = SRC_SINGLE;
    if (pb.loop == LOOP_ALL) {
        pb.loop = LOOP_OFF;         /* no "all" for a single file */
    }
    ctx.execute = audio_playback_main;
    ctx.status |= BIT(0);
}

void audio_playback_start_playlist(uint32_t i) {
    pb.src = SRC_PLAYLIST;
    pb.track = i;
    ctx.execute = audio_playback_main;
    ctx.status |= BIT(0);
}

static void enter(void) {
    buttons_clear_handlers();
    button_arr[LEFT].release = on_left;
    button_arr[RIGHT].release = on_right;
    button_arr[SELECT].release = on_select;
    button_arr[CANCEL].release = on_cancel;
    /* UP/DOWN left free (volume, later). */

    pb.cursor = BTN_PLAY;
    pb.file_open = 0;
    i2s3_stop();

    if (pb.src == SRC_SINGLE) {
        if (open_track(pb.path) != 0) {
            ui_message("Can't play file", NULL);
            delay(1500);
            leave_state();
            return;
        }
    } else if (open_from((int32_t) pb.track, +1, 1) != 0) {
        no_playable_tracks();
        return;
    }
    begin_track(1);
}

void audio_playback_main(void *args) {
    (void) args;

    if (ctx.status & BIT(0)) {
        ctx.status &= (uint8_t) ~BIT(0);
        enter();
        return;
    }

    /* Buttons are polled every pass. Decoding only happens when a PCM
        block is free (once per 24ms frame), so most passes return quickly
        and the 5ms debounce sampling keeps up. */
    buttons_listen();
    if (ctx.execute != audio_playback_main || play_state == PAUSED) {
        return;     /* left the state, or paused */
    }

    /* The producer always writes into the buffer the DMA is NOT currently
        playing: CT (S7CR bit 19) = 1 means DMA is reading M1 (pcm1). */
    pcm_t *ap_ptr = (DMA1->S7CR & BIT(19)) ? &audio_player.pcm0
                                           : &audio_player.pcm1;

    /* if that block still holds samples that haven't been played, skip. */
    if (ap_ptr->status == DATA_R) {
        return;
    }

    /* keep the input buffer topped up (bounded read, sector-aligned). */
    if (input_refill() != 0) {
        return;
    }

    unsigned int avail = audio_player.buf_len - audio_player.buf_pos;

    /* decode one frame from wherever we left off in the input buffer. */
    int samples = mp3dec_decode_frame(&audio_player.mp3d,
        audio_player.input_buf + audio_player.buf_pos, (int) avail,
        ap_ptr->arr, &audio_player.info);
    unsigned int used = (unsigned int) audio_player.info.frame_bytes;

    if (used > 0) {
        /* consume the frame (or the skipped id3/garbage bytes). */
        audio_player.buf_pos += used;
        if (samples > 0) {
            /* successful decode: hand the block to the DMA. */
            ap_ptr->status = DATA_R;
            pb.frames++;
            if (!pb.info_drawn) {
                pb.info_drawn = 1;
                draw_info();
                display_update_page(ROW_INFO);
            } else if (elapsed_ms() / 1000U != pb.shown_s) {
                /* once a second, one page (~4ms): both PCM blocks are
                    queued right now, so there's ~24-48ms of slack */
                draw_status();
                display_update_page(ROW_STATUS);
            }
        }
        return;
    }

    /* frame_bytes == 0: not enough data for a full frame. */
    if (audio_player.eof) {
        /* Let the song's last decoded block finish instead of cutting it
            off: zero the free block (the DMA plays it next) and wait for
            the other one to drain, ~24ms at most. */
        pcm_t *other = (ap_ptr == &audio_player.pcm0) ? &audio_player.pcm1
                                                      : &audio_player.pcm0;
        memset(ap_ptr->arr, 0, sizeof(ap_ptr->arr));
        uint32_t t0 = get_s_ticks();
        while (other->status == DATA_R && get_s_ticks() - t0 < 60U) {
            (void) 0;
        }
        track_finished();
    } else if (audio_player.buf_pos == 0 &&
        INPUT_BUF_SIZE - audio_player.buf_len < 512) {
        /* buffer can't take another sector and still no frame: junk,
            drop it and move on (otherwise refill could never progress). */
        printf("no frame in buffer, skipping\r\n");
        audio_player.buf_pos = audio_player.buf_len;
    }
    /* otherwise the next call's refill will supply more bytes. */
}
