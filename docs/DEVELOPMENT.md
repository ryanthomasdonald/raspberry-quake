# Raspberry Quake: development notes

## Where things stand

**First pass (the Pi 4 test bed).** WinQuake's software renderer runs
64-bit and C-only on src/platform (DRM/KMS, evdev, ALSA), from the
user's own Quake CD image. Verified on a development PC (x86-64, the PPM
fake panel and WAV audio): the v1.06 CD unpacks byte-identical paks,
demo1-3 play, every video mode from 320x200 to 1280x960 runs `timedemo`,
the CD music and the effects mix without clipping, the verbose stats
panel draws over the 1:1 frame. **Not yet run on a Pi.**

The hardware layer and the Buildroot tree come from Raspberry DOOM
(v1.8.0), where every choice was proven on a Pi 4: kernel and GPU
firmware pins (the silent-jack fix), read-only root, FAT boot partition
written only through `bootrw.h`, quiet boot, the launcher's structure.

### On the first Pi boot, check

1. The card boots to Quake's demos at 640x480, 1:1 in the middle of the
   screen, with the verbose stats panel (FPS 60, frame times).
2. Sound effects and CD music on the jack (`RQUAKE_AUDIO_CARD`).
3. Keyboard and mouse (Esc for the menu, the console with `` ` ``).
4. Options > Video Options: every mode switches without a crash.
5. The cap: for each mode, `vid_vsync 0`, `vid_mode N`, `timedemo demo1`;
   note the FPS and the panel's RENDER time. Then decide the default
   resolution and `RQUAKE_FIT` (800x600 with `aspect` is an exact 2x on
   1920x1200 if the Pi holds 60 FPS there).
6. Save, quit (dev image: a login on the panel), power-cycle, load.

## Building and testing

* `scripts/build.sh`: the Pi 4 image (`output-pi4/images/sdcard.img`).
  `scripts/build.sh rquake-quake-rebuild all` after engine changes.
* PC build: `make -C WinQuake -f Makefile.rquake VIDEO=ppm`. The fake
  panel's environment: `RQUAKE_FAKE_PANEL=WxH`, `RQUAKE_FAKE_FRAME=N`
  (write frame N, then quit), `RQUAKE_FAKE_OUT=f%d.ppm`,
  `RQUAKE_FAKE_VSYNC_HZ=60` (real-time pacing), `RQUAKE_FAKE_AUDIO_OUT`
  (the WAV). Benchmarks: `-timedemoquit +vid_mode N +timedemo demo1`.
* `rquake-cd info CUE` lists a disc image's tracks and game data.

## Key design decisions (and why)

* **The CD image is the only input.** The user copies a BIN/CUE; the
  first start unpacks `id1/*.pak` from it (`rquake-cd`, run by
  `rquake-launch`), and the music is read from the BIN at every play.
  Nothing copyrighted is in the repository or the image.
* **LHA in C, no extra package.** `RESOURCE.1` is a self-extracting LHA
  2.13 archive (DOS stub first, level-0 headers, `-lh5-`). `src/cd/lha.c`
  is a small canonical-Huffman decoder (flat 16-bit lookup tables).
* **CD audio played as is.** CD-DA is 44.1 kHz 16-bit stereo, the
  output's own format. A reader thread keeps 2 s buffered so the SD card
  never stalls the audio thread.
* **Quake keeps its own mixer.** `snd_dma.c` mixes into a ring buffer as
  it did for a DMA sound card; the platform's audio thread is the "card"
  (`snd_rquake.c`: it takes frames out, clears them, and reports its
  position). Output at 44.1 kHz: Quake resamples its 11 kHz effects once
  at load.
* **Headroom: -6 dB for effects and music.** Measured on demo1: effects
  alone at the default volume reach -8.4 dBFS RMS and clip 3% of samples;
  the CD tracks are mastered to about -16 dBFS RMS and peak at full scale.
  Both are lowered 6 dB (`snd_mix.c` RQ_SFX_GAIN, `cd_rquake.c`), keeping
  the original balance; the full mix then peaks at -6.8 dBFS.
* **Video modes change the frame, never the display.** The screen stays
  in its own mode; `rv_resize()` rebuilds the scaler for the new size.
  The frame, z-buffer and surface cache live at the top of the hunk, as
  in id's svgalib driver. 64 MB hunk by default (`-mem`).
* **1:1 first.** `RS_FIT_NATIVE` in `scale.c` (factor 1, centred): the
  scaling step reduces to a palette lookup and copy, so the stats measure
  the renderer.

## Traps already hit (don't repeat them)

* **QuakeC strings are 32-bit offsets from `pr_strings`.** On 64-bit an
  engine string (`sv.name`, a model's name, `pr_string_temp`) can be out
  of reach. Every read goes through `PR_GetString`, every engine string
  through `PR_SetEngineString` (out-of-range pointers get negative slots
  in a table; all are fixed addresses, so it never needs clearing).
* **Out-of-bounds loops by design.** `avelocities[0][i]` up to 486,
  `texinfo vecs[0][j]` up to 8: GCC is entitled to cut such loops short.
  Fixed, and `-fno-aggressive-loop-optimizations` guards the rest.
* **`quit` asks "are you sure?"** outside the console: `-timedemoquit`
  calls `Sys_Quit()` directly.
* **`config.cfg` wins over the environment.** It runs after start-up, so
  `RQUAKE_VIDMODE` only sets the first mode. For benchmarks put
  `+vid_mode N` on the command line (run after `config.cfg`).
* **The LHA bit reader looks 16 bits ahead.** At the end of a member that
  look-ahead passes the packed data; only bits actually consumed past it
  are an error (pak1.pak's last block ends within 16 bits of its end).
* **`pkill -f rquake` kills the test script too** when its own command
  line contains the name: use `pkill -x rquake`.

## Next

* Run it on a Pi 4 (above), find the cap, pick the default mode and fit.
* Modern default controls (WASD + mouse look) for a fresh config.
* Mission packs (Scourge of Armagon, Dissolution of Eternity: their own
  CDs; `-hipnotic`/`-rogue`).
* The Pi 5 image (Raspberry DOOM's pi5 defconfig and board files).
* LAN play: `net_udp.c` is built in; the release image needs networking.
* A boot menu, as Raspberry DOOM's loader (games, mods, settings).
