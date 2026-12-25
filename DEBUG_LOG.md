# Debug Log

A record of non-trivial bugs: symptoms, root cause, fix, and lessons learned.
Newest entries at the top.

---

## 2026-12-25: SD card writes could never have worked

**Status:** Fixed (branch `claude`, playlist step 2). Needs hardware confirmation.

### Symptom

None yet: nothing in the firmware wrote to the card until playlists needed
to. Found by reading `sd_card_multi_write()` before relying on it.

### Root causes

- **SPI never enabled.** Every read ends with `SPI2->CR1 &= ~BIT(6)` (SPE
  off, which also releases hardware CS). The write never set SPE again, so
  the first `spi_transfer()` would spin forever waiting for RXNE with the
  card deselected.
- **CRC bytes missing.** In SPI mode each data block must be followed by
  two CRC bytes even though they aren't checked. Only worked by accident:
  the data-response poll clocks out `0xFF` bytes, which the card took as CRC.
- **No timeouts** on any response/busy wait (reads included): a stuck or
  removed card froze the whole device.
- **No ready check** before sending CMD25.

### Fix

Read and write both: enable/disable SPI around the transaction, wait for the
card to be ready first, bounded waits (500ms busy, 200ms data token, 10-byte
command response), check the R1/data tokens, and always send the stop
(CMD12 / Stop Tran token) even after an error so the card is left idle.
CMD12's stuff byte is skipped explicitly before polling its R1.

### Lessons learned

- Code paths that have never run are unverified, however finished they look.
  Exercise them deliberately (here: `f_mkdir("/playlists")` at boot is the
  first write).

---

## 2026-12-25: Buttons unresponsive during playback

**Status:** Fix committed (branch `claude`). Needs hardware confirmation.

### Symptom

During single-file playback none of the buttons responded: couldn't pause or
move along the new control bar.

### Root cause

Debounce sampling ran in `buttons_listen()` from the main loop: one sample
each time the main loop came around and the button's 5ms timer had expired;
a press counts only after 10 consecutive samples all see the new level.

During playback one mp3 frame decode takes most of a 24ms frame at 44MHz,
so the main loop reached `buttons_listen()` roughly once per frame. Samples
arrived ~25ms apart, 10 samples took ~250ms, and a normal tap was released
before the 10th sample: mixed samples, press discarded.

The original code hid this for Select only, by skipping the decode while
Select was bouncing (`if (button_arr[SELECT].state == BOUNCING) return;`).
Playlist step 1 removed that check (with Left/Right now used during
playback, stalling decode on every press would cause dropouts), which
exposed the underlying problem for every button.

### Fix

Debounce sampling moved into the 1ms SysTick interrupt (every 5ms, via the
new `systick_set_callback()`); the algorithm is unchanged. `buttons_listen()`
now only dispatches confirmed CHANGED events to the handlers, so slow
handlers (SD, display) still run in the main loop. `BUTTON.value` is now
`volatile` (written by the ISR), and the per-button software timers are gone.

### Lessons learned

- Time-critical sampling doesn't belong in a main loop whose iteration time
  depends on other work. Do it in an interrupt; let the main loop consume
  the results.
- A workaround that special-cases one input (Select) is a hint that the
  mechanism itself is fragile.
- Side observation: the main loop being almost fully occupied by decoding
  confirms there's little CPU headroom at 44MHz (see clock follow-up in the
  choppy-audio entry).

---

## 2026-12-23: I2S sample rate was ~48.39kHz instead of 48kHz

**Status:** Fixed (branch `claude`). Not yet measured on hardware.

### Symptom

None audible: found by reading the clock config. Target is 48kHz stereo.

### Root cause

`i2s3_init()` in `peripherals/spi.c` used PLLI2S M=8, N=72, R=3 (48MHz
I2S_CLK) with I2SDIV=15, ODD=1:

    Fs = I2S_CLK / (32 * (2 * I2SDIV + ODD)) = 48MHz / (32 * 31) = 48387Hz

That's ~0.8% fast: pitch shift too small to hear, but a 4-minute song ends
~2s early. The TLV320DAC3100 also runs its PLL off BCLK (= 32 * Fs), and its
dividers assume exactly 1.536MHz BCLK; it was getting ~1.548MHz.

### Fix

PLLI2S M=8, N=96, R=5: 16MHz / 8 * 96 = 192MHz VCO (in spec), / 5 = 38.4MHz.
I2SDIV=12, ODD=1: 38.4MHz / (32 * 25) = 48000Hz exactly. BCLK is now
exactly 1.536MHz, so the DAC's 1.536MHz * R8 * J8 = 98.304MHz CODEC_CLKIN and
98.304MHz / (NDAC4 * MDAC4 * DOSR128) = 48kHz now line up.

### Verification

Scope PA15 (I2S WS): should read 48.000kHz (BCLK on PC10: 1.536MHz).

---

## 2026-12-23: Choppy audio when increasing the mp3 input buffer size

**Status:** Fixed (branch `claude`, commit `3d56332`). Verified on hardware.

### Symptom

- Playback was clean with a small input buffer (`INPUT_BUF_SIZE = 1KB`), but
  became choppy/stuttery when the buffer was increased (originally 16KB).
