#include "mp3_check.h"
#include "device_drivers/fatfs_module/ff.h"

#include <stdint.h>
#include <string.h>

/* Number of consecutive frame headers that must line up before we believe
    a sync is real. 0xFFE shows up by chance in random data (album art JPEGs
    are full of it), so a single plausible header proves very little. */
#define SYNC_FRAMES     (3)

#define ID3V2_HDR_LEN   (10)

/* Frame header layout (4 bytes):
    AAAAAAAA AAABBCCD EEEEFFGH IIJJKLMM
    A sync (11 bits, all 1)   B version   C layer      D protection
    E bitrate index           F sample rate index      G padding
    I channel mode (11 = mono) */
#define HDR_VERSION(h)  (((h)[1] >> 3) & 0x3U)  /* 3=MPEG1 2=MPEG2 0=MPEG2.5 */
#define HDR_LAYER(h)    (((h)[1] >> 1) & 0x3U)  /* 1=Layer III */
#define HDR_BITRATE(h)  (((h)[2] >> 4) & 0xFU)
#define HDR_SRATE(h)    (((h)[2] >> 2) & 0x3U)
#define HDR_PADDING(h)  (((h)[2] >> 1) & 0x1U)
#define HDR_CHMODE(h)   (((h)[3] >> 6) & 0x3U)

#define VERSION_MPEG1   (3U)
#define LAYER_III       (1U)
#define CHMODE_MONO     (3U)

/* Layer III bitrates in kbps, indexed by HDR_BITRATE. 0 = free format and
    15 = invalid; both rejected. */
static const uint16_t bitrate_mpeg1[16] = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};
static const uint16_t bitrate_mpeg2[16] = {   /* MPEG-2 and MPEG-2.5 */
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
};
/* MPEG-1 sample rates; MPEG-2 halves these, MPEG-2.5 quarters them. */
static const uint32_t srate_mpeg1[3] = { 44100, 48000, 32000 };

/* Pipeline constraint: the I2S clock is configured for 48kHz. */
#define REQUIRED_SRATE  (48000U)

/* Returns the length in bytes of the frame starting at h, or 0 if h is not
    a valid Layer III frame header. */
static uint32_t frame_length(const unsigned char *h) {
    if (h[0] != 0xFFU || (h[1] & 0xE0U) != 0xE0U) {
        return 0;   /* no sync */
    }
    uint32_t ver = HDR_VERSION(h);
    uint32_t br_idx = HDR_BITRATE(h);
    uint32_t sr_idx = HDR_SRATE(h);
    if (ver == 1U || HDR_LAYER(h) != LAYER_III || sr_idx == 3U) {
        return 0;   /* reserved version, not Layer III, reserved rate */
    }

    uint32_t kbps = (ver == VERSION_MPEG1) ? bitrate_mpeg1[br_idx]
                                           : bitrate_mpeg2[br_idx];
    if (kbps == 0) {
        return 0;   /* free format or invalid bitrate */
    }

    uint32_t srate = srate_mpeg1[sr_idx];
    if (ver == 2U) {
        srate /= 2U;    /* MPEG-2 */
    } else if (ver == 0U) {
        srate /= 4U;    /* MPEG-2.5 */
    }

    /* Layer III: 1152 samples/frame (MPEG-1) or 576 (MPEG-2/2.5).
        bytes = samples/8 * bitrate / sample_rate + padding */
    uint32_t coeff = (ver == VERSION_MPEG1) ? 144U : 72U;
    return coeff * kbps * 1000U / srate + HDR_PADDING(h);
}

/* Two headers belong to the same stream if sync/version/layer and sample
    rate match. (Bitrate, padding and channel mode may legally differ.) */
static int same_stream(const unsigned char *a, const unsigned char *b) {
    return (a[1] & 0xFEU) == (b[1] & 0xFEU) &&
           (a[2] & 0x0CU) == (b[2] & 0x0CU);
}

/* Look for SYNC_FRAMES consecutive frames starting at buf[off].
    Returns 1 if the whole chain checks out inside the buffer. */
static int chain_ok(const unsigned char *buf, uint32_t len, uint32_t off) {
    uint32_t pos = off;
    for (int i = 0; i < SYNC_FRAMES; i++) {
        if (pos + 4U > len) {
            return 0;   /* ran out of buffer before confirming */
        }
        uint32_t flen = frame_length(buf + pos);
        if (flen == 0 || !same_stream(buf + off, buf + pos)) {
            return 0;
        }
        pos += flen;
    }
    return 1;
}

