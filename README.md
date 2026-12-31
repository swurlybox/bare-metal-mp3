> **Disclaimer: AI-assisted branch.**
> This `claude` branch was debugged and partly implemented with the help of
> Claude (Anthropic's AI assistant). The statement below about "no AI" applies
> to the `main` branch, which is kept as the original, hand-written project.
>
> Work done with Claude on this branch:
> - Root-caused and fixed choppy audio playback (streaming mp3 input buffer,
>   DMA double-buffer sync via the CT bit). See `DEBUG_LOG.md`.
> - Replaced the extension-only mp3 check with frame-header validation
>   (`states/mp3_check.c`).
> - Set the I2S clock to exactly 48kHz.
> - Playlists (`.m3u` in `/playlists`), the playlist menu, the browser's info
>   sub-menu, the new playback controls, and SD card write support.
> - Seeking (-10 s / +10 s) and the elapsed/total time display.
>
> Commits made with Claude carry a `Co-Authored-By: Claude` trailer; compare
> against `main` with `git log main..claude` / `git diff main..claude`.

# General Info

From blinky to MP3 player. I wanted to learn bare-metal programming on STM32,
and decided to choose an MP3 player project. Why? Because I like listening
to music, it seemed easy from a high-level design perspective, and I did it
for the love of the game.

I didn't depend on any vendor-specific code, though I did occasionally look
at their code examples and suggested clock configurations for my specs.

Every piece of code, I wrote and integrated by hand. No auto-generated code,
no AI, no HAL library. I wrote every peripheral and device drivers on my own.
As a result, I learned quite a lot about how embedded development works under
the hood, just by peeling off the layers of abstraction and doing things the
hard way.

The exception to the above statement are the two open-source libraries I
integrated to help make some core functionalities easier to deal with. The
FatFs module is a filesystem driver that has excellent documentation, so I
understand how the FAT filesystem works, as well as how to use the library.
The minimp3 module is an mp3 decoder, which reads a chunk of mp3 data from
a file and uncompresses into raw PCM to be sent to a DAC for audio playback.
I've read the mp3 specification (though most of it is paywalled, there are
resource out there...) and I can tell you, implementing it myself would be
like pushing a boulder up a hill.

# Features

Controls follow one rule everywhere: Right opens options for the highlighted
item, Cancel goes back. (Left opens the playlist menu from the browser and
moves the cursor in the player; elsewhere it acts like Cancel.)

## File browser

- Shows folders and `.mp3` files only; hidden/system files and the
    `/playlists` folder are left out.
- Up/Down: move through the folder. Select: open a folder, or play a file.
    Cancel: parent folder.
- Right on a file: info screen with size, sample rate, bitrate, channels,
    length, and whether the player can play it (and if not, why). Playable
    files also get "Add to playlist".
- Left: open the playlist menu.

## Playlists

- Playlist menu: Select on a playlist shows its tracks. Right on a playlist:
    Play, or Delete playlist (asks No/Yes, No first).
- Track list: Up/Down to move, Select to start playing from that track.
    Right on a track: Remove (asks No/Yes), Move up, Move down.
- Add to playlist (from the browser's info screen): pick a playlist, or
    "New playlist" to create one (named Playlist 1, Playlist 2, ...). A song
    that's already in the playlist isn't added twice.
- Opening a playlist checks that every track still exists. If some don't
    (for example after moving your music to another folder), it asks
    "Remove missing?" (No first). Yes deletes those lines from the playlist;
    No keeps them, and playback skips them.

## Audio playback

- Playback starts as soon as a file or playlist track is selected.
- Screen: playlist position and name (or NOW PLAYING), track name, format,
    PLAYING/PAUSED with elapsed/total time, and the control bar.
- Control bar `|<  -10  >/||  +10  >|  loop`: Left/Right move the highlight
    (starts on play/pause), Select presses the button, Cancel returns to the
    track list (on the current track) or the file browser. Up/Down are unused.
    - `|<` prev: in a playlist, restarts the song if more than 3 s in,
        otherwise goes to the previous track. On a single file, back to the
        start.
    - `>|` next: next track; at the end of a playlist with loop off, stops
        paused at the start of the last track. On a single file, acts as if
        the song finished.
    - `-10` / `+10`: seek 10 s back (not past the start) or forward (past
        the end counts as the song finishing). Works while paused.
    - loop: off / loop all / loop one in a playlist; off / loop one on a
        single file. Loop one repeats the song; Next still moves on.
- Tracks that are missing or can't be played are skipped.

## Supported files

- MPEG-1 Layer III, 48 kHz, stereo. Constant and variable bitrate both work.
- Files are checked by their frame headers, not only the extension: 44.1 kHz,
    mono, MPEG-2 and non-mp3 files are refused with a reason.
- Seeking: CBR files seek to the frame (24 ms). VBR files use the seek table
    in the Xing header (within ~1% of the song length). VBR files without
    one fall back to the average bitrate and can be noticeably off.
- Lengths come from the Xing/Info or VBRI header. Without one they're
    estimated by sampling frames across the file.

## Playlist files

Playlists are plain `.m3u` text files in `/playlists` on the card (created at
boot if missing), so they can also be made or edited on a PC:

```
#EXTM3U
#EXTINF:215,Artist - Song
/Music/Song.mp3
/Music/Album/Other Song.mp3
```

- One path per line, from the card root, `/`-separated (a leading `/` and
    `\` separators are also accepted). UTF-8, CRLF and a BOM are fine.
- Blank lines and `#` lines are ignored. Up to 512 tracks per playlist;
    lines longer than 255 characters are skipped.
- Adding a song appends a line. Remove and reorder rewrite the file safely:
    the new version is written to `name.tmp`, and only once it's complete is
    `name.m3u` deleted and the `.tmp` renamed. A power loss at any point
    leaves the old or the new playlist; leftovers are cleaned up at the next
    boot. `#` comment lines above a track (like `#EXTINF`) move with it.
- The card is only written while audio is stopped, so editing never causes
    dropouts.

## Serial console

The UART console logs what the player is doing, which helps when a file
misbehaves:
- `open <path>: <kbps> CBR/VBR, start <offset>, exact/estimated length,
    toc yes/no, <ms>`: what the file's headers say, on every track change.
- `seek <ms> -> byte <offset> of <size>`: every -10/+10.
- `skip <path>: <reason>`: tracks passed over during playback.
- `recover: ...`: playlist rewrites finished or undone at boot.
- `rewrite ... failed`: SD write errors while editing a playlist.

# Notes / Considerations

I'm sure there are thing that I could've done a lot better. If you care, you
can leave me some feedback by sending an email.

There were a few things I wanted to implement, but haven't for whatever reason:
    - audio visualizer in playback state
    - bluetooth support for audio
    - battery management system

I haven't included diagrams yet, but I'll get to it soon (tm).

# Hardware

- STM32F446RE Nucleo Board
- microSD card reader w/ SPI interface module
- 4GB (SDHC) microSD card (anything higher than 32GB (SDXC) won't work)
- I2C OLED display (SSD1306 driver)
- TLV320DAC3100 audio DAC
- wired earbuds and/or a speaker (switches to the earbuds when plugged in)
- red LED, w/ an accompanying LED protecting 68-ohm resistor
- usbA to miniB cable for power
- breadboard, whole lotta jumper wires

# Software

## Build Tools

- arm-none-eabi-gcc, cross-compiler
- st-link, binary image flashing utility
- make, for build system

## Dependencies

- FatFs - Generic FAT Filesystem Module by ChaN
- minimp3 - MP3 Decoding library by lieff and contributors
