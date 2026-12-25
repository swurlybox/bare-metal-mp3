/* MP3 file validation.

    An MP3 has no single magic number like WAV's "RIFF....WAVE". It is a
    stream of frames, each starting with a 4-byte header, optionally preceded
    by an ID3v2 tag (and followed by a 128-byte ID3v1 "TAG"). So validation
    means: skip the ID3v2 tag, find a frame header, and confirm it is real by
    checking that the next frames' headers start exactly where the computed
    frame length says they should.

    On top of "is it an mp3", this also checks that the file matches what the
    playback pipeline supports: MPEG-1 Layer III, 48kHz, stereo. */
#ifndef MP3_CHECK_H
#define MP3_CHECK_H

#include <stdint.h>

typedef enum {
    MP3_OK = 0,
    MP3_ERR_EXTENSION,      /* filename doesn't end in .mp3 (any case) */
    MP3_ERR_IO,             /* couldn't open/read/seek the file */
    MP3_ERR_NO_FRAMES,      /* no chain of valid Layer III frames found */
    MP3_ERR_NOT_MPEG1,      /* MPEG-2/2.5 (576 samples/frame) */
    MP3_ERR_SAMPLE_RATE,    /* not 48kHz */
    MP3_ERR_MONO,           /* mono, pipeline expects interleaved stereo */
} mp3_check_t;

/* Stream details, filled by mp3_probe() whenever frames were found (even if
    the file is then rejected as unsupported). */
typedef struct {
    uint8_t mpeg1;          /* 1 = MPEG-1, 0 = MPEG-2/2.5 */
    uint8_t channels;       /* 1 or 2 */
    uint32_t sample_rate;   /* Hz */
    uint32_t bitrate_kbps;  /* average with Xing/Info, else first frame */
    uint32_t audio_start;   /* file offset of the first frame (after ID3v2) */
    uint32_t file_size;     /* bytes */
    uint32_t frames;        /* from a Xing/Info header, 0 if none */
    uint32_t duration_s;    /* exact with Xing/Info, else size/bitrate */
} mp3_info_t;

/* Like mp3_check_file(), also filling *info (may be NULL). */
mp3_check_t mp3_probe(const char *path, unsigned char *scratch,
    unsigned int scratch_len, mp3_info_t *info);

/* Validate the file at path (relative to the FatFs cwd).
    scratch is a caller-provided work buffer (>= 4KB recommended, so that a
    few frames fit even at high bitrates); its contents are clobbered.
    Returns MP3_OK if the file is playable, otherwise the reason it isn't. */
mp3_check_t mp3_check_file(const char *path, unsigned char *scratch,
    unsigned int scratch_len);

/* Human-readable reason, for printf/display. */
const char *mp3_check_str(mp3_check_t res);

#endif