/* Size of the ID3v2 tag at the start of the file (header, body and
    optional footer), or 0 if there is none. */
static uint32_t id3v2_size(const unsigned char *h) {
    if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') {
        return 0;
    }
    /* size is "syncsafe": 4 bytes of 7 bits each, top bits must be 0. */
    if ((h[6] | h[7] | h[8] | h[9]) & 0x80U) {
        return 0;   /* malformed, treat as no tag and let the scan cope */
    }
    uint32_t size = ((uint32_t) h[6] << 21) | ((uint32_t) h[7] << 14) |
                    ((uint32_t) h[8] << 7)  |  (uint32_t) h[9];
    uint32_t footer = (h[5] & 0x10U) ? ID3V2_HDR_LEN : 0U;
    return ID3V2_HDR_LEN + size + footer;
}

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char) (c - 'A' + 'a') : c;
}

/* Case-insensitive ".mp3" suffix check, safe for short names. */
static int has_mp3_extension(const char *name) {
    static const char ext[] = ".mp3";
    size_t n = strlen(name);
    if (n < sizeof(ext) - 1U) {
        return 0;
    }
    const char *tail = name + n - (sizeof(ext) - 1U);
    for (size_t i = 0; i < sizeof(ext) - 1U; i++) {
        if (lower(tail[i]) != ext[i]) {
            return 0;
        }
    }
    return 1;
}

/* Frame header fields -> numbers (header already validated). */
static uint32_t hdr_kbps(const unsigned char *h) {
    return (HDR_VERSION(h) == VERSION_MPEG1) ? bitrate_mpeg1[HDR_BITRATE(h)]
                                             : bitrate_mpeg2[HDR_BITRATE(h)];
}

static uint32_t hdr_srate(const unsigned char *h) {
    uint32_t sr = srate_mpeg1[HDR_SRATE(h)];
    if (HDR_VERSION(h) == 2U) {
        sr /= 2U;
    } else if (HDR_VERSION(h) == 0U) {
        sr /= 4U;
    }
    return sr;
}

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
           ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

/* A VBR-aware encoder puts a "Xing" (VBR) or "Info" (CBR) tag inside the
    first frame, after the side info. Its optional frame count gives an exact
    duration, the optional byte count and 100-entry table of contents allow
    seeking in VBR files. Fills info->vbr/xing_bytes/toc/has_toc and returns
    the frame count, or 0 if there is no such tag. */
static uint32_t xing_parse(const unsigned char *h, uint32_t avail,
    mp3_info_t *info) {
    uint32_t side;
    int mono = (HDR_CHMODE(h) == CHMODE_MONO);
    if (HDR_VERSION(h) == VERSION_MPEG1) {
        side = mono ? 17U : 32U;
    } else {
        side = mono ? 9U : 17U;
    }
    uint32_t off = 4U + side + ((h[1] & 0x01U) ? 0U : 2U);  /* +CRC */
    if (off + 12U > avail) {
        return 0;
    }
    const unsigned char *x = h + off;
    if (memcmp(x, "Xing", 4) != 0 && memcmp(x, "Info", 4) != 0) {
        /* Fraunhofer's VBRI header instead: fixed spot, 32 bytes after
            the frame header; bytes and frame count, no usable TOC here */
        const unsigned char *v = h + 4U + 32U;
        if (36U + 18U <= avail && memcmp(v, "VBRI", 4) == 0) {
            info->xing_bytes = be32(v + 10);
            return be32(v + 14);
        }
        return 0;
    }
    /* flags, then each present field in order: frames, bytes, toc */
    uint32_t flags = be32(x + 4);
    uint32_t pos = off + 8U, frames = 0;
    if (flags & 0x1U) {
        frames = be32(h + pos);
        pos += 4U;
    }
    if (flags & 0x2U) {
        if (pos + 4U > avail) {
            return frames;
        }
        info->xing_bytes = be32(h + pos);
        pos += 4U;
    }
    if ((flags & 0x4U) && pos + 100U <= avail) {
        memcpy(info->toc, h + pos, 100);
        info->has_toc = 1;
    }
    return frames;
}

/* Estimate the average frame size of a stream without a Xing/VBRI header
    from runs of frames read at SAMPLE_POINTS places spread over the file,
    then derive bitrate, frame count (left 0: it's not exact) and length. */
