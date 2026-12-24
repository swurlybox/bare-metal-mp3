#define MINIMP3_ONLY_MP3
#define MINIMP3_IMPLEMENTATION

#include "audio_playback.h"
#include "gbl_ctx.h"
#include "user_input/buttons.h"
#include "peripherals/spi.h"    // for i2s3_start and stop
#include "device_drivers/SSD1306/graphics_lib.h"
#include "device_drivers/SSD1306/ssd1306_driver.h"

#include "ff_nav.h" // get access to ff_nav main for state transition

/* NOTE: debugging */
#include "peripherals/dma.h"    

#include <stdio.h>
#include <string.h>

#define FREE    (0)
#define DATA_R  (1)

#define PLAYING (0)
#define PAUSED  (1)

#define BIT(n) (1U << (n))

audio_player_t audio_player;
static uint8_t play_state = PLAYING;

/* pauses/plays audio playback */
static void pause_play(void *);

/* navigates the gui to select a particular function 
(though that would mean our select button would have multi-functionality) 
NOTE: for now ignore this. */
static void cycle_up(void *);
static void cycle_down(void *);

/* go back to ff_nav. 
NOTE: when this is invoked, just set a flag. Then within the audio_playback
function, it can do the necessary cleanup in sequence, then switch the function
pointer to ff_nav_main. */
static void exit_state(void *);

static void cycle_up(void *args) {
    (void) args;
    printf("cycle up\n");
}

static void cycle_down(void *args) {
    (void) args;
    printf("cycle down\n");
}

static void exit_state(void *args) {
    (void) args;
    printf("exit state\n");
    /* this gets called by buttons_listen(), we can change the ctx.execute
        function to the filesystem navigation state, as well as pause the
        audio. We should also set the first entry flag, such that the
        next call to ctx.execute will initialize the filesystem navigation
        state.  */
    ctx.execute = ff_nav_main;
    if (play_state == PLAYING) {
        printf("paused\r\n");
        play_state = PAUSED;
        i2s3_stop();
        
        graphics_clear();
        display_update();
        printf("I2S3->I2SCFGR: %lx\r\n", I2S3->I2SCFGR);
    }
    ctx.status |= BIT(0);
}

static void pause_play(void *args) {
    (void) args;

    /* draw a pause or play indicator on the screen, to simply visualize
    the state of the media player. */
    if (play_state == PLAYING) {
        printf("paused\r\n");
        play_state = PAUSED;
        i2s3_stop();
        
        graphics_clear();
        graphics_draw_chars("PAUSED");
        display_update();
        printf("I2S3->I2SCFGR: %lx\r\n", I2S3->I2SCFGR);
    } else {
        printf("playing\r\n");
        play_state = PLAYING;
        i2s3_start();
        
        graphics_clear();
        graphics_draw_chars("PLAYING");
        display_update();
        printf("I2S3->I2SCFGR: %lx\r\n", I2S3->I2SCFGR);
    }
}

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

void audio_playback_main(void *args) {
    (void) args;
    static char *enter_txt = "Enter Audio Playback";
    static char *select_txt = "Select: Pause/Play";
    static char *cancel_txt = "Cancel: Back to filesystem";

    /* do any initializations of important audio-playback data structures. */    
    if (ctx.status & 1U) {
        /* TEST: assumption, file is at root. open our test mp3 file. */
        FRESULT res;
        /* TODO: Get filename from cwd */
        res=f_open(&audio_player.mp3_file, ctx.selected_file, FA_READ);
        if (res != FR_OK) {
            printf("couldn't open file\r\n");
            return;
        }
        input_reset();
        printf("audio player struct initialized\r\n");

        /* hook buttons to pause/play */
        button_arr[SELECT].release = pause_play;
        /* NOTE: these 3 don't do anything yet.*/
        button_arr[CANCEL].release = exit_state;
        button_arr[UP].release = cycle_up;
        button_arr[DOWN].release = cycle_down;
      
        /* initialize audio_player*/
        audio_player.pcm0.status = DATA_R;
        audio_player.pcm1.status = DATA_R;

        /* since our context can only be in a single state (just the way
            I've set this up right now), we may have to interweave the media
            player gui display with the audio processing pipeline.

           or rather, we can consider them separate components, since the
           state of the music display really depends on the buttons pressed. */
        play_state = PAUSED;
        i2s3_stop();

        graphics_clear();
        graphics_draw_line_chars(enter_txt, 0, 0, (uint8_t)strlen(enter_txt));
        graphics_draw_line_chars(select_txt, 1, 0,(uint8_t)strlen(select_txt));
        graphics_draw_line_chars(cancel_txt, 2, 0,(uint8_t)strlen(cancel_txt));
        display_update();


        ctx.status &= (uint8_t)~(1U);
    }

    /* not giving the buttons enough time to debounce, since the audio
        processing pipeline takes very long. */
    buttons_listen();
    if (button_arr[SELECT].state == BOUNCING) {
        return; /* priority to handle the button first */
    }

    if (play_state == PAUSED) {
        return;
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
        }
        return;
    }

    /* frame_bytes == 0: not enough data for a full frame. */
    if (audio_player.eof) {
        /* end of song: pause, rewind, reset. */
        pause_play(NULL);
        f_lseek(&audio_player.mp3_file, 0);
        input_reset();
    } else if (audio_player.buf_pos == 0 &&
        INPUT_BUF_SIZE - audio_player.buf_len < 512) {
        /* buffer can't take another sector and still no frame: junk,
            drop it and move on (otherwise refill could never progress). */
        printf("no frame in buffer, skipping\r\n");
        audio_player.buf_pos = audio_player.buf_len;
    }
    /* otherwise the next call's refill will supply more bytes. */
}