- Counter-intuitive: a *bigger* buffer made playback *worse*.
- Spent a few weeks on it and suspected a hardware limitation (SPI/SD card
  speed). It wasn't.

### Root cause

The producer loop in `states/audio_playback.c` re-read almost the entire input
buffer from the SD card for every single mp3 frame:

```c
pos = f_tell(&file);
f_read(&file, input_buf, INPUT_BUF_SIZE, &count);   /* read whole buffer   */
mp3dec_decode_frame(..., input_buf, INPUT_BUF_SIZE, ...);  /* decodes ONE frame */
f_lseek(&file, pos + info.frame_bytes);             /* seek back to just past it */
```

`mp3dec_decode_frame()` decodes only one frame per call (~418 bytes at
128kbps/44.1kHz). Seeking back to `pos + frame_bytes` meant the next
iteration re-read nearly the same bytes again:

```
file:   [frame1][frame2][frame3][frame4][frame5]...
read 1: [=========== INPUT_BUF_SIZE ===========]          use frame1
read 2:         [=========== INPUT_BUF_SIZE ===========]  use frame2
```

So SD traffic per frame scaled with buffer size, not frame size. One frame
lasts ~26ms (1152 samples @ 44.1kHz), which is the deadline for producing
the next PCM block:

| INPUT_BUF_SIZE | Bytes read per frame | Required SPI throughput |
|----------------|----------------------|-------------------------|
| 1KB            | 1024                 | ~39 KB/s (OK)           |
| 16KB           | 16384                | ~630 KB/s (not feasible)|
| actually needed| ~418                 | ~16 KB/s                |

Byte-polled SPI2 at ~11MHz can't sustain ~630KB/s *and* leave time to
decode. When the producer missed the deadline, the DMA (which never stops)
replayed a stale PCM buffer, which is the choppiness heard.

The seek-back was an oversight, not intended behavior: the intent was to
advance through the file, but the code advanced only the *file position*
while throwing away the rest of the already-read buffer.

### Secondary bug found along the way

The producer (`ap_ptr`) and the DMA ISR (`audio_player.dma_ptr`) each tracked
"which PCM buffer is which" with their own software pointer, never checked
against the hardware. On re-entering playback, `dma_ptr` was reset to `pcm0`
but the DMA's actual current buffer (CT bit) and the function-static `ap_ptr`
were not. The producer could then decode into the buffer the DMA was
actively playing.

### Fix

1. **Streaming input buffer** (`states/audio_playback.c`, `audio_playback.h`)
   - Track `buf_pos` (next unread byte) and `buf_len` (valid bytes).
   - Decode from `input_buf + buf_pos`, then `buf_pos += frame_bytes`. No seeking.
   - `input_refill()`: compacts unread bytes to the front with `memmove` when
     tail space runs low, then reads only into the free space.
   - Reads are whole 512-byte sectors and strictly forward, so every `f_read`
     is sector-aligned and FatFs does direct multi-sector reads (CMD18) into
     our buffer.
   - Each refill is capped at `REFILL_CHUNK` (2KB) so a single blocking read
     can't starve the DMA.
   - Result: each byte of the file is read exactly once (~16KB/s at 128kbps),
     independent of `INPUT_BUF_SIZE`.

2. **Use the DMA CT bit as the source of truth** (`peripherals/spi.c`)
   - In double-buffer mode, `DMA1->S7CR` bit 19 (CT) says which buffer the
     DMA is currently reading. The ISR frees the *other* one; the producer
     always writes to the one the DMA is *not* reading. No software pointers
     to drift out of sync.

3. `pcm_t.status` marked `volatile` since it is written by the ISR and read
   by the main loop.

### Verification

- Flashed `claude` branch on the prototype: playback clean.
- Test plan used: reproduce on `main` with 16KB buffer -> flash `claude` ->
  confirm clean at default 4KB and at 16KB -> pause/resume -> exit and
  re-enter playback -> play to EOF (should pause and rewind).

### Lessons learned

- Do the throughput math early: bytes moved per deadline vs. bus bandwidth.
  "Bigger buffer = worse" is a strong hint that work per iteration scales
  with buffer size, i.e. something is being redone.
- With minimp3 (and most streaming decoders), keep leftover bytes and advance
  by `frame_bytes`; never re-read from the file to resync.
- When hardware already tracks state (DMA CT bit), read it instead of
  shadowing it in software.

### Follow-ups / known remaining risks

- **Clock config:** sysclk is 44MHz; PLL VCO is 88MHz (below the 100MHz
  minimum); `FLASH->ACR` is never set (0 wait states at 44MHz is out of spec,
  limit is 30MHz) and ART cache/prefetch are off. Moving to 168-180MHz with
  5WS + ICEN/DCEN/PRFTEN gives the decoder ~4x headroom (requires APB1
  prescaler /4 and updating `CLOCK_SPEED`, UART/I2C/SPI dividers).
- Only two PCM buffers = ~26ms of slack. More buffers would tolerate hiccups.
- DMA `NDTR` is fixed at 2304 samples: mono and MPEG-2 (576 samples/frame)
  files will play incorrectly.
- Large ID3v2 tags (album art) are skipped by sync-scanning, which can take a
  few hundred ms. Parsing the ID3 header size would be faster.