#define SAMPLE_POINTS   (8U)
static void sample_stream(FIL *fp, unsigned char *buf, uint32_t len,
    mp3_info_t *info) {
    uint32_t stream = info->file_size - info->audio_start;
    uint64_t bytes = 0;
    uint32_t nframes = 0, lo = 0xFFFFFFFFU, hi = 0;

    for (uint32_t k = 0; k < SAMPLE_POINTS; k++) {
        uint32_t at = info->audio_start +
            (uint32_t) ((uint64_t) stream * (2U * k + 1U) / (2U * SAMPLE_POINTS));
        UINT got = 0;
        if (f_lseek(fp, at) != FR_OK ||
            f_read(fp, buf, len, &got) != FR_OK) {
            return;     /* keep the first-frame estimate */
        }
        uint32_t off = 0;
        while (off + 4U <= got && !chain_ok(buf, got, off)) {
            off++;
        }
        while (off + 4U <= got) {
            uint32_t flen = frame_length(buf + off);
            if (flen == 0 || off + flen > got) {
                break;
            }
            uint32_t kbps = hdr_kbps(buf + off);
            lo = (kbps < lo) ? kbps : lo;
            hi = (kbps > hi) ? kbps : hi;
            bytes += flen;
            nframes++;
            off += flen;
        }
    }
    if (nframes == 0 || bytes == 0) {
        return;
    }
    info->vbr = (hi != lo);
    /* frames in stream ~ stream / avg frame size */
    uint64_t est_frames = (uint64_t) stream * nframes / bytes;
    uint64_t samples = est_frames * (info->mpeg1 ? 1152U : 576U);
    if (samples) {
        info->duration_s = (uint32_t) (samples / info->sample_rate);
        info->bitrate_kbps = (uint32_t) ((uint64_t) stream *
            info->sample_rate / (samples * 125U));
    }
}

mp3_check_t mp3_check_file(const char *path, unsigned char *scratch,
    unsigned int scratch_len) {
    return mp3_probe(path, scratch, scratch_len, NULL);
}

mp3_check_t mp3_probe(const char *path, unsigned char *scratch,
    unsigned int scratch_len, mp3_info_t *info) {
    /* static: FIL embeds a 512-byte sector buffer, too big for the stack of
        a button callback. Only used here, never concurrently. */
    static FIL file;
    UINT count = 0;
    mp3_check_t res = MP3_ERR_NO_FRAMES;

    /* cheap filter first: don't touch the card for obvious non-mp3s. */
    if (!has_mp3_extension(path)) {
        return MP3_ERR_EXTENSION;
    }
    if (scratch_len < ID3V2_HDR_LEN || f_open(&file, path, FA_READ) != FR_OK) {
        return MP3_ERR_IO;
    }

    /* 1) skip the ID3v2 tag, if any. It can be hundreds of KB with album
        art, so seek past it rather than scanning through it. */
    if (f_read(&file, scratch, ID3V2_HDR_LEN, &count) != FR_OK ||
        count != ID3V2_HDR_LEN) {
        res = MP3_ERR_IO;
        goto done;
    }
    uint32_t tag_len = id3v2_size(scratch);
    uint32_t file_size = (uint32_t) f_size(&file);
    if (f_lseek(&file, tag_len) != FR_OK) {
        res = MP3_ERR_IO;
        goto done;
    }

    /* 2) read the start of the audio and scan for a confirmed frame. */
    if (f_read(&file, scratch, scratch_len, &count) != FR_OK) {
        res = MP3_ERR_IO;
        goto done;
    }
    for (uint32_t off = 0; off + 4U <= count; off++) {
        if (!chain_ok(scratch, count, off)) {
            continue;
        }

        /* 3) it's an mp3; now check the pipeline can actually play it. */
        const unsigned char *h = scratch + off;
        if (info) {
            info->mpeg1 = (HDR_VERSION(h) == VERSION_MPEG1);
            info->channels = (HDR_CHMODE(h) == CHMODE_MONO) ? 1U : 2U;
            info->sample_rate = hdr_srate(h);
            info->bitrate_kbps = hdr_kbps(h);
            info->audio_start = tag_len + off;
            info->file_size = file_size;
            info->vbr = 0;
            info->has_toc = 0;
            info->xing_bytes = 0;
            info->frames = xing_parse(h, count - off, info);
            uint32_t audio = (file_size > info->audio_start) ?
                file_size - info->audio_start : 0U;
            if (info->frames) {
                /* exact length, so the exact average bitrate too. The file
                    is CBR only if the first frame agrees with it (within
                    2%); the header's own "Info"/"Xing" label can lie. */
                uint64_t samples = (uint64_t) info->frames *
                    (info->mpeg1 ? 1152U : 576U);
                info->duration_s = (uint32_t) (samples / info->sample_rate);
                uint32_t avg = (uint32_t) ((uint64_t) audio *
                    info->sample_rate / (samples * 125U));
                uint32_t first = info->bitrate_kbps;
                uint32_t diff = (avg > first) ? avg - first : first - avg;
                if (diff * 50U > first) {
                    info->vbr = 1;
                    info->bitrate_kbps = avg;
                }
            } else {
                /* first guess; refined by sample_stream() below */
                info->duration_s = audio / (info->bitrate_kbps * 125U);
            }
        }
        if (HDR_VERSION(h) != VERSION_MPEG1) {
            res = MP3_ERR_NOT_MPEG1;
        } else if (srate_mpeg1[HDR_SRATE(h)] != REQUIRED_SRATE) {
            res = MP3_ERR_SAMPLE_RATE;
        } else if (HDR_CHMODE(h) == CHMODE_MONO) {
            res = MP3_ERR_MONO;
        } else {
            res = MP3_OK;
        }
        break;
    }

    /* No length header: the first frame's bitrate says nothing about a
        VBR file, so measure the stream at several points instead. */
    if (info && res == MP3_OK && info->frames == 0) {
        sample_stream(&file, scratch, scratch_len, info);
    }

done:
    f_close(&file);
    return res;
}

