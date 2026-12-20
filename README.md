# bread-mp3

A minimalist local MP3 player for Bread OS braille readers.

**Authorship and Status:** Written with AI (**Gemini Helium High**) and
has not been independently audited or fact-checked. Versioned strictly
as `0.0.x` pre-releases (current: `0.0.1-1`).

## Features

- Browses Internal storage, SD cards, and USB drives.
- Decodes local unencrypted `.mp3` files with `minimp3` and streams PCM
  to PulseAudio (with ALSA fallback).
- Dedicated playback queue independent of the browsed folder.
- Three playback views: Title, Time (`-<remaining> <total> <pct>%`), and
  seekable braille Progress bar.
- Repeat (`Off`, `All`, `One`), Shuffle, and Computer braille toggle.
- Saves last track, position, software volume, repeat, shuffle, and
  braille mode across launches (resumes paused).
- Native Menu and Help overlays.

## Scope and Notes

- Local, unencrypted `.mp3` files only (no M4A/AAC, streaming, or DRM).
- Tested on a 20-cell NLS eReader (NLS eReader 3.1.0, glibc 2.26).
  Other display widths and Mantis Q40 are untested.
- On the NLS eReader built-in speaker, clean 320 kbps tracks sound
  brighter than on headphones; that is hardware speaker voicing.

## Controls

### Anywhere in the app
- `Dots 1-2-3-4-5-6` (full 6-dot cell) or `Tab`: Open menu (includes Help)
- `Space`: Play or pause
- Note: `Space+Dots 1-2-5` / `Space+Dots 1-3-4` / Mantis Q40 `Ctrl+M`
  context-menu bindings are not yet wired on custom surfaces.

### Storage and File Picker
- `Space+Dot 1` / `Space+Dot 4` or outer thumb keys: Prev / next item
- Inner thumb keys: Pan long text
- `Space+Dots 1-2-3` / `Space+Dots 4-5-6`: First / last item
- `A-Z` or `0-9`: Jump to next item starting with that character
- `Enter` or any cursor routing key: Open drive, folder, or MP3
- `Exit`: Parent folder, Storage list, or Home

### Playback Views
- `Space+Dot 1` / `Space+Dot 4` or outer thumb keys: Cycle views
- `Space+Dots 1-2-3`: Title view; `Space+Dots 4-5-6`: Progress bar view
- Inner thumb keys: Pan long title, time, or error text
- Cell 0 routing key (Title / Time): Play or pause
- Any routing key (Progress bar): Seek to position
- Letter keys: `v` cycle view, `t` time, `b` progress bar, `n` next,
  `p` prev, `o` browse, `r` repeat, `s` shuffle, `u`/`+` vol up,
  `d`/`-` vol down, `m` menu, `h` help
- `Exit`: Return to file picker

## Install Layout and Dependencies

- Binary: `/opt/lib/bread-mp3/bread-mp3`
- Registry: `/opt/etc/bread-menu/apps.d/bread-mp3.conf`
- Depends: `bread-app-runtime (>= 0.4-2)`, `bread-menuext (>= 0.3-2)`

## Building

Requires `arm-linux-gnueabihf-gcc`, `arm-linux-gnueabihf-strip`,
`arm-linux-gnueabihf-readelf`, `make`, `python3`, and a built
`bread-sdk/` checkout (override with `BREAD_SDK=/path/to/bread-sdk`).

```sh
make clean && make ipk
```

## Debugging

Set `BREAD_MP3_DEBUG=1` to write diagnostics to `/tmp/bread-mp3.log`.

## License

CC0 1.0 Universal. See `LICENSE`.
