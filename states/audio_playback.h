#ifndef AUDIO_PLAYBACK_H
#define AUDIO_PLAYBACK_H

#include "device_drivers/minimp3_module/minimp3.h"
#include "device_drivers/fatfs_module/ff.h"
#include <stdint.h>

#define FREE    (0)
#define DATA_R  (1)
/* Streaming input buffer. Bytes are consumed frame-by-frame and only the
    consumed portion is refilled, so the buffer size no longer affects how
    many bytes are read from the SD card per frame. Must comfortably exceed
    the largest mp3 frame (~1.5KB) plus some lookahead for minimp3's sync. */
#define INPUT_BUF_SIZE  (512 * 8)
/* Max bytes read from the SD card per loop iteration. Keeps each blocking
    f_read short (a few ms) so a refill can't starve the DMA. Multiple of 512
    so reads stay sector-aligned and FatFs reads straight into our buffer. */
#define REFILL_CHUNK    (512 * 4)

typedef struct pcm_t {
    short arr[MINIMP3_MAX_SAMPLES_PER_FRAME];   /* decoded mp3 pcm data */
    volatile uint8_t status; /* free or data ready. written by the DMA ISR. */
} pcm_t;

typedef struct audio_player_t {
    mp3dec_t mp3d;  /* decoder structure */
    mp3dec_frame_info_t info;   /* info about decoded frame */
    FIL mp3_file;   /* open mp3 file */
    unsigned char input_buf[INPUT_BUF_SIZE];    /* raw chunk from mp3 */
    unsigned int buf_pos;   /* next unread byte in input_buf */
    unsigned int buf_len;   /* number of valid bytes in input_buf */
    uint8_t eof;            /* file has been fully read into input_buf */
    pcm_t pcm0; /* pcm0 and pcm1 as double buffer for continuous playback */
    pcm_t pcm1;
} audio_player_t;

extern audio_player_t audio_player;

/* defines the audio-playback state. */
void audio_playback_main(void *);

/* Enter playback for a single file (path absolute or relative to the cwd).
    Cancel returns to the file browser. */
void audio_playback_start_single(const char *path);

/* Enter playback of the opened playlist (see playlist.h), starting at
    track i (skipping forward past missing/unplayable tracks).
    Cancel returns to the playlist's track list. */
void audio_playback_start_playlist(uint32_t i);

#endif