uint32_t mp3_duration_ms(const mp3_info_t *info) {
    if (info->frames && info->sample_rate) {
        uint64_t samples = (uint64_t) info->frames *
            (info->mpeg1 ? 1152U : 576U);
        return (uint32_t) (samples * 1000U / info->sample_rate);
    }
    /* estimated: from the (sampled) average bitrate */
    if (info->bitrate_kbps && info->file_size > info->audio_start) {
        return (uint32_t) ((uint64_t) (info->file_size - info->audio_start) *
            8U / info->bitrate_kbps);
    }
    return info->duration_s * 1000U;
}

uint32_t mp3_seek_offset(const mp3_info_t *info, uint32_t ms) {
    uint32_t stream = (info->file_size > info->audio_start) ?
        info->file_size - info->audio_start : 0U;
    uint64_t rel;

    if (ms == 0) {
        return info->audio_start;
    }
    uint32_t total = mp3_duration_ms(info);
    if (total && ms >= total) {
        return info->file_size;
    }
    if (info->vbr && info->has_toc && total) {   /* CBR: bitrate is exact */
        if (info->xing_bytes && info->xing_bytes <= stream) {
            stream = info->xing_bytes;
        }
        /* position in 1/256ths of a percent, interpolate between entries */
        uint64_t scaled = (uint64_t) ms * 100U * 256U / total;
        uint32_t i = (uint32_t) (scaled / 256U);
        uint32_t frac = (uint32_t) (scaled % 256U);
        uint32_t a = info->toc[i];
        uint32_t b = (i < 99U) ? info->toc[i + 1U] : 256U;
        if (b < a) {
            b = a;      /* broken table: don't go backwards */
        }
        uint32_t pos = a * 256U + (b - a) * frac;   /* of 65536 */
        rel = (uint64_t) stream * pos / 65536U;
    } else {
        rel = (uint64_t) ms * info->bitrate_kbps / 8U;    /* kbit/s -> B/ms */
    }
    if (rel >= stream) {
        return info->file_size;
    }
    return info->audio_start + (uint32_t) rel;
}

const char *mp3_check_str(mp3_check_t res) {
    switch (res) {
    case MP3_OK:              return "ok";
    case MP3_ERR_EXTENSION:   return "not a .mp3 file";
    case MP3_ERR_IO:          return "file read error";
    case MP3_ERR_NO_FRAMES:   return "no valid mp3 frames";
    case MP3_ERR_NOT_MPEG1:   return "unsupported: not MPEG-1";
    case MP3_ERR_SAMPLE_RATE: return "unsupported: not 48kHz";
    case MP3_ERR_MONO:        return "unsupported: mono";
    }
    return "unknown";
}
